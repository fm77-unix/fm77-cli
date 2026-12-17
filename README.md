# fm77-cli

A standalone **FM-8 / FM-7 / FM-77 emulator** extracted from `common-src-project`
(Takeda.Toshiya's "Skelton for retropc emulator" / K.Ohta's FM-7 series emulator).
It has **no GUI dependency by default** and runs as a pure CLI emulator.

- Default build: **no SDL, X11, Windows or DirectX required**.
- Optional build: `-DWITH_SDL=ON` enables the SDL2 display backend (interface reserved).
- Supported machines: `_FM8`, `_FM7`, `_FMNEW7`, `_FM77` (default), `_FM77L4`, `_FM77AV`, `_FM77AV40`.
- The source is GPLv2, consistent with the upstream project. ROM images are not distributed.

---

## 1. Build

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
./build/fm77cli --help
```

Switch machine:

```bash
cmake -S . -B build-fm8  -DFM77CLI_MACHINE=_FM8
cmake --build build-fm8 -j4
```

Optional SDL2 backend:

```bash
cmake -S . -B build-sdl -DWITH_SDL=ON
cmake --build build-sdl -j4
./build-sdl/fm77cli --sdl ...     # a window is opened only when --sdl is given
```

Dependencies: a C++14 compiler, CMake 3.16+, pthread. The SDL build additionally needs SDL2.

---

## 2. Run modes

### Headless / batch (good for automation and kernel testing)

```bash
# Run 600 frames and export the final framebuffer as PPM
./build/fm77cli --frames 600 --snapshot screen.ppm -q

# Print CPU state (PC of the main and sub 6809)
./build/fm77cli --frames 60 --cpu-state

# Self-test: confirm the CPU is running and the framebuffer is allocated
./build/fm77cli --self-test
```

### Running CMOC-built 6809 programs (`run6809`)

`run6809` loads a raw binary or Motorola S-record into main RAM, points the main
CPU at it with interrupts masked, and runs the machine for N frames.  The
program reports through a RAM mailbox, so no console or ROM is needed.

```bash
./build-_FM7/run6809 -b prog.srec -a 0100 -s 7F00 -m 00F0 -r ../fm7 -f 120
# mailbox 00F0: 46 4D 00 31 ...
```

Two things to keep in mind on the FM-7: `$8000-$FFFF` is ROM while the boot ROM
is mapped (RAM is only `$0000-$7FFF`), and the CPU must be halted/released with
`SIG_CPU_BUSREQ` rather than `HALTREQ`, which never clears.

### Device-level memory probes (`fmprobe`)

A second binary, `fmprobe`, exercises the real memory map without executing any
6809 code: it programs the MMR ports (`$FD80-$FD93`), uses the sub-CPU halt latch
(`$FD05` bit 7) and the shared window (`$FC80-$FCFF`) through the devices.

```bash
./build/fmprobe --list
./build/fmprobe -r roms
# probe mmr_alias OK alias=1 isolation=1 switch=1 restore=1 remap_sees_block=1 persist=1
# probe shared_window OK window_bytes=128 gated_running=1 access_halted=1 ...
```

Both CPUs are halted before probing, because without ROM images the reset code
would otherwise rewrite the probe's own memory. Results describe the *model*, not
silicon; `xv6-fm77/tests/hw` turns them into evidence for the kernel's
hardware-validation matrix.

### Script driven (timed key input)
```bash
./build/fm77cli --script scripts/hello.fms --snapshot out.ppm
```

Script commands:

| Command | Meaning |
| --- | --- |
| `wait N` | Wait for N frames |
| `key NAME` | Press and release a key (`ENTER`, `ESC`, `F1`, `SHIFT`, ...) |
| `type "text"` | Type characters one by one |
| `snapshot FILE` | Save the current framebuffer (PPM) |
| `quit` | Stop the run |

### Interactive terminal

```bash
./build/fm77cli --text        # ANSI truecolor character grid
./build/fm77cli --ascii       # monochrome ASCII art
./build/fm77cli               # no display, keyboard input + CPU run only
```

In terminal mode, typing sends keys to the emulator; `Ctrl-C` exits.

---

## 3. ROM images

This project ships **no** ROMs. Put ROMs in `roms/` (or point `--rom-dir` at a directory)
using the same filenames as the upstream emulator, for example for FM-77:

| File | Purpose |
| --- | --- |
| `BOOT_BAS.ROM` | BASIC boot ROM (0x200 bytes) |
| `BOOT_DOS.ROM` | DOS boot ROM |
| `BOOT_MMR.ROM` | MMR boot ROM |
| `BOOT_2HD.ROM` | 2HD boot ROM |
| `WB11_12.ROM` | Integrated FM-77 boot ROM (0x1000 bytes, preferred when present) |
| `SUBSYS_A.ROM` / `SUBSYS_B.ROM` / `SUBSYS_C.ROM` | Sub-CPU display firmware |
| `SUBSYSCG.ROM` | Sub-CPU font ROM |
| `FBASIC30.ROM` | FM-BASIC |

FM-8 additionally needs `BOOT_BAS8.ROM` and other `*8.ROM` files plus the bubble ROM.
See the `ROM_*` macros in `src/vm/fm7/fm7_common.h` for the full list.

Without ROMs the emulator still starts and runs (the CPU executes from RAM/default vectors),
but the screen is blank — `--self-test` passes in that case too.

---

## 4. Directory layout

```
fm77-cli/
├── CMakeLists.txt
├── src/
│   ├── common.cpp/h, config.cpp/h, emu.cpp/h, fifo.cpp/h, fileio.cpp/h, debugger.cpp
│   ├── vm/                 generic devices (6809/Z80/memory/FDC/sound...) + fm7/ + fmgen/
│   └── cli/
│       ├── osd.h/cpp       CLI platform abstraction (replaces win32/osd.*)
│       ├── main.cpp        CLI front end: batch / script / interactive / snapshot
│       ├── sdl_backend.cpp optional SDL2 backend (only with WITH_SDL=ON)
│       └── compat/         io.h / malloc.h POSIX compatibility shims
├── roms/                   place ROM images here (not distributed)
├── scripts/                example scripts
└── docs/PORTING-NOTES.md   extraction and porting notes
```

Removed during extraction: `vm/` subdirectories for all other machines (MSX, PC-98,
X1, MZ series, etc.), the DirectX/DirectInput/DirectSound front end under `win32/`,
`res/` resources, the `vc++2008/2013` project files, and the prebuilt zlib library.

---

## 5. Verification status

Verified locally (macOS / Apple clang 21 / CMake 4.5):

- Four machines — `_FM77`, `_FM8`, `_FM7`, `_FM77AV40` — all compile, link and run
  20 frames without crashing.
- Both the default build and the `WITH_SDL=ON` build succeed.
- `--self-test` passes (CPU PC advances + 640x400 framebuffer allocated).
- The framebuffer can be exported as PPM (for CI or image comparison).

Not yet verified: BASIC/DOS boot with real ROMs, floppy image I/O, sound (deliberately
silent in the CLI backend), and actual display output in the SDL window.

---

## 6. License

Upstream code: Copyright (C) Takeda.Toshiya / K.Ohta, GPLv2. The main license text is
`license/COPYING.txt`; the `license/` directory also keeps the third-party component
licenses bundled upstream (fmgen, KST32B, MAME v99x8, emu2212, np21w).
The CLI adaptation layer and build scripts are also provided under GPLv2.
ROM images are not distributed.
