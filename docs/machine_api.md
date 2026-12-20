# Machine API — the three languages side by side (2026-11-01)

mruby, MicroPython and SG BASIC offer the same `Machine` methods. Ruby is the
reference; the others follow these spelling rules:

- **Python**: the Ruby name without `?` (`pad_pressed?` → `pad_pressed`). Ruby
  `x=` setters are properties (`Machine.mode = 3`) or the same name with an argument.
- **BASIC**: the Ruby name without `_` and `?`, case-insensitive
  (`pad_pressed?` → `PadPressed`). FrameBuffer methods sit on `Machine` itself
  (`Machine.PSet`); LowRes methods get the prefix `Lr` (`Machine.LrObj`), Bitmap
  methods `Bm` (`Machine.BmPSet`). Ruby setters are assignments (`Machine.Mode = 3`).
- What Ruby returns as a **Hash** (`video_info`, `sys_info`, `mouse`, `tablet`,
  `pad(i)`, `storage(i)`) BASIC returns one field at a time:
  `Machine.VideoInfo("frames")`, `Machine.Pad(0, "hat")`, `Machine.Storage(0, "mb")`
  (the same key names). Pairs (`pad_dir`, `pad_stick`, `cursor`) are split:
  `PadDirX(i)` / `PadDirY(i)`, `PadStickX(i[,side[,dead]])` / `PadStickY(...)`,
  `CursorX` / `CursorY`.
- Constants: Ruby `Machine::TEXT_BOLD`, Python `Machine.TEXT_BOLD`, BASIC
  `Machine.TEXT_BOLD` (all three spellings of each are listed once below).
- Booleans: Ruby / Python `true` / `false`; BASIC `-1` / `0`.

Status column: ✓ = present. Anything missing is a bug — add it.

## Machine

| Ruby | Python | BASIC | Notes |
|---|---|---|---|
| `mode` / `mode=` | `mode` (property), `set_mode` | `Mode` (`=`), `Screen` | 0..9 |
| `fb_visible?` / `fb_visible=` | `fb_visible` (property) | `FbVisible` (`=`) | |
| `text_visible?` / `text_visible=` | `text_visible` (property) | `TextVisible` (`=`) | |
| `lowres_small?` / `lowres_small=` | `lowres_small` (property) | `LowresSmall` (`1` / `0`、引数なしで読む) | 2026-11-13: 次の画面モードの切り替えで、ローレゾ面はパターン 16KB でよい。立てないと借りずに開く形は 32KB・16 本以上で、テキスト面のあるモード 3〜6 では VGM の合成の区画を借り、VGM を鳴らせない。VGM を同時に鳴らすプログラム（jumps_vgm）は立てる。SGX は `SGX_MODE_LR_SMALL` |
| `lowres_planes` / `lowres_planes=` | `lowres_planes` (property) | `LowresPlanes` (`1`〜`4`、引数なしで読む) | 2026-11-29（α3）: 次の画面モードの切り替えで、ローレゾ面の BG を何面で開くか（1〜4、既定 2）。3・4 面は面ごとにマップが 8KB 増える。面の番号（`scroll`・`bg_visible`・`map`・`raster` など）は 0〜面数-1。SGX は `SGX_MODE_LR_ONE_BG` / `SGX_MODE_LR_BG3` / `SGX_MODE_LR_BG4` |
| `vsync([n])` | `vsync([n])` | `VSync [n]` | also updates the pad snapshot |
| `rgb(r,g,b)` | `rgb(r,g,b)` | `RGB(r,g,b)` | 0..255 each → pixel value |
| `fb` | `fb` | (methods on `Machine`) | FrameBuffer |
| `bitmap` | `bitmap` | (`Bm*`) | Bitmap (mode 7) |
| `lowres` | `lowres` | (`Lr*`) | LowRes (modes 3..6, 8..9) |
| `ms` | `ms` | `Ms` | ms since boot |
| `clock_set?` | `clock_set` | `ClockSet` | NTP has set the clock |
| `key` | `key` | `Key` | nil / None / -1 when none |
| `wait_key` | `wait_key` | `WaitKey` | |
| `clear_keys` | `clear_keys` | `ClearKeys` | |
| `keyboard?` | `keyboard` | `Keyboard` | |
| `key_down?(k)` | `key_down(k)` | `KeyDown(k)` | |
| `key_name(k)` | `key_name(k)` | `KeyName(k)` | |
| `video_info` | `video_info` | `VideoInfo(key)` | keys: timing mode_name fb line_hz frame_hz frames underrun fifo_stall recover late_start late_render pair_max (BASIC: pair_max0 / pair_max1) |
| `core_stat` | `core_stat()` | `CoreStat(key)` | 2026-11-24 (ABI 5.17/5.19): Core 0 utilization & rendering stats. keys: `idle_pct` `busy_pct` `sub_pct` `idle_us` `busy_us` `sub_us` `pair_max` (`pair_max0`/`pair_max1`) `pairs` (`pairs0`/`pairs1`) `min_ready` `wait_pct` `wait_us` (2026-12-04, ABI 5.34: time Core 0 waited for the FB fetch inside pairs). 2026-12-04: `busy_*` and `pair_max` count drawing only (the FB fetch wait is excluded; the wait-inclusive pair time is `video_info` `pair_max`) |
| `core_id` | `core_id()` | `CoreId` | 2026-11-24 (ABI 5.19): current CPU core (`0` = Core 0, `1` = Core 1). Scripts always run on Core 1 |
| `tasks` | `tasks()` | `TaskCount` / `TaskInfo(i, key)` | 2026-11-24 (ABI 5.19): list of all RTOS + Core 0 tasks. keys: `name` `state` `core` (`0`/`1`) `prio` `base_prio` `current` `suspended` `qmi` `stack_size` `stack_unused` `run_us` `switches`. (`task_create` / `task_create_core0` are SGX ABI only) |
| `sys_info` | `sys_info` | `SysInfo(key)` | keys: uptime mem_free mem_largest usb_devices hubs pads usb_reinit usb_wedged keyboard kbd_vid kbd_pid kbd_leds mouse |
| `heap_reserve(n)` | `heap_reserve(n)` | `HeapReserve n` / `Machine.HeapReserve(n)` | raise the minimum heap (64KB default, 4MB max); returns the reserved total |
| `heap_info` | `heap_info()` | `HeapInfo("key")` | keys: min total used free (BASIC: min total free peak) |
| `heap_total` / `heap_free` / `heap_min` | — | — | Ruby only (Python: `heap_info()`) |
| `mouse` | `mouse` | `Mouse(key)` | keys: connected buttons x y wheel |
| `tablet` | `tablet` | `Tablet(key)` | keys: connected ready name proximity tool x y pressure x_max y_max pressure_max tip button1 button2 pad wheel |
| `pad(i)` | `pad(i)` | `Pad(i, key)` | nil when not connected (BASIC: `Pad(i,"connected")`); keys: vid pid hat buttons buttons_n axes (BASIC: axis0..axis5) |
| `storage(i)` | `storage(i)` | `Storage(i, key)` | keys: vendor product mb (BASIC: "connected" too) |
| `pad_update` | `pad_update` | `PadUpdate` | |
| `pad_button?(i,n)` | `pad_button(i,n)` | `PadButton(i,n)` | n = `PAD_*` |
| `pad_pressed?(i,n)` | `pad_pressed(i,n)` | `PadPressed(i,n)` | |
| `pad_released?(i,n)` | `pad_released(i,n)` | `PadReleased(i,n)` | |
| `pad_dir(i)` | `pad_dir(i)` | `PadDirX(i)` / `PadDirY(i)` | -1 / 0 / 1 |
| `pad_axis(i,a[,dead])` | `pad_axis(i,a[,dead])` | `PadAxis(i,a[,dead])` | -1.0..1.0 with dead zone |
| `pad_stick(i,side[,dead])` | `pad_stick(i,side[,dead])` | `PadStickX` / `PadStickY` | side "left" / "right" |
| `pad_rumble(i,weak,strong)` | — | — | DS3 only. weak 0/1, strong 0..255 |
| `text_attr` / `text_attr=` | `text_attr()` / `set_text_attr` | `TextAttr` (`=`) | |
| `tattr(fg[,bg[,flags]])` | `tattr(...)` | `TAttr(...)` | |
| `text_color(fg[,bg])` | `text_color(...)` | `TextColor fg[,bg]` | |
| `locate(x,y)` | `locate(x,y)` | `Locate x,y` | |
| `cursor` | `cursor` | `CursorX` / `CursorY` | |
| `text_clear([attr])` | `text_clear([attr])` | `TextClear [attr]` | |
| `text_put(x,y,s[,attr])` | `text_put(...)` | `TextPut x,y,s[,attr]` | |
| `text_attr_at(x,y,attr)` | `text_attr_at(...)` | `TextAttrAt x,y,attr` | |
| `text_get(x,y)` | `text_get(x,y)` | `TextGet(x,y)` | Ruby / Python: [char, attr]; BASIC: the character (`TextAttrAt(x,y)` reads the attribute) |
| `text_cols` / `text_rows` | `text_cols` / `text_rows` | `TextCols` / `TextRows` | |
| `pages` | `pages` | `Pages` | |
| `display_page` / `=` | `display_page` (property) | `DispPage` (`=`) | |
| `write_page` / `=` | `write_page` (property) | `WritePage` (`=`) | |
| `fb_palette(i[,r,g,b])` | `fb_palette(...)` | `FbPalette(i[,r,g,b])` | get: [r,g,b] (BASIC: RGB555 value) |
| `Machine::GPIO` | `machine.GPIO` | (`Machine.Gpio*`) | GPIO (SIO) — see below |
| `Machine::PIO2` | `machine.PIO2` | (`Machine.Pio2*`) | PIO2（sgcore では PIO0〜2 選択可） — see below |
| `Machine::ADC` | `machine.ADC` | (`Machine.Adc*`) | ADC — see below |
| `Machine::MCULink` | `machine.MCULink` | (`Machine.Ml*`) | MCULINK リンク層（ABI 5.51） — see below |
| `Machine::Music` | `machine.Music` | (`Machine.Music*`) | music player — see below |
| `Machine::MIDI` | `machine.MIDI` | (`Machine.Midi*`) | MIDI — see below |
| `Machine::Archive` | `machine.Archive` | (`Machine.Arc*`) | compression and archives — see below |

