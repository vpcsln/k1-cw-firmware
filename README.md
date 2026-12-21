# K1-CW

**CW transceiver and Morse trainer firmware for the Quansheng UV-K1.**

> [!IMPORTANT]
> **K1-CW is based on the [F4HWN firmware](https://github.com/armel/uv-k1-k5v3-firmware-custom)** by Armel (F4HWN), muzkr and contributors. The hardware drivers, boot code, multiboot system and build setup come from that project, which itself builds on the work of [Egzumer](https://github.com/egzumer/uv-k5-firmware-custom) and [DualTachyon](https://github.com/DualTachyon/uv-k5-firmware). K1-CW removes the voice modes and adds a CW transceiver and a Morse trainer. It is a separate project, not an official F4HWN edition.

| | | |
| :---: | :---: | :---: |
| ![Transceiver home screen](docs/images/cw_trx_home.png) | ![CW tuner](docs/images/cw_tuner_live.png) | ![Mode hub](docs/images/mode_hub.png) |
| Transceiver with decoder | CW tuner | Practice modes |
| ![Today session](docs/images/today_listening_check.png) | ![QSO bot](docs/images/qso_copy_check.png) | ![Progress chart](docs/images/stats_chart.png) |
| Listening check | QSO bot | Progress chart |

*Screens rendered by the firmware's own display code.*

## What it does

**Learn Morse code**
- **Today session:** about 8 minutes, started with one button. It reviews what is due, drills the characters you confuse, works on your lesson, then practises words and QSO phrases.
- **Five courses:** Morserino-32, LCWO, CW Academy, LICW, or your own character order.
- **QSO bot:** a simulated contact that hides its text and asks what name, place and report you heard.
- **Progress:** accuracy, pace and recognition time for each character and each session. Nothing is transmitted while you practise.

**Operate CW**
- **Receive:** live decoder, tuning aid with auto zero-beat, and a ±16 kHz band scan.
- **Send:** five keyer modes, clean sidetone, break-in, and eight message memories with your callsign filled in.
- **Any key:** 3.5 mm paddle, the side buttons as a paddle, or PTT as a straight key.
- **Computer:** Kenwood TS-480 CAT control over USB.

**Keep your normal firmware:** K1-CW installs into one of the four spare slots of the F4HWN multiboot system. You choose at power-on which firmware runs.

## Install

You need a UV-K1 that runs **F4HWN Fusion v7.0.0 or later**, a USB-C cable, and Chrome, Edge, Opera or Firefox 151+ on a computer.

1. Download `k1cw.v1.1.0.bin` from the [latest release](../../releases/latest).
2. Open [UV Studio](https://armel.github.io/uvstudio/), go to **Firmware Slots**, and connect the radio.
3. Load the file, choose an **empty slot**, name it `K1-CW`, and click **Write to slot**.
4. Switch the radio off, hold `MENU` while switching it on, pick the slot, and press `MENU` twice.

> [!WARNING]
> Use **Firmware Slots**, not *Flash Firmware*. Flash Firmware would replace your main firmware.

The **[installation guide](docs/INSTALL.md)** covers every step, including the calibration backup, updating without losing your progress, and going back.

## First practice

1. Press `MENU` → **Radio & Sys** → **My Callsign** and enter your call.
2. New to Morse? Press `F`, `1`, then `2` for the **Guided Course**. It checks your paddle and teaches the first characters.
3. After that, hold `MENU` on the home screen once a day for the **Today session**.

## Documentation

| Guide | What's in it |
| :--- | :--- |
| [Installation](docs/INSTALL.md) | Installing, updating, backing up, going back, troubleshooting |
| [Training](docs/TRAINING.md) | Today session, courses, how lessons are passed, QSO bot, all options |
| [Transceiver](docs/TRANSCEIVER.md) | Keys, tuning, keyer, memories, transmit limits, CAT |
| [Development](docs/DEVELOPMENT.md) | Building, tests, project layout, flash storage |
| [Changelog](CHANGELOG.md) | What changed in each version |

## Good to know

- Tested on one UV-K1. The UV-K5 V3 uses the same processor, but K1-CW has not been tested on it.
- Use it at your own risk, and back up your calibration data first.
- Transmitting needs an amateur radio licence. The built-in band limits are wider than some countries allow, so check your own band plan.

## Credits

- **[F4HWN firmware for the UV-K1 and UV-K5 V3](https://github.com/armel/uv-k1-k5v3-firmware-custom)** by Armel (F4HWN), muzkr and contributors: the original code this project is based on.
- **[Egzumer](https://github.com/egzumer/uv-k5-firmware-custom)**, **[DualTachyon](https://github.com/DualTachyon/uv-k5-firmware)**, OneOfEleven, fagci and others: the earlier UV-K5 firmware behind it.
- **[Morserino-32](https://github.com/oe1wkl/Morserino-32)** by Willi Kraml (OE1WKL): training concepts, and the source of the word, abbreviation and callsign prefix lists.
- **Alt2 v9.00** by Chireix: guided course and trainer design.
- [CherryUSB](https://github.com/cherry-embedded/CherryUSB), Arm CMSIS and [Marco Paland's printf](https://github.com/mpaland/printf).

See [NOTICE](NOTICE) for the full attribution from the F4HWN project.

## License

[Apache License 2.0](LICENSE), the same license as the F4HWN firmware. Some bundled parts have their own licenses:

| Part | License |
| :--- | :--- |
| `Middlewares/CherryUSB/` | Apache 2.0 |
| `App/external/printf/` | MIT |
| Word, abbreviation and prefix tables in `App/trainer/cw_corpora.c` | Taken from Morserino-32, which is GPL-3.0-or-later |
