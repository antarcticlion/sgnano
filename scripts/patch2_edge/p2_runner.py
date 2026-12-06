#!/usr/bin/env python3
"""Host harness for sgnano alpha2 Patch 2 hardware verification."""
import re, serial, sys, time

PORT = "/dev/ttyACM0"
BAUD = 921600

def open_ser():
    return serial.Serial(PORT, BAUD, timeout=0.15)

def send_remote(ser, cmd, wait=0.35, clear_buf=True):
    if clear_buf:
        ser.reset_input_buffer()
    ser.write(("\x1e" + cmd + "\n").encode("utf-8"))
    time.sleep(wait)
    out = b""
    t0 = time.time()
    while time.time() - t0 < wait + 0.6:
        chunk = ser.read(4096)
        if chunk:
            out += chunk
            if any(tok in out for tok in (b"@SG\tOK", b"@SG\tPONG", b"@SG\tERR", b"@SG\tCOUNTS", b"@SG\tCORESTAT", b"@SG\tFSTATE", b"@SG\tRSTAT")):
                time.sleep(0.05)
                out += ser.read(4096)
                break
        else:
            time.sleep(0.03)
    return out.decode("utf-8", "replace")

def parse_mem(txt):
    sram = re.search(r"\[mem\] arena .* free (\d+) B \(largest (\d+) B\)", txt)
    psram = re.search(r"\[pmem\] arena .* free (\d+) B \(largest (\d+) B\)", txt)
    return {
        "sram_free": int(sram.group(1)) if sram else -1,
        "sram_largest": int(sram.group(2)) if sram else -1,
        "psram_free": int(psram.group(1)) if psram else -1,
        "psram_largest": int(psram.group(2)) if psram else -1,
    }

def parse_counts(txt):
    m = re.search(r"underrun=(\d+)\s+fifo_stall=(\d+)\s+recover=(\d+)\s+late_lines=(\d+)\s+min_ready=(\d+)", txt)
    if not m:
        return {}
    return {
        "underrun": int(m.group(1)),
        "fifo_stall": int(m.group(2)),
        "recover": int(m.group(3)),
        "late_lines": int(m.group(4)),
        "min_ready": int(m.group(5)),
    }

def snapshot(ser, label=""):
    c = parse_counts(send_remote(ser, "COUNTS", 0.2))
    cs = send_remote(ser, "CORESTAT", 0.2).strip()
    m = parse_mem(send_remote(ser, "MEM", 0.5))
    if label:
        print(f"[SNAP:{label}] sram={m['sram_free']}/{m['sram_largest']} psram={m['psram_free']}/{m['psram_largest']} counts={c}")
    return {"mem": m, "counts": c, "corestat": cs}

def ensure_filer(ser, timeout=6.0):
    t0 = time.time()
    while time.time() - t0 < timeout:
        fs = send_remote(ser, "FSTATE", 0.15)
        if "view=0" in fs:
            return True
        send_remote(ser, "RSTOP", 0.15)
        time.sleep(0.2)
    return False

def rbrun_wait(ser, path, args=None, timeout=60.0):
    is_sgx = path.lower().endswith(".sgx")
    cmd = "RBRUN " + path + (("\t" + "\t".join(args)) if args else "")
    ser.reset_input_buffer()
    ser.write(("\x1e" + cmd + "\n").encode("utf-8"))
    logs = []
    t0 = time.time()
    last_poll = t0
    while time.time() - t0 < timeout:
        chunk = ser.read(8192).decode("utf-8", "replace")
        if chunk:
            logs.append(chunk)
            joined = "".join(logs)
            if "@SG\tERR" in chunk:
                return False, joined
            if "[ruby] finished" in chunk or "[py] finished" in chunk or "[bas] finished" in chunk:
                time.sleep(0.15)
                logs.append(ser.read(8192).decode("utf-8", "replace"))
                ensure_filer(ser)
                return True, "".join(logs)
            if "[filer] task started" in chunk:
                time.sleep(0.15)
                logs.append(ser.read(8192).decode("utf-8", "replace"))
                return True, "".join(logs)
        else:
            now = time.time()
            if now - last_poll > 1.5 and now - t0 > 1.0:
                last_poll = now
                ser.write(b"\x1eFSTATE\n")
                time.sleep(0.15)
                c2 = ser.read(8192).decode("utf-8", "replace")
                logs.append(c2)
                if "view=0" in c2:
                    return True, "".join(logs)
    ensure_filer(ser)
    return False, "".join(logs) + "\n[TIMEOUT]"

def shell_open(ser):
    ensure_filer(ser)
    # 'h' (104) opens sgsh in filer
    send_remote(ser, "FKEY 104", 0.4)
    time.sleep(0.6)
    return ser.read(8192).decode("utf-8", "replace")

def shell_cmd(ser, cmd, wait=0.8):
    # Send character by character with 12ms gap to avoid UART drop in sgsh
    for ch in (cmd + "\r"):
        ser.write(ch.encode("utf-8"))
        time.sleep(0.012)
    time.sleep(wait)
    return ser.read(16384).decode("utf-8", "replace")

def shell_close(ser):
    shell_cmd(ser, "exit", wait=0.6)
    return ensure_filer(ser)