Python: `machine.Music` / `machine.MIDI` / `machine.GPIO` / `machine.PIO2` / `machine.Archive` are **namespace
instances**, not types (MicroPython's type objects apply a self-type check to built-in
functions with arguments). The prelude also exposes them as `M.Music` / `M.MIDI` /
`M.GPIO` / `M.PIO2`.

## Music (`Machine::Music` / `machine.Music` / `Machine.Music*`)

The firmware music port (ABI 4.4): VGM/VGZ, MP3, OGG and WAV are played by the
background task. It is separate from `Sound` (the SMF/SGT sequencer); the
music stream uses port 0, so the game sound effects should use another port.

| Ruby | Python | BASIC | Notes |
|---|---|---|---|
| `Machine::Music.play(path[,loop])` | `machine.Music.play(path[,loop])` | `Machine.MusicPlay path[,loop]` | 0 = started, negative = error; loop is a boolean |
| `Machine::Music.stop` | `machine.Music.stop()` | `Machine.MusicStop` | |
| `Machine::Music.pause(on)` | `machine.Music.pause(on)` | `Machine.MusicPause on` | |
| `Machine::Music.playing?` | `machine.Music.playing()` | `Machine.MusicPlaying` | |
| `Machine::Music.paused?` | `machine.Music.paused()` | `Machine.MusicPaused` | |
| `Machine::Music.volume(v)` | `machine.Music.volume(v)` | `Machine.MusicVolume v` | 0..254 (127 = 100%, 254 = 200%) |
| `Machine::Music.seek(ms)` | `machine.Music.seek(ms)` | `Machine.MusicSeek ms` | VGM cannot seek; MP3/OGG/WAV can (the firmware applies it on its next chunk) |
| `Machine::Music.position` / `length` | `...position()` / `length()` | `Machine.MusicPosition` / `MusicLength` | ms. MP3 uses Xing/Info/VBRI, OGG the last page granule; without those it is an estimate |
| `Machine::Music.format` | `...format()` | `Machine.MusicFormat` | `MUSIC_MP3` / OGG / WAV / VGM |
| `Machine::Music.title` | `...title()` | `Machine.MusicTitle` | VGM GD3 title, or the file name |
| `Machine::Music.underruns` / `load` | `...underruns()` / `load()` | `Machine.MusicUnderruns` / `MusicLoad` | playback diagnostics (all formats) |

