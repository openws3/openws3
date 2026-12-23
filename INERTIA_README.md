# Inertia WhoopStor — OpenWS3 source build

This is a source build of OpenWS3 for the ViFly WhoopStor V3 with the agreed Inertia two-screen interface.

## Display

**Screen 1 — settings**
- Left: charge current, with `Current` underneath.
- Right: target voltage, with `Voltage` underneath.
- The four original voltage presets are retained: 4.20 V, 4.35 V, 3.80 V and 3.85 V.
- Current remains in the original 0.1 A steps, from 0.3 A to 1.3 A.

**Screen 2 — six-port dashboard**
- Six cells in a 3 × 2 grid.
- Red with measured voltage while a cell is present and not full.
- Green with a white tick when the charge controller reports `PS_FULL`.
- Dark grey when the port voltage is below the firmware's 1.00 V cell-detection threshold.

## Controls

- Tap **left**: increase current by 0.1 A (when not running).
- Tap **right**: cycle the four target-voltage presets (when not running).
- Hold **right**: switch between Screen 1 and Screen 2.
- Hold **left**: start or stop charging, using the original firmware start/stop checks.
- Tap **both**: open the original menu.
- Hold **both**: open the original per-port settings.
- The original USB commands, diagnostics, charge controller, input supervision, limits, fault handling and protection logic are retained.

## Build on Windows 11

The firmware is built with SDCC for the 8051 target. This package contains source code, not a prebuilt firmware image.

1. Install [MSYS2](https://www.msys2.org/).
2. Open the **MSYS2 UCRT64** terminal and install the build tools:
   ```sh
   pacman -S --needed make gcc python git awk diffutils
   ```
3. Install SDCC 4.x for Windows. Add the folder containing `sdcc.exe` and `makebin.exe` to your PATH. Check both commands work in the MSYS2 terminal:
   ```sh
   sdcc --version
   makebin
   ```
4. Open the project folder in the MSYS2 UCRT64 terminal and run:
   ```sh
   ./build_windows.sh
   ```
5. A successful target build creates:
   - `build/fw.bin` — firmware image
   - `build/openws3.html` — OpenWS3 browser flashing tool with the firmware bundled inside

Do not flash the unit until the target build completes successfully and the firmware has been checked on the actual WhoopStor V3 hardware.

## Checks already run on the modified source

- `make test`: all five existing host test suites passed (36,806 checks, zero failures).
- `make screens`: the original UI renderer compiled successfully.
- `src/app.c`: GCC host syntax check passed.

The 8051 firmware image has **not** been compiled in this environment because SDCC/makebin are not installed here. Run the Windows build above to produce the actual target image.
