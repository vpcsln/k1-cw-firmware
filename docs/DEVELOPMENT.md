# Development guide

## Build the firmware

You need Docker. The first build downloads the Arm compiler into an image, which takes a few minutes and about 4 GB.

```bash
./compile-firmware.sh CW
```

| File in `build/CW/` | Contents |
| :--- | :--- |
| `k1cw.bin` | The package to install: firmware, fonts and texts |
| `k1cw.image.bin` | Firmware only |
| `k1cw.assets.bin` | Fonts and texts only |

The script stops if a limit is exceeded or a protected file was changed.

If you already have `arm-none-eabi-gcc` 13.3, CMake and Ninja, `K1CW_NATIVE=1 ./compile-firmware.sh CW` builds without Docker. Releases are built with Docker.

| Resource | v1.1.0 | Limit |
| :--- | ---: | ---: |
| Firmware image | 106,060 B | 120,832 B |
| RAM (static, plus 1 KB reserved for the stack) | 14,456 B | 16,384 B |
| Fonts and texts | 9,592 B | 16,384 B |

## Run the tests

The logic and the screens also run on a PC. You need GCC and Make.

```bash
make -C tests test     # 22 test suites
make -C tests shots    # renders 37 screens to tests/screenshots
python3 tools/update_screenshots.py    # refreshes the images in docs/images
```

GitHub runs the tests and a full firmware build for every push to `main` and every pull request.

## Project layout

| Path | Contents | Origin |
| :--- | :--- | :--- |
| `App/main.c` | Main loop, key handling, transmit and practice sessions | K1-CW |
| `App/cw/` | RF control, keyer, decoder, sidetone, storage | K1-CW |
| `App/trainer/` | Trainer, QSO bot, courses and word tables | K1-CW, tables from Morserino-32 |
| `App/ui/` | Screens and menus | K1-CW; `multiboot.c`, `battery.c` and helpers from F4HWN |
| `App/usb/` | USB serial port, CAT, slot and backup commands | K1-CW and F4HWN |
| `App/driver/`, `App/helper/` | Hardware drivers, boot code, multiboot | F4HWN |
| `Core/` | Startup code and linker script | F4HWN |
| `Drivers/`, `Middlewares/` | Arm CMSIS, PY32 HAL, CherryUSB | Third party, via F4HWN |
| `cmake/`, `Dockerfile` | Build setup | F4HWN, adapted |
| `host/k1cw_tool.py` | Command-line tool | K1-CW |
| `tests/` | PC tests and screen renderer | K1-CW |
| `tools/` | Source checks, word table generator, screenshot converter | K1-CW |

**Protected files.** The boot, internal flash and multiboot files listed in `tools/protected.sha256` must stay identical to F4HWN. They make sure you can always get back to the main firmware. `tools/check-protected.sh` checks this in every build.

**Word tables.** `App/trainer/cw_corpora.c` and `.h` are generated. To rebuild them, pass a checkout of [Morserino-32](https://github.com/oe1wkl/Morserino-32):

```bash
python3 tools/gen_corpora.py ../Morserino-32
```

## Hardware notes

- **Receiver:** the BK4829 runs as a zero-IF USB receiver (`AF=5`) with its narrowest IF filter (`REG_43 = 0x0058`), AFC and noise gate off. Tuning within a band only rewrites `REG_38/39` and restarts the PLL through `REG_30`, so the audio isn't muted.
- **Receive DSP** (`cw_rx_dsp.c`): `TIM3` samples the audio on `PA4` at 8 kHz through `ADC1` and DMA. A bank of 13 Hann-windowed Goertzel filters around the pitch feeds the decoder and the tuning aid.
- **Sidetone** (`cw_audio.c`): `TIM6` drives `DAC1` on `PA4` at 24 kHz through DMA, with 5 ms raised-cosine edges. The backlight PWM (`TIM7`) also runs at 24 kHz, so it can't be heard.
- **Transmitter** (`cw_rf.c`): the carrier is keyed through the power setpoint in 16 raised-cosine steps of about 4 ms in total.
- **Paddle:** the 3.5 mm contacts are read through the microphone input level (`REG_64`), the side buttons and PTT directly. Each contact is debounced on its own: 3 ms to close, 4 ms to open.
- **Practice:** `CW_RF_LocalBegin` switches off PLL, VCO and power amplifier for the whole session.
- **Display:** while the keyer is active the screen isn't redrawn. Afterwards it is sent one line at a time, so keying never waits for it.

## Flash storage

Each firmware slot has its own 64 KiB settings bank. K1-CW uses these parts of it:

| Offset | Contents |
| :--- | :--- |
| `0x4000`, `0x5000` | Learning record: recognition times, review spacing, mix-ups, speed tests, scores of the other courses (since v1.1.0) |
| `0x6000`, `0x7000` | Learning options (since v1.1.0) |
| `0xB000`, `0xC000` | Settings, memories, snapshots, channels |
| `0xD000`, `0xE000` | Training progress |
| `0xF000` | Your own practice text |

Except for the text, everything is stored twice with a sequence number and a CRC-32. If one copy is damaged, for example because the power failed while saving, the other one is used.

> [!CAUTION]
> Never change the layout or the length of the settings (1340 bytes) and progress (400 bytes) records. Version 1.0.0 rejects a longer record and starts again at lesson 2. New data belongs in a record of its own.

## USB commands

| Command | Answer |
| :--- | :--- |
| `!INFO` | Version, slot, bank, callsign, frequency, speed |
| `!STATS` | Training totals |
| `!HIST` | Speed tests, oldest first |
| Kenwood CAT | See the [transceiver guide](TRANSCEIVER.md#computer-control) |

The binary commands for firmware slots (`0x0720`-`0x0728`), fonts and texts (`0x0750`-`0x0756`) and reading the flash (`0x0738`) follow the F4HWN protocol.

## Make a release

1. Set the version in `CMakePresets.json`, `CMakeLists.txt` and `App/version.c`, and describe the changes in `CHANGELOG.md`.
2. Merge to `main` and wait for the checks to pass.
3. Build from the clean, merged commit. The version screen shows the commit.
4. Name the package `k1cw.vX.Y.Z.bin`, so that UV Studio recognises the version, and add its SHA-256 checksum.