Constants: Ruby `Machine::Music::LOOP` / `MP3` / `OGG` / `WAV` / `VGM`,
Python `machine.Music.LOOP` etc., BASIC `Machine.MUSIC_LOOP` etc.

## Archive (`Machine::Archive` / `machine.Archive` / `Machine.Arc*`, 2026-11-17)

Compression and archives (SGX ABI 5.12, `src/archive/`). Formats: `STORE` `DEFLATE` `ZLIB` `GZIP` `BZIP2`
`LZMA` (.lzma) `XZ`. Archives: ZIP (store / deflate / bzip2 / LZMA), 7z (LZMA, solid), tar and
.tar.gz / .tar.bz2 / .tar.xz / .tar.lzma; the kind comes from the archive name. The work area is in PSRAM
(the firmware picks a smaller level if the level does not fit; when the plain PSRAM is short and the FB is not shown, it borrows the four FB pages and clears them afterwards, so FB contents drawn earlier are lost). ESC stops a long call. Errors raise
`RuntimeError` (Ruby) / `OSError` (Python) with the reason; BASIC returns a negative number and
`Machine.ArcWhy` gives the reason.

| Ruby | Python | BASIC | Notes |
|---|---|---|---|
| `Machine::Archive.compress(s[,fmt[,level]])` | `machine.Archive.compress(b[,fmt[,level]])` | — | bytes; fmt defaults to GZIP, level to 6 (BASIC strings cannot hold bytes) |
| `Machine::Archive.decompress(s[,fmt])` | `machine.Archive.decompress(b[,fmt])` | — | fmt = nil / None: from the first bytes. Up to 4 MB |
| `Machine::Archive.compress_file(in,out[,fmt[,level]])` | `...compress_file(in,out[,fmt[,level]])` | `Machine.ArcCompressFile in$,out$[,fmt[,level]]` | one file (.gz .bz2 .xz .lzma) |
| `Machine::Archive.decompress_file(in,out)` | `...decompress_file(in,out)` | `Machine.ArcDecompressFile in$,out$` | the format from the file |
| `Machine::Archive.list(path)` | `machine.Archive.list(path)` | `n = Machine.ArcList(path$)` | Ruby: Array of Hash, Python: list of dict (`name` `size` `csize` `mtime` `crc` `dir`). BASIC: then `Machine.ArcName(i)` / `ArcSize(i)` / `ArcCsize(i)` / `ArcMtime(i)` / `ArcCrc(i)` / `ArcDir(i)` (0-based) |
| `Machine::Archive.extract(path[,dest[,only]])` | `...extract(path[,dest[,only]])` | `Machine.ArcExtract path$[,dest$[,only$]]` | the number of files written; folders are made, same names are replaced |
| `Machine::Archive.create(path,paths[,method[,level]])` | `...create(path,paths[,method[,level]])` | `Machine.ArcCreate path$,"a;b;c"[,method[,level]]` | the number of items; paths are files or folders (with everything under them). method: ZIP only (STORE DEFLATE BZIP2 LZMA) |
| — | — | `Machine.ArcWhy` | the reason of the last error |

Constants: Ruby `Machine::Archive::GZIP` etc., Python `machine.Archive.GZIP` etc., BASIC `Machine.ARC_GZIP` etc.

## POSIX IPC (`Machine::SharedMemory` … / `machine.SharedMemory` … / `Machine.Shm*` …, 2026-12-12)

Shared memory, message queues, named semaphores and named mutexes, shared between programs by name
(SGX ABI 5.42, `src/ipc/`; see `docs/sgx_abi.md` §5.54). Every language, SGX and the shell commands
(`ipcs` `ipcrm` `shm` `mq` `sem`) see the same names. Names: 1–31 printable ASCII characters without
space and `/` (a leading `/` is ignored); one name space per kind; 32 names in all. Named objects stay
until unlinked; a program's handles are closed (and its mutexes released) when it ends.
Timeouts are in seconds: nil / None / omitted = wait forever, 0 = do not wait. ESC (or `ends`) stops a wait.
Errors raise `RuntimeError` (Ruby; bad arguments `ArgumentError`) / `OSError` (Python; `ValueError`);
BASIC returns a negative number (`Machine.IPC_NOENT` etc.).

| Ruby | Python | BASIC | Notes |
|---|---|---|---|
| `s = Machine::SharedMemory.open(name[, size[, flags]])` | `s = machine.SharedMemory(name[, size[, flags]])` | `s = Machine.ShmOpen(name$[, size[, flags]])` | flags default: CREAT when size > 0, else open only. Up to 2 MB, zero-filled |
| `s.size` / `s.address` | `s.size()` / `s.address()` | `Machine.ShmSize(s)` / `ShmAddress(s)` | the address is the same for every program |
| `s.read([off[, len]])` / `s.write(off, str)` | `s.read([off[, n]])` / `s.write(off, data)` | `a$ = Machine.ShmRead(s, off[, len])` / `Machine.ShmWrite s, off, a$` | BASIC strings: up to 255 bytes |
| — | — | `Machine.ShmPeek(s, off)` / `Machine.ShmPoke s, off, byte` | one byte |
| `q = Machine::MessageQueue.open(name[, maxmsg[, msgsize[, flags]]])` | `q = machine.MessageQueue(name[, maxmsg[, msgsize[, flags]]])` | `q = Machine.MqOpen(name$[, maxmsg[, msgsize[, flags]]])` | created if missing (0 = 10 messages of 256 bytes) |
| `q.send(str[, prio[, timeout]])` → true / false | `q.send(data[, prio[, timeout]])` → True / False | `r = Machine.MqSend(q, a$[, prio[, timeout]])` | prio 0–31; false / `IPC_TIMEDOUT` when full after the timeout |
| `q.receive([timeout])` → `[str, prio]` / nil | `q.receive([timeout])` → `(bytes, prio)` / None | `a$ = Machine.MqReceive(q[, timeout])`, then `Machine.IpcStatus` (0 = got one), `MqPrio`, `MqLength` | highest priority first, FIFO within a priority |
| `q.attr` → `{maxmsg:, msgsize:, curmsgs:}` | `q.attr()` → dict | `Machine.MqCount(q)` / `MqMaxMsg(q)` / `MqMsgSize(q)` | |
| `m = Machine::Semaphore.open([name[, value[, flags]]])` | `machine.Semaphore([name[, value[, flags]]])` | `Machine.SemOpen([name$[, value[, flags]]])` | no name = private to the program |
| `m.wait([timeout])` → bool / `m.post` / `m.value` | `.wait([t])` / `.post()` / `.value()` | `Machine.SemWait(m[, t])` (0 = got it) / `SemPost m` / `SemValue(m)` | |
| `x = Machine::Mutex.open([name[, flags]])` | `machine.Mutex([name[, flags]])` | `Machine.MutexOpen([name$[, flags]])` | recursive within the locking task (unlock as many times as locked); only that task may unlock it |
| `x.lock([timeout])` → bool / `x.unlock` / `x.synchronize { }` | `.lock([t])` / `.unlock()` / `with x:` | `Machine.MutexLock(x[, t])` (0 = got it) / `MutexUnlock x` | |
| `obj.close` / `obj.closed?` | `obj.close()` | `Machine.IpcClose h` | |
| `Machine::SharedMemory.unlink(name)` (each class) / `Machine::IPC.unlink(name[, kind])` | `machine.SharedMemory.unlink(name)` / `machine.IPC.unlink(name[, kind])` | `Machine.IpcUnlink name$[, kind]` | open handles keep working; kind 0 = any |
| `Machine::IPC.list` → Array of Hash | `machine.IPC.list()` → list of dict | `n = Machine.IpcList`, then `IpcName(i)` `IpcKind(i)` `IpcRefs(i)` `IpcSize(i)` `IpcCount(i)` `IpcValue(i)` `IpcUnlinked(i)` | keys `kind` `name` `refs` `unlinked` `size` `maxmsg` `curmsgs` `value`; `kind` is `:shm` `:mq` `:sem` `:mutex` (Ruby), `"shm"` … (Python), the `IPC_*` number (BASIC) |

