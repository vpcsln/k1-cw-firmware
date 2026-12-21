# Installing K1-CW

K1-CW goes into one of the four spare firmware slots of the F4HWN multiboot system. Your main firmware stays where it is, and you choose at power-on which one runs.

- [Before you start](#before-you-start)
- [Install](#install)
- [Start K1-CW](#start-k1-cw)
- [First setup](#first-setup)
- [Update and keep your progress](#update-and-keep-your-progress)
- [Back up your progress](#back-up-your-progress)
- [Go back or remove K1-CW](#go-back-or-remove-k1-cw)
- [Troubleshooting](#troubleshooting)

## Before you start

You need:

- A Quansheng **UV-K1**. The UV-K5 V3 uses the same processor, but K1-CW has not been tested on it.
- **[F4HWN Fusion](https://github.com/armel/uv-k1-k5v3-firmware-custom/releases) v7.0.0 or later** as the main firmware. Older versions can't store the fonts and texts K1-CW needs. The F4HWN project explains [how to flash it](https://github.com/armel/uv-k1-k5v3-firmware-custom#flashing-the-firmware-with-uv-studio).
- A USB-C data cable.
- A desktop browser with Web Serial: Chrome, Edge, Brave, Opera, or Firefox 151+.
- A charged battery.

**Back up your calibration data first.** It is unique to your radio. With the radio switched on normally, open [Dump Calibration](https://armel.github.io/uvstudio/#dump-calib) in UV Studio and keep the file somewhere safe. K1-CW never writes to the calibration area, but you should have this backup before you change any firmware.

## Install

1. Download `k1cw.v1.1.0.bin` from the [latest release](../../../releases/latest).

   Optional: check the download against `SHA256SUMS.txt` from the same page.

   ```bash
   sha256sum -c SHA256SUMS.txt
   ```

2. Switch the radio on **normally**, not in flash mode, and connect it over USB. Your main firmware should be running.
3. Open [UV Studio](https://armel.github.io/uvstudio/) and select **Firmware Slots**.
4. Click **Refresh slots** and choose your radio's serial port. The table shows what each slot holds.
5. Under **Firmware file (.bin)**, load `k1cw.v1.1.0.bin`.
6. Choose an **empty** target slot and enter `K1-CW` as the display name.
7. Click **Write to slot** and wait for "written and verified".

> [!WARNING]
> Use **Firmware Slots**, not *Flash Firmware*. Flash Firmware replaces your main firmware, and K1-CW is not meant to run there: it would share the settings area with your main firmware.

> [!NOTE]
> Each slot has its own settings area, and K1-CW stores its settings and your progress there. If another firmware used that slot before, its saved channels for that slot can be overwritten. An empty slot avoids this.

## Start K1-CW

1. Switch the radio off.
2. Hold `MENU` and switch it on. Release `MENU` when the screen says "Release keys".
3. Choose the K1-CW slot with `UP` / `DOWN`, press `MENU`, then press `MENU` again to confirm.
4. Wait until the radio restarts. **Don't switch it off while it copies the firmware.**

The radio keeps starting K1-CW until you pick another slot the same way.

## First setup

1. **Callsign:** `MENU` → **Radio & Sys** → **My Callsign**. `UP` / `DOWN` change the letter, `*` moves right, `F` moves left, `MENU` saves.
2. **Key:** the 3.5 mm jack and the side buttons both work as a paddle by default. Change this under **Keyer & Audio** → **Key Input**. PTT always works as a straight key.
3. **Check the paddle:** press `F`, `1`, then `9`. If dits and dahs are swapped, press `MENU`.
4. **Practise:** press `F`, `1`, then `2` for the Guided Course, or hold `MENU` on the home screen for the Today session.

The [training guide](TRAINING.md) and the [transceiver guide](TRANSCEIVER.md) explain the rest.

## Update and keep your progress

Your settings and progress are stored apart from the firmware, so replacing the firmware in the **same slot** keeps them.

1. Recommended: [back up your progress](#back-up-your-progress).
2. Start a **different** slot, for example your main firmware. A running slot can't be replaced.
3. Install the new file into the **same slot** as before. You don't need to erase the slot first.
4. Start K1-CW again.

> [!CAUTION]
> Don't click **Reset config** for the K1-CW slot in UV Studio. It erases your settings and all training progress.

Versions 1.0.0 and 1.1.0 can read each other's settings and progress, so you can also go back. Version 1.0.0 ignores what 1.1.0 adds, such as recognition times and the chart.

## Back up your progress

On Linux, the included tool saves everything K1-CW has stored. It needs only Python 3, and K1-CW v1.1.0 or later has to be **running** on the radio.

```bash
git clone https://github.com/vpcsln/k1-cw-firmware.git
cd k1-cw-firmware
python3 host/k1cw_tool.py backup              # saves to ~/k1cw-backups
python3 host/k1cw_tool.py show FILE           # shows what a backup contains
python3 host/k1cw_tool.py compare OLD NEW     # checks that nothing was lost
```

The tool only saves backups. It can't write one back to the radio.

## Go back or remove K1-CW

- **Use your main firmware:** switch off, hold `MENU` while switching on, choose **M** (Main), and press `MENU` twice.
- **Remove K1-CW:** start another firmware, then click **Erase FW** for the slot in UV Studio. Your progress stays until you also click **Reset config**.

## Troubleshooting

| Problem | What to do |
| :--- | :--- |
| UV Studio says the firmware is too old to install in a slot | Update your main firmware to F4HWN Fusion v7.0.0 or later. |
| UV Studio gets no answer | Switch the radio on normally, not in flash mode. Try another cable: many USB-C cables only charge. Close other programs that use the port. |
| "Slot is running" | Start another slot first, then write again. |
| Text is missing or unreadable after installing | The fonts were not written. Start another slot and install the file again. |
| The selector doesn't appear | Hold `MENU` before switching on, and keep holding it until the selector shows. |
| The paddle does nothing | Set **Keyer & Audio** → **Key Input** to `BOTH` or `3.5MM`, then test it with the paddle check (`F`, `1`, `9`). |
| Linux: "permission denied" on the serial port | Add yourself to the group that owns the port (`dialout` or `uucp`), then log in again. |

If something else goes wrong, please [open an issue](../../../issues) with your K1-CW version (**Radio & Sys** → **About K1-CW**) and what you did.
