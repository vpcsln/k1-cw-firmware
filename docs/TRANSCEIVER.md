# Transceiver guide

![Home screen](images/cw_trx_home.png)

> [!WARNING]
> You need an amateur radio licence to transmit. By default K1-CW transmits only in 28-29.7, 50-54, 70-70.5, 144-148, 222-225 and 420-450 MHz. These limits are wider than some countries allow: in most of Europe, for example, 2 m ends at 146 MHz. Check your own band plan. Setting **TX Band** to `ALL` removes the limits.

## Keys on the home screen

| Key | Action |
| :--- | :--- |
| `UP` / `DOWN` | Tune. Hold to go faster |
| `0`-`9` | Enter a frequency. `MENU` applies it, `EXIT` clears it |
| `*` | Decoder sensitivity. Hold for auto zero-beat |
| `MENU` | Main menu. Hold to start the [Today session](TRAINING.md#today-session) |
| `EXIT` | Clear the decoded text |
| Paddle or PTT | Transmit |

| Press `F`, then | Action |
| :--- | :--- |
| `1` | Mode hub: all practice modes |
| `2` | Message memories: `1`-`8` or `MENU` sends, `*` edits |
| `3` | Channels: `MENU` tunes, `*` stores the current frequency |
| `4` | Practice mode: the key only makes a sidetone, nothing is transmitted |
| `5` | Transmit power |
| `6` | RIT on or off |
| `7` | Tuning step |
| `8` | Keyer mode |
| `9` | Squelch |
| `0` | Auto zero-beat, or a spot tone if there is no signal |
| `*` | Flashlight |
| `UP` / `DOWN` | Keyer speed |
| `MENU` | CW tuner |
| `EXIT` | Spot tone |

## Receiving

- Direct-conversion CW reception with a narrow filter of about 1.7 kHz, pitch from 350 to 1000 Hz, RIT up to ±2 kHz and selectable AGC.
- The bar on the home screen shows where the signal sits relative to your pitch.
- The decoder filters the audio around your pitch, so static alone shouldn't print characters. `*` changes how strong a signal must be, from +4 to +12 dB.
- Tuning steps from 10 Hz to 12.5 kHz.

**CW tuner** (`F`, `MENU`): a larger tuning display. `1`/`3` tune by 10 Hz, `4`/`6` by 100 Hz, `7`/`9` by 1 kHz, `5` centres the signal, and `F` scans ±16 kHz around your frequency.

![CW tuner](images/cw_tuner_live.png) ![Band scan](images/cw_tuner_bandscan.png)

## Sending

- **Inputs:** 3.5 mm paddle, side buttons as a paddle, PTT as a straight key. Choose under **Keyer & Audio** → **Key Input**.
- **Modes:** straight key, Iambic A, Iambic B, Ultimatic, and non-squeeze.
- **Iambic B** has two presets: the standard one forgives a squeeze that you release a little early, and the classic one behaves like the original Curtis 8044B.
- **Adjustable:** 5-60 WPM, weight, automatic character spacing, paddle swap, sidetone volume and pitch.
- **Break-in:** the radio returns to receive 200 ms to 2 s after your last element, 500 ms by default.
- **Clean keying:** both the transmitted signal and the sidetone rise and fall smoothly, without clicks.
- **Safety:** a transmit timeout (**TX Timeout**), and a stuck straight key is cut off after 10 seconds.
- Seven to nine dits in a row delete the last decoded word, ten or more clear the text.

**Memories:** eight messages. `{CALL}` is replaced by your callsign. Messages 1 and 2 can repeat automatically (**Mem Repeat**).

**Channels:** 32, filled with common VHF/UHF CW frequencies.

## Computer control

K1-CW speaks Kenwood TS-480 CAT over its USB serial port: `FA`, `FB`, `IF`, `ID`, `MD`, `KS`, `KY`, `SM`, `AI`, `PS`, `RX`. `KY` sends text as CW, and **it transmits**.

`host/k1cw_tool.py` is a small command-line tool for Linux. It needs only Python 3.

```bash
python3 host/k1cw_tool.py info                    # version, slot, callsign, frequency
python3 host/k1cw_tool.py set-call DL1CW
python3 host/k1cw_tool.py set-mem 1 "CQ CQ DE {CALL} {CALL} K"
python3 host/k1cw_tool.py cat FA                  # any CAT command
python3 host/k1cw_tool.py monitor                 # decoded CW, live
python3 host/k1cw_tool.py stats                   # training totals
python3 host/k1cw_tool.py history                 # speed tests
python3 host/k1cw_tool.py backup                  # see the installation guide
```