Constants: `Machine::IPC::SHM` `MQ` `SEM` `MUTEX` `CREAT` `EXCL`, `machine.IPC.SHM` …,
BASIC `Machine.IPC_SHM` … `IPC_CREAT` `IPC_EXCL` `IPC_TIMEDOUT` `IPC_NOENT` `IPC_EXIST`.
Samples: `samples/ipc/` (`counter` `send` `recv` `hold` in each language, `ipctest.rb`, and the mixed
shell scripts `s2.csh`–`s5.csh` (run from `S:/ipc` with `source`) together with `S:/bin/ipctest.sgx`).

## MIDI (`Machine::MIDI` / `machine.MIDI` / `Machine.Midi*`)

C ボードの DIN MIDI（UART1 GP42/43、31250 8N1）と USB MIDI ホスト。
経路のビットは DIN = 1、USB = 2。

| Ruby | Python | BASIC | Notes |
|---|---|---|---|
| `Machine::MIDI.available?` | `machine.MIDI.available()` | `Machine.MidiAvailable` | C のみ true |
| `Machine::MIDI.usb?` | `machine.MIDI.usb()` | `Machine.MidiUSB` | USB MIDI ホストが接続中 |
| `Machine::MIDI.bytes` | `machine.MIDI.bytes()` | `Machine.MidiBytes` | 読めるバイト数 |
| `Machine::MIDI.read([max])` | `machine.MIDI.read([max])` | `Machine.MidiRead [n]` | バイト列（BASIC は文字列） |
| `Machine::MIDI.write(s)` | `machine.MIDI.write(s)` | `Machine.MidiWrite s$` | 書けたバイト数 |
| `Machine::MIDI.input_route` / `output_route` | `...input_route()` / `output_route()` | `Machine.MidiInputRoute` / `MidiOutputRoute` | bit0 DIN, bit1 USB |
| `Machine::MIDI.set_route(in,out)` | `machine.MIDI.set_route(in,out)` | `Machine.MidiSetRoute in,out` | |

Constants: `Machine::MIDI::DIN` / `USB`, `machine.MIDI.DIN` / `USB`,
BASIC `Machine.MIDI_DIN` / `MIDI_USB`.

## GPIO (`Machine::GPIO` / `machine.GPIO` / `Machine.Gpio*`)

SIO の入出力。ピンは 0〜47。空きピンは基板で違う（**【訂正 2026-12-01】**F ボードは GP18〜43、C ボードは GP34〜41。旧 P ボードは GP42/43・GP46/47。
GP44/45 はコンソール、C の 42/43 は MIDI、46/47 は ADC）。PSRAM・VGA・音源・基板判別に使っているピンは触らないこと。

| Ruby | Python | BASIC | Notes |
|---|---|---|---|
| `Machine::GPIO.init(pin)` | `machine.GPIO.init(pin)` | `Machine.GpioInit pin` | 入力、プル無し |
| `Machine::GPIO.set_dir(pin, out)` | `machine.GPIO.set_dir(pin, out)` | `Machine.GpioSetDir pin,out` | true = 出力 |
| `Machine::GPIO.set_pull(pin, pull)` | `machine.GPIO.set_pull(pin, pull)` | `Machine.GpioSetPull pin,pull` | `PULL_NONE` / `PULL_UP` / `PULL_DOWN` |
| `Machine::GPIO.set_function(pin, func)` | `machine.GPIO.set_function(pin, func)` | `Machine.GpioSetFunction pin,func` | `FUNC_SIO` = 5、`FUNC_PIO2` = 8、`FUNC_NULL` = 0x1F |
| `Machine::GPIO.put(pin, v)` | `machine.GPIO.put(pin, v)` | `Machine.GpioPut pin,v` | |
| `Machine::GPIO.get(pin)` | `machine.GPIO.get(pin)` | `Machine.GpioGet(pin)` | パッドのレベル |

Constants: Ruby `Machine::GPIO::IN` / `OUT` / `PULL_*` / `FUNC_*`、Python `machine.GPIO.*`、BASIC `Machine.GPIO_*`。

## PIO2 (`Machine::PIO2` / `machine.PIO2` / `Machine.Pio2*`)

PIO2 をユーザーに開放したもの。PIO0 は映像、PIO1 は音源 0〜3 が使う。PIO2 は 1 つのプログラムが占有し、
終わるとファームが SM・命令メモリ・FIFO を片づける。GPIOBASE は 16 なので使えるピンは 16〜47。
命令は pioasm（RP2350、絶対ピン番号）の 16 ビット語をそのまま渡す。

