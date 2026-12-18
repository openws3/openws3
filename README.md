# Inertia FPV WhoopStor V3

Custom firmware for the VIFLY WhoopStor V3, developed by **Inertia FPV** and based on [OpenWS3](https://github.com/openws3/openws3).

The firmware retains the original charging, monitoring and protection features, with a redesigned Inertia FPV interface.

## Download

**[Download the latest release](https://github.com/InertiaFPV/InertiaFPV-WhoopStor3/releases/latest)**

Each release includes:

- `openws3.html` — browser-based flashing tool with the firmware included.
- `fw.bin` — firmware binary.

## What's different?

### Screen 1 — Charging settings
- Dedicated Current and Voltage panels.
- Four selectable charging-current presets.
- Current adjustable from 0.3 A to 1.3 A in 0.1 A steps.
- Visual feedback when settings change.

### Screen 2 — Six-port dashboard
- 3 × 2 layout showing all six charging ports.
- Live voltage readings for connected batteries.
- Green indicators for fully charged ports.
- Dark cells when no battery is detected.

### Controls

| Action | Function |
| --- | --- |
| Left button — tap | Increase charging current |
| Right button — tap | Cycle voltage setting |
| Right button — hold | Switch between screens |
| Left button — hold | Start or stop charging |
| Both buttons — tap | Original menu |
| Both buttons — hold | Original per-port settings |

## Installing the firmware

1. Download `openws3.html` from the [latest release](https://github.com/InertiaFPV/InertiaFPV-WhoopStor3/releases/latest).
2. Open it in Chrome or Microsoft Edge.
3. Connect the WhoopStor V3 to your computer using USB-C.
4. Follow the on-screen connection and installation instructions.

The browser tool uses WebHID and does not require a separate server or driver.

## Building from source

The project can be built on Windows 11 using MSYS2 UCRT64 and SDCC 4.x.

From the project directory, run:

```sh
./build_windows.sh
```

The build generates `build/fw.bin` and `build/openws3.html`.

See [INERTIA_README.md](INERTIA_README.md) for details about the Inertia customisations and [README_UPSTREAM.md](README_UPSTREAM.md) for the original OpenWS3 technical documentation.

## Safety

This firmware controls a battery charger. Always supervise charging, use suitable batteries and charging settings, and follow the battery and charger manufacturers' safety guidance.

## Credits

Based on [OpenWS3](https://github.com/openws3/openws3). Original project authors retain credit for their work. Inertia FPV customisations are maintained in this repository.
