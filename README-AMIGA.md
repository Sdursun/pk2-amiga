# Pekka Kana 2 for AmigaOS 3.x

An unofficial Amiga port of [Pekka Kana 2](https://github.com/danilolc/pk2), the
platform game by Janne Kivilahti (2003), ported to SDL by Samuli Tuomola and to
SDL2 by Danilo Lemos. Based on commit 89e9ecc (January 2021) of danilolc/pk2.
Please report problems of this port here, not to the original project.

A native AmigaOS 3 port: no SDL at run time. The game draws into an 8-bit
640x480 buffer which is copied to a custom screen.

## Requirements

- AmigaOS 3.x, 68020 or better **with FPU** (68030/40/60, PiStorm/Emu68, WinUAE)
- RTG (Picasso96 or CyberGraphX) for a 640x480 8-bit screen.
  Without RTG it opens an AGA 640x480 8-bit mode (needs a 31 kHz monitor
  and is slow because of the chunky to planar conversion).
- Plenty of fast RAM (tested with 480 MB; the real minimum isn't measured yet)
- `ahi.device` for sound (optional; the game uses the frequency set for unit 0), `lowlevel.library` for joystick / CD32 pad (optional)

## Running

Unpack the release archive on the Amiga (keep the `res` directory next to the
executable), or copy `bin-amiga/` there after building it, and start `PekkaKana2` from the Shell or with an icon. The game makes its own
256 KB stack. Settings and saves go to `res/data/`.

Arguments as on the PC: `dev` (cheats), `fps` (show frames per second),
`test "rooster island 1/level001.map"` (start a level directly).
`Set PK2_PROFILE 1` before starting logs per frame timings. On a 60 Hz RTG screen the
game runs in step with the display; `Set PK2_NOVSYNC 1` turns that off.

The log is in `res/data/log.txt`. `Set PK2_SERIAL 1` before starting also sends
it to the serial port (survives a crash, but makes loading much slower).

Controls: arrows, Left Alt (walk slow), Ctrl (attack 1), Left Shift (attack 2),
Space (gift), Esc. Joystick in port 2: up = jump, fire = attack 1.
Xbox pads work with analog stick and rumble through the
[xbox360w](https://github.com/mariuszk911/x360w-class) USB class. Connect the pad
before starting the game, or choose "use game controller" in the controls menu.
Ctrl-C (or `Break`) from the Shell quits.

## Icon

`src/amiga/PekkaKana2.info` is a 64x64 GlowIcon (OS 3.5+, 32 colours, one of
them transparent) with a 4 colour image for older Workbenches. It is made from
`res/gfx/manual/pekka.png` with (needs Python and Pillow):

    python tools/make_glowicon.py res/gfx/manual/pekka.png src/amiga/PekkaKana2.info

`src/amiga/drawer.info` is the same image as a drawer icon.

## Building

Cross compiled with Bebbo's amiga-gcc in Docker:

    ./build-amiga.sh          # bin-amiga/PekkaKana2
    ./build-amiga.sh dist     # also copies the game data, icon and licences
    ./build-amiga.sh clean    # objects and executable (keeps bin-amiga/res)

## How the port works

| Part | Where |
|---|---|
| Minimal SDL2 subset (RWops, 8-bit surfaces and blits, BMP/PNG loading, timer) | `src/amiga/sdl/` |
| Screen: custom screen, `WritePixelArray` (RTG) or `WriteChunkyPixels` (AGA), palette with `LoadRGB32` | `src/amiga/PRender_amiga.cpp` |
| Keyboard and mouse (IDCMP), joystick (`lowlevel.library`), Xbox pads (`external/xbox360w/`) | `src/amiga/PInput_amiga.cpp` |
| Sound: mixer process, `ahi.device` 16-bit stereo, XM/MOD/S3M with ibxm | `src/amiga/PSound_amiga.cpp`, `external/ibxm/` |
| Main loop and frame timing (`timer.device` EClock) | `src/amiga/Piste_amiga.cpp` |

Changes to the game code:

- `.spr` sprite files are x86 structs (little endian, x86 alignment); they are now
  decoded field by field (`src/game/spriteclass.cpp`), which works on any CPU.
- 640x480 screen on the Amiga (`system.cpp`), data path `data/` (`main.cpp`),
  `PROGDIR:` as the base directory (`PUtils.cpp`).
- libnix's `scandir()` leaves `d_type` uninitialized: directories are checked
  with `stat()` (`PFile.cpp`).
- GCC turns `sin()`+`cos()` of one angle into a `cexp()` call that gives wrong
  results with this toolchain's libm, so those builtins are off (`Makefile.amiga`).

## Licences

Pekka Kana 2 (c) 2003 Janne Kivilahti, MIT licence: `licence.txt`.
ibxm (c) Martin Cameron, BSD licence: `external/ibxm/licence.txt`
(`licence-ibxm.txt` in the release archive).
xbox360w.h (c) Serkan, MIT licence: `external/xbox360w/licence.txt`
(`licence-xbox360w.txt` in the release archive).
The executable also contains libpng and zlib.