| Ruby | Python | BASIC | Notes |
|---|---|---|---|
| `available?` | `available()` | `Machine.Pio2Available` | このプログラムが使えるか |
| `available_mask` | `available_mask()` | `Machine.Pio2Mask` | 2026-12-20 (ABI 5.50): 利用可能 PIO マスク（sgnano=`0x4`、sgcore=`0x7`） |
| `select([idx])` | `select([idx])` | `Machine.Pio2Select([idx])` | 2026-12-20 (ABI 5.50): 対象 PIO（0..2）を切替。省略または負で現在値 |
| `set_gpio_base(pio, base)` | `set_gpio_base(pio, base)` | `Machine.Pio2GpioBase(pio, base)` | 2026-12-20 (ABI 5.50): 指定 PIO の GPIOBASE を 0 または 16 に設定 |
| `load([words])` | `load([words])` | `Machine.Pio2Insn i,w` → `Machine.Pio2Load(n)` | 載せた位置（0〜31）を返す |
| `insn(i, w)` / `load_staged(n)` | 同左 | 同上 | 配列を渡せない言語用 |
| `gpio_init(pin)` | `gpio_init(pin)` | `Machine.Pio2GpioInit pin` | ピンを PIO2 の入力に（16〜47） |
| `sm_claim(sm)` / `sm_unclaim(sm)` | 同左 | `Machine.Pio2SmClaim` / `Pio2SmUnclaim` | SM 0〜3 |
| `sm_config(sm, off[, div_int, div_frac8, wrap_top, wrap_bottom, fifo_join])` | 同左 | `Machine.Pio2SmConfig sm,off[,div,frac,top,bottom,join]` | 初期設定 |
| `sm_pins(sm[, out_base, out_count, set_base, set_count, in_base, sideset_base, sideset_count, sideset_opt, sideset_pindirs, jmp_pin])` | 同左 | `Machine.Pio2SmPins ...` | ピンの割り当て |
| `sm_shift(sm[, out_dir, out_auto, out_thresh, in_dir, in_auto, in_thresh])` | 同左 | `Machine.Pio2SmShift ...` | シフト |
| `sm_clkdiv(sm, div[, frac8])` | 同左 | `Machine.Pio2SmClkdiv ...` | 分周を後から変える |
| `sm_enable(sm, on)` | 同左 | `Machine.Pio2SmEnable sm,on` | |
| `sm_restart` / `sm_clear_fifos` / `sm_drain_tx` | 同左 | `Machine.Pio2SmRestart` / `SmClearFifos` / `SmDrain` | |
| `sm_exec(sm, insn)` | 同左 | `Machine.Pio2SmExec sm,insn` | 命令を 1 つ実行 |
| `sm_put(sm, v)` / `sm_get(sm)` | 同左 | `Machine.Pio2SmPut` / `Pio2SmGet` | 待たない。Ruby/Python の get は空なら nil / None |
| `sm_tx_level` / `sm_rx_level` / `sm_tx_full?` / `sm_rx_empty?` | 同左 | `Pio2SmTxLevel` / `Pio2SmRxLevel` / `Pio2SmTxFull` / `Pio2SmRxEmpty` | FIFO の状態 |
| `sm_set_pins(sm, base, values, count)` | 同左 | `Machine.Pio2SmSetPins ...` | bit0 = base |
| `sm_set_pindirs(sm, base, dirs, count)` | 同左 | `Machine.Pio2SmSetPindirs ...` | 1 = 出力 |
| `irq_flags` / `irq_clear(mask)` | 同左 | `Machine.Pio2IrqFlags` / `Pio2IrqClear` | PIO2 の IRQ（下位 8 ビット） |

Constants: `SM_MAX` = 4、`PIN_MIN` = 16、`PIN_MAX` = 47、`FIFO_JOIN_NONE` / `FIFO_JOIN_TX` / `FIFO_JOIN_RX`、
`SHIFT_RIGHT` / `SHIFT_LEFT`。

ピンを使わない自己テスト（`pull block` / `mov isr, osr` / `push block`）:

```ruby
pio = Machine::PIO2
pio.sm_claim(0)
off = pio.load([0x80A0, 0xA0C7, 0x8020])
pio.sm_config(0, off, 1, 0, off + 2, off, 0)
pio.sm_enable(0, true)
pio.sm_put(0, 0x12345678)
v = nil
1000.times { v = pio.sm_get(0); break if v }
pio.sm_enable(0, false)
pio.sm_unclaim(0)
```

## MCULink (`Machine::MCULink` / `machine.MCULink` / `Machine.Ml*`, 2026-12-20)

RP2350 同士の PIO/SPI 基板間リンクおよびメモリ内ループバック（SGX ABI 5.51、`src/gpio/mculink_fw.c`）。
本流 `sgnano` と `sgcore` の双方で利用できる。

| Ruby | Python | BASIC | Notes |
|---|---|---|---|
| `Machine::MCULink.open(opts={})` | `machine.MCULink.open(**kw)` | `Machine.MlOpen(transport, ...)` | ハンドル `0..3`（負はエラー）。`transport`: `LOOPBACK` / `RP2_PIO` / `RP2_SPI` |
| `Machine::MCULink.close(h)` | `machine.MCULink.close(h)` | `Machine.MlClose(h)` | リンクを閉じる |
| `Machine::MCULink.poll(h)` | `machine.MCULink.poll(h)` | `Machine.MlPoll(h)` | 送受信を 1 歩進め、状態（`STOPPED` / `HANDSHAKE` / `UP`）を返す |
| `Machine::MCULink.send(h, str)` | `machine.MCULink.send(h, data)` | `Machine.MlSend(h, s$)` | DATA フレームを送信（バイト数または負） |
| `Machine::MCULink.recv(h[, max])` | `machine.MCULink.recv(h[, max])` | `Machine.MlRecv$(h)` | 受信データ（無ければ nil / None / `""`） |
| `Machine::MCULink.state(h)` | `machine.MCULink.state(h)` | `Machine.MlState(h)` | 現在のリンク状態 |
| `Machine::MCULink.mtu(h)` | `machine.MCULink.mtu(h)` | `Machine.MlMtu(h)` | 最大ペイロード長 |
| `Machine::MCULink.tx_space(h)` | `machine.MCULink.tx_space(h)` | `Machine.MlSpace(h)` | 送信リング空きバイト数 |
| `Machine::MCULink.stats(h)` | `machine.MCULink.stats(h)` | `Machine.MlStats(h, idx)` | 統計（Ruby: Hash、Python: dict、BASIC: 0..11 の項目番号） |

