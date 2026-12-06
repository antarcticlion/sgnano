#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
# Copyright (c) 2026 sgnano-audio contributors
"""Generate the small CC0 test assets used by the codec tests.

- test_sine.wav: 2 s, 440 Hz, stereo, 44100 Hz, PCM 16-bit.
- test_sine.ogg: same signal, Ogg Vorbis via libsndfile (host only).

The generated files are committed so the tests do not need libsndfile.
"""

import ctypes
import ctypes.util
import math
import os
import struct
import wave

RATE = 44100
SECONDS = 2
AMPLITUDE = 12000
HERE = os.path.dirname(os.path.abspath(__file__))


def samples():
    total = RATE * SECONDS
    for i in range(total):
        v = int(AMPLITUDE * math.sin(2.0 * math.pi * 440.0 * i / RATE))
        yield v, v


def write_wav(path):
    with wave.open(path, "wb") as w:
        w.setnchannels(2)
        w.setsampwidth(2)
        w.setframerate(RATE)
        data = bytearray()
        for l, r in samples():
            data += struct.pack("<hh", l, r)
        w.writeframes(bytes(data))


def write_ogg(path):
    lib_path = ctypes.util.find_library("sndfile")
    if not lib_path:
        raise SystemExit("libsndfile not found; cannot generate OGG")
    lib = ctypes.CDLL(lib_path)

    class SF_INFO(ctypes.Structure):
        _fields_ = [
            ("frames", ctypes.c_int64),
            ("samplerate", ctypes.c_int),
            ("channels", ctypes.c_int),
            ("format", ctypes.c_int),
            ("sections", ctypes.c_int),
            ("seekable", ctypes.c_int),
        ]

    lib.sf_open.argtypes = [ctypes.c_char_p, ctypes.c_int, ctypes.POINTER(SF_INFO)]
    lib.sf_open.restype = ctypes.c_void_p
    lib.sf_writef_short.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_short),
        ctypes.c_int64,
    ]
    lib.sf_writef_short.restype = ctypes.c_int64
    lib.sf_close.argtypes = [ctypes.c_void_p]
    lib.sf_close.restype = ctypes.c_int

    sfm_write = 0x20
    sf_format_ogg = 0x200000
    sf_format_vorbis = 0x0060
    info = SF_INFO(0, RATE, 2, sf_format_ogg | sf_format_vorbis, 0, 0)
    handle = lib.sf_open(path.encode(), sfm_write, ctypes.byref(info))
    if not handle:
        raise SystemExit("sf_open failed")

    total = RATE * SECONDS
    buf = (ctypes.c_short * (total * 2))()
    for i, (l, r) in enumerate(samples()):
        buf[i * 2] = l
        buf[i * 2 + 1] = r
    lib.sf_writef_short(handle, buf, total)
    lib.sf_close(handle)


def main():
    write_wav(os.path.join(HERE, "test_sine.wav"))
    write_ogg(os.path.join(HERE, "test_sine.ogg"))
    print("wrote test_sine.wav / test_sine.ogg")


if __name__ == "__main__":
    main()