Constants: Ruby `Machine::MCULink::LOOPBACK` / `RP2_PIO` / `RP2_SPI` / `IF_SPI_X1..X16` / `IF_DVP8` /
`F_TX_REVERSE` / `F_RX_REVERSE` / `F_TX_ONLY` / `F_RX_ONLY` / `STOPPED` / `HANDSHAKE` / `UP`、
Python `machine.MCULink.*`（同名）。

## ADC (`Machine::ADC` / `machine.ADC` / `Machine.Adc*`)

**【訂正 2026-12-01】**F ボードは GP40〜43（ADC0〜3）の単発 `read` だけで、連続取り込み `start` は `SGX_ENODEV`。C ボードは GP46/47（ADC6/7、専用 L/R）と GP40/41（A6/A7、ADC0/1）を選べる。旧 P ボードは GP40/41（ADC0/1、L/R）。
単発の読み取りと、96kHz のステレオ入力をボイス 0 で鳴らす連続取り込みがある。ADC は 1 つなので、
連続取り込みの間は `read` が `-EBUSY` になる。

| Ruby | Python | BASIC | Notes |
|---|---|---|---|
| `Machine::ADC.pins` | `machine.ADC.pins()` | `Machine.AdcPins` / `AdcPin(i)` | 使えるピン（C: 40,41,46,47 / F: 40,41,42,43（単発の読み取りだけ）。2026-12-04 訂正: 以前は P: 40,41 と書いていた） |
| `Machine::ADC.can_read?(pin)` | `machine.ADC.can_read(pin)` | `Machine.AdcCanRead(pin)` | |
| `Machine::ADC.read(pin)` | `machine.ADC.read(pin)` | `Machine.AdcRead(pin)` | 0〜4095、負 = エラー |
| `Machine::ADC.start(l=0, r=0)` | `machine.ADC.start(l=0, r=0)` | `Machine.AdcStart [l, r]` | 0,0 = 基板の既定 L/R。C の A6/A7 は 40,41 |
| `Machine::ADC.stop` | `machine.ADC.stop()` | `Machine.AdcStop` | |
| `Machine::ADC.active?` | `machine.ADC.active()` | `Machine.AdcActive` | |
| `Machine::ADC.stats` | `machine.ADC.stats()` | `Machine.AdcStats("peak0")` | frames dropped underruns fifo_over peak0 peak1 dc0 dc1 |
| `Machine::ADC.temperature` | `machine.ADC.temperature()` | `Machine.AdcTemperature` | RP2350 内蔵温度センサ（℃）。ADC 使用中は nil / None / -999 |

`start` の `l` は低い側（偶数チャンネル）、`r = l + 1`。`stats` の peak は読むと 0 に戻る。
ADC として使ったピンは `Machine::GPIO.init(pin)` で GPIO に戻せる。
温度は RP2350 の内蔵センサ（ADC のチャンネル 8）。ADC 使用中は読めない。
生の波形を 1 ブロック取り込む `adc_capture` は SGX ABI だけ（3 言語は単発・連続・stats・温度まで）。

## FrameBuffer (`Machine.fb`)

| Ruby | Python | BASIC |
|---|---|---|
| `width` / `height` | ✓ | `Width` / `Height` |
| `bits_per_pixel` / `bytes_per_pixel` | ✓ | `BitsPerPixel` (`Bits`) / `BytesPerPixel` |
| `clear([c])` | ✓ | `Cls [c]` / `FbClear [c]` |
| `pset(x,y,c)` / `pget(x,y)` | ✓ | `PSet` / `PGet` |
| `line` / `rect` / `fill_rect` | ✓ | `Line` / `Rect` / `FillRect` |
| `triangle` / `fill_triangle` | ✓ | `Triangle` / `FillTriangle` |
| `blit(sx,sy,w,h,dx,dy[,page[,key]])` | ✓ | `Blit ...` |
| `get_block(x,y,w,h)` | ✓ (bytes) | `GetBlock(x,y,w,h)` → a block number |
| `put_block(x,y,w,h,data[,key])` | ✓ | `PutBlock x,y,w,h,block[,key]` |

## LowRes (`Machine.lowres`)

| Ruby | Python | BASIC |
|---|---|---|
| `ready?` / `width` / `height` / `tiles` / `palettes` | ✓ | `LrReady` / `LrWidth` / `LrHeight` / `LrTiles` / `LrPalettes` |
| `planes`（開いた BG の面の数 0〜4、2026-11-29） | ✓ | `LrPlanes` |
| `palette(pal,i,r,g,b)` | ✓ | `LrPalette pal,i,r,g,b` (or `LrPalette(pal,i[,rgb555])`) |
| `pattern(tile,data)` | ✓ | `LrPattern tile,data$` (or per dot `LrPattern(tile,x,y[,c])`) |
| `map(pl,tx,ty,tile[,pal,h,v])` / `map_get` | ✓ | `LrMap pl,tx,ty,tile[,pal,h,v]` / `LrMapGet(pl,tx,ty[,"tile"/"pal"/"hflip"/"vflip"])` (no key: the raw 16-bit cell) |
| `fill_map(pl,tile[,pal])` | ✓ | `LrFillMap` |
| `scroll(pl,x,y)` | ✓ | `LrScroll` |
| `bg_visible(pl,on)` | ✓ | `LrBgVisible` (`LrShow`) |
| `obj_visible=` | ✓ (property) | `LrObjVisible on` (`LrObjShow`) |
| `obj(i,x,y,tile,w,h[,pal,pri,h,v,rot,scale])` | ✓ | `LrObj` |
|  ↳ `pri` | 0〜4（2026-11-29 から。数が大きいほど手前。T = max(面数, 2) として、優先度 T 以上 > BG0 > 優先度 T-1 > BG1 > … > BG(T-1) > 優先度 0。面数 2 以下は今までと同じ並びの一番手前に 3・4） | | |
|  ↳ `rot` / `scale` | 回転 0..239（1 段 1.5 度、240..255 は 0 と同じ）・拡大率 16 ビット 2 の補数（0 = 1 倍、-32768 = 1/512、32767 = 512）。中央が軸（2026-12-03） | | |
| `obj_move` / `obj_hide` / `obj_get` | ✓ | `LrObjMove` / `LrObjHide` / `LrObjGet(i,key)`（`obj_get` は `[x,y,tile,shown,rot,scale]`、BASIC は `"rot"` / `"scale"`） | |
| `clear` / `raster_clear` | ✓ | `LrClear` / `LrRasterClear` |
| `backdrop(y,r,g,b)` / `raster(pl,y,clut,sx,sy)` | ✓ | `LrBackdrop` / `LrRaster` |
| `raster_wave(pl,table,phase)` | ✓ | `LrRasterWave pl,table$,phase` |
| `m7_active?` | `m7_active` (property) | `LrM7Active` |
| `m7_affine(a,b,c,d,tx,ty)` | ✓ | `LrM7Affine a,b,c,d,tx,ty` |
| `m7_set(a,b,c,d,cx,cy,shx,svy)` | ✓ | `LrM7Set a,b,c,d,cx,cy,shx,svy` |
| `m7_line(l,u0,v0,du,dv)` | ✓ | `LrM7Line l,u0,v0,du,dv` |
| `m7_begin` / `m7_commit` / `m7_clear` | ✓ | `LrM7Begin` / `LrM7Commit` / `LrM7Clear` |
| `m7_over` / `m7_over=` | property | `LrM7Over [mode]` |
| `m7_plane` / `m7_plane=` | property | `LrM7Plane [plane]` |

M7（画面モード 8・9、2026-11-29）は BG0〜3 のうち 1 面のアフィン面（既定 BG0。2026-12-03）。値は 24.8 固定小数点（1.0 = 256）。
`m7_affine` は `u = a*x + b*y + tx`, `v = c*x + d*y + ty`、`m7_set` は SNES 式の中心 `(cx,cy)` とスクロール `(shx,svy)`（画素）。
`m7_over` は 0 = wrap、1 = transparent（`M7_WRAP` / `M7_TRANSPARENT` の定数もある）。
`m7_plane` は 0〜3。`m7_commit` で次のフレームの頭に切り替わる。

## Bitmap (`Machine.bitmap`, mode 7)

| Ruby | Python | BASIC |
|---|---|---|
| `ready?` / `width` / `height` | ✓ | `BmReady` / `BmWidth` / `BmHeight` |
| `clear` / `pset` / `pget` / `line` / `rect` / `fill_rect` | ✓ | `BmClear` / `BmPSet` / `BmPGet` / `BmLine` / `BmRect` / `BmFillRect` |
| `palette(i[,r,g,b])` | ✓ | `BmPalette` |
| `read(off,n)` / `write(off,s)` | ✓ | `BmRead(off,n)` / `BmWrite off,s$` (past the end: cut off, returns the count written) |

## Primitive drawing (2026-11-13, `SPEC_gfx.md`)

The same methods on `Machine.fb` (FrameBuffer), `Machine.bitmap` (Bitmap, mode 7) and `Machine::Image`.
Ruby / Python return the surface from the state and drawing methods, so calls chain (`fb.pen(c).brush(c2).ellipse(...)`).
BASIC: FrameBuffer members sit on `Machine` (`Machine.Ellipse`), the bitmap ones get `Bm` (`Machine.BmEllipse`), an image's get
`Img` with the handle first (`Machine.ImgEllipse h, ...`). `text_color` and `rgb` already belong to the text plane / Machine, so the
FrameBuffer ones in BASIC are `FbTextColor` / `FbRgb` (the bitmap and image ones are `BmTextColor` / `ImgTextColor`, `BmRgb` / `ImgRgb`).
Points: Ruby / Python take `[x0, y0, x1, y1, ...]` or `[[x0, y0], ...]`; BASIC takes up to 8 pairs as arguments, or none to use the
point buffer (`PtClear`, `PtAdd x, y, ...`, `PtBreak` between the contours of `PolyPolygon`, `PtCount`).

| Ruby | Python | BASIC | Notes |
|---|---|---|---|
| `reset_drawing` / `rgb(r,g,b)` | ✓ | `ResetDrawing` / `FbRgb(r,g,b)` | rgb: 0..31 to the surface's value (CLUT: the nearest palette number) |
| `pen(c[,w,style])` / `pen_ext(cap,join)` | ✓ | `Pen` / `PenExt` | `PS_*`, `CAP_*`, `JOIN_*`; width 1..64 |
| `brush(c[,style])` / `bk(mode[,c])` | ✓ | `Brush` / `Bk` | `BS_*` (solid, null, six hatches), `BK_TRANSPARENT` / `BK_OPAQUE` |
| `rop2(r)` / `fill_rule(r)` / `aa(on)` / `clip([l,t,r,b])` | ✓ | `Rop2` / `FillRule` / `Aa` / `Clip` | `R2_*`, `FILL_NONZERO` / `FILL_EVENODD`; clip with no arguments = whole surface |
| `matrix(a,b,c,d,e,f)` / `concat(...)` / `reset_matrix` / `get_matrix` | ✓ | `Matrix` / `Concat` / `ResetMatrix` / `GetMatrix(i)` | for the path coordinates only |
| `move_to` / `line_to` | ✓ | `MoveTo` / `LineTo` | |
| `polyline(pts)` / `polyline_to` / `poly_bezier` / `poly_bezier_to` | ✓ | `Polyline` / `PolylineTo` / `PolyBezier` / `PolyBezierTo` | bezier: 1 + 3k points |
| `arc` / `arc_to` / `pie` / `chord` `(l,t,r,b,xs,ys,xe,ye)` | ✓ | `Arc` / `ArcTo` / `Pie` / `Chord` | counter-clockwise from the start ray to the end ray |
| `angle_arc(x,y,r,start,sweep)` | ✓ | `AngleArc` | degrees |
| `rectangle` / `ellipse(l,t,r,b)` / `round_rect(l,t,r,b,ew,eh)` | ✓ | `Rectangle` / `Ellipse` / `RoundRect` | right and bottom are not included |
| `polygon(pts)` / `poly_polygon([pts, ...])` | ✓ | `Polygon` / `PolyPolygon` | |
| `begin_path` / `end_path` / `close_path` | ✓ | `BeginPath` / `EndPath` / `ClosePath` | |
| `path_move_to` / `path_line_to` / `path_quad_to` / `path_cubic_to` / `path_arc(cx,cy,r,a0,a1)` | ✓ | `PathMoveTo` / … / `PathArc` | Float coordinates through the matrix |
| `fill_path` / `stroke_path` / `fill_stroke_path` | ✓ | `FillPath` / `StrokePath` / `FillStrokePath` | |
| `bitblt(dx,dy,w,h,src[,sx,sy,rop,key])` | ✓ | `Bitblt` (src: 0 = fb, 1 = bitmap, or an image handle) | `SRCCOPY` … `WHITENESS`; key = transparent value |
| `stretch_blt(dx,dy,dw,dh,src,sx,sy,sw,sh[,rop,key])` | ✓ | `StretchBlt` | negative width / height mirrors |
| `draw_dib(dx,dy,dw,dh,bits,fmt,w,h[,palette,rop])` | ✓ (bytes) | `DrawDib dx,dy,dw,dh,bits$,fmt,w,h` | `DIB_*` |
| `font([face,height,weight,flags,escapement])` | ✓ | `Font` | `FONT_ROM` / `FONT_8X8`, `FW_*`, `FF_*`, escapement 0/900/1800/2700 |
| `font_file(path[,height,weight,flags,escapement])` | ✓ | `FontFile path$[,height,weight,flags,escapement]` | TrueType / OpenType。大きいフォントはページ読み。**ファイラーのメニュー「フォントをインストール」で `Fonts.cfg` の `dir=` へ写し、索引 `<フォント名>.ivs` を作ったフォントだけ使える**（未インストールは `-SGX_ENOENT`）。`path` は絶対パス・プログラムのフォルダ・`S:/SystemSettings/Fonts.cfg` の `名前=` / `dir=` から探す（推奨: `ipa_gothic` / `ipa_mincho` / `ipa_mj`）。BASIC は戻り値（0 か負）。`font(ROM)` かプログラムの終わりで返す |
| `text_color(c[,align,extra])` | ✓ | `FbTextColor` | `TA_*` |
| `text_alpha(body[,aa])` | ✓ | `TextAlpha body[,aa]` | 0..255。`body` = 本体、`aa` = AA の縁の強さ。RGB555 だけ。芯は `body`、縁は覆い × `aa` |
| `text_outline(c[,width])` | ✓ | `TextOutline c[,width]` | 縁の色と太さ（画素、0 = なし、上限 16） |
| `text_shadow(c,dx,dy[,strength])` | ✓ | `TextShadow c,dx,dy[,strength]` | 影の色・向きと距離（画素、±64）・強さ（0..255、0 = なし） |
| `text_texture(img[,scale,angle])` | ✓ | `TextTexture img[,scale,angle]` | 本体を画像で塗る。scale は %（100 = 1 倍）、angle は度。RGB555 だけ |
| `text_rotate(a)` | ✓ | `TextRotate a` | 8 ビット（0..239、1 ステップ 1.5 度、240..255 は 0）。最初の字のベースラインの周り。モード 2・3・4・7 |
| `text_out(x,y,s)` / `ext_text_out(x,y,opt,rect,s[,dx])` | ✓ | `TextOut` / `ExtTextOut x,y,opt,l,t,r,b,s$` | `ETO_OPAQUE`, `ETO_CLIPPED` |
| `draw_text(s,l,t,r,b[,flags])` | ✓ | `DrawText(...)` | the height; with `DT_CALCRECT` Ruby / Python return `[l,t,r,b]` |
| `text_extent(s)` | ✓ (tuple) | `TextExtentW(s$)` / `TextExtentH(s$)` | |

`Machine::Image`: Ruby `Machine::Image.new(w,h[,fmt])` / `.load(path[,fmt])`, Python `M.Image(w,h[,fmt])` / `M.Image.load(...)`,
BASIC `ImgNew(w,h[,fmt])` / `ImgLoad(path$[,fmt])` (a handle, negative on failure). `width` / `height` / `format`, `pset` / `pget`,
`clear([c])`, `free` (BASIC `ImgWidth(h)` … `ImgFree h`). Files: PNG, JPEG, GIF (the first picture), TIFF, WebP (2026-12-05;
lossy / lossless / alpha, the first frame of an animation), BMP; `fmt` is `FMT_RGB555` or `FMT_CLUT8` (the nearest colours of the
FB palette), plus `LOAD_NO_ORIENT` to keep the EXIF orientation as it is (by default it is applied). Images are freed when the program ends.

Save, EXIF and transforms (2026-12-05, SGX ABI 5.36):

| Ruby | Python | BASIC | Notes |
|---|---|---|---|
| `save(path[,quality,kind])` (fb / bitmap / image) | ✓ | `Save path$[,q,kind]` / `BmSave` / `ImgSave(h,path$[,q,kind])` (0 or negative) | kind `SAVE_PNG` / `SAVE_JPEG` / `SAVE_GIF` / `SAVE_TIFF` / `SAVE_WEBP` / `SAVE_BMP`, or from the extension. quality 1..100 for JPEG / WebP (0 = 90), 101 = lossless WebP. The image's alpha is kept in PNG / TIFF / WebP / BMP; GIF makes alpha < 128 transparent |
| `Machine::Image.exif(path)` → Hash or nil | `M.Image.exif(path)` → dict or None | `ImgExif(path$, key$)` | keys: `orientation`, `make`, `model`, `software`, `datetime`, `datetime_original`, `exposure`, `fnumber`, `focal` (Float), `iso`, `flash`, `width`, `height`, and with GPS `latitude` / `longitude` (degrees) / `altitude` (m). BASIC: the text keys give text, the others numbers; `present` and `gps` are 0 / 1 |
| `rotate(90\|180\|270)` / `flip_h` / `flip_v` | ✓ | `ImgRotate(h,deg)` / `ImgFlipH(h)` / `ImgFlipV(h)` | a new image (clockwise); the old one stays |
| `crop(x,y,w,h)` / `resize(w,h)` / `orient(n)` | ✓ | `ImgCrop(h,x,y,w,hh)` / `ImgResize(h,w,hh)` / `ImgOrient(h,n)` | resize: area average down / bilinear up (RGB555), nearest for CLUT. orient: turn an EXIF orientation 1..8 upright |
Checks: `samples/ruby/gfx.rb` / `samples/python/gfx.py` / `samples/basic/gfx.bas`; demos `gfxdemo.*` and `apps/gfxdemo`.
TrueType の見本: `samples/ruby/ttfdemo.rb` / `samples/python/ttfdemo.py` / `samples/basic/ttfdemo.bas` と `apps/ttfdemo`（同じ絵。フォントはファイラーのメニューでインストールしたもの）。
