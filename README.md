# K1-CW — Dedicated CW Transceiver & Morse Training Firmware for Quansheng UV-K1

**K1-CW** is a purpose-built, CW-only firmware for the Quansheng UV-K1 (PY32F071xB + BK4829). All FM, AM, SSB, DTMF, DCS, VOX, FM-radio, scanner, spectrum, and overlay features have been removed to focus exclusively on:

1. **Pure A1A CW Transceiver** — clean zero-IF USB CW receive with real-time RSSI envelope decoder, raised-cosine APC-shaped CW transmit, 5-mode precision keyer, 8 `{CALL}`-macro CW memories, 32 CW channels, RIT, and Kenwood TS-480 CW CAT over USB-CDC.
2. **Extensive Morse Training Suite** — combining the best features of **Morserino-32** (by OE1WKL) and **Alt2 v9.00** (by Chireix) with a clean 2-level hierarchical menu, zero-RF hardware isolation during training, dual-copy CRC32 flash persistence, and adaptive progression tracking.
3. **Full Multiboot Compatibility** — installs cleanly into any user multiboot slot (Slots 1–4) without touching Main (Slot 0) or factory calibration (`0x010000`). Hold `MENU` at power-on to switch back to your main firmware at any time.

---

## Verified Hardware Footprint (`CW` Preset)

| Resource | Used | Limit | Usage | Free |
| :--- | ---: | ---: | ---: | ---: |
| **Internal Flash** (`k1cw.image.bin`) | 93,948 B | 120,832 B (118 KiB) | 77.8% | 26,884 B |
| **SRAM** (`.data` + `.noncacheable` + `.mb_workspace` + `.bss`) | 14,816 B | 16,384 B (16 KiB) | 90.4% | 1,568 B |
| **Pre-overlay RAM** (`.data` + `.noncacheable`) | 404 B | 640 B (`0x280`) | 63.1% | 236 B |
| **External `FW_ASSETS`** (`k1cw.assets.bin`) | 9,592 B | 16,384 B (16 KiB) | 58.5% | 6,792 B |
| **Multiboot RAM stub** (`check_mb_ramfunc`) | 888 B | Isolated | OK (83 branches checked) | — |

---

## Pure CW Transceiver Features

- **Pure CW RX & Zero-Mute Smooth VFO (`App/cw/cw_rf.c`, `App/cw/cw_rx_dsp.c`)**: Zero-IF USB (`AF=5`), narrowest ~1.7 kHz IF filter (`REG_43 = 0x0058`), AFC & RX AF noise gate disabled, pitch offset (350–1000 Hz), RIT (`±2.00 kHz`), selectable AGC (Auto/Fast/Slow/Manual), pure RSSI squelch, non-blocking speaker fade-in, **zero-mute fast VFO retuning** (`REG_38/39` + `REG_30 = 0x0200 -> 50 µs -> 0xBFF1`, keeping `AF_DAC` live for ~1.2 ms VCO/PLL lock across any same-band jump), **10 CW tuning steps** (`10 Hz..12.5 kHz`, default `50 Hz`) with immediate-on-press velocity-ramping Virtual VFO flywheel, live **13-bin CWT zero-beat audio spectrum bar**, **one-touch Auto-Zero-Beat** (±5 Hz parabolic peak lock), and a dedicated **CW Pan-Tuner & ±16 kHz Band-Scan** screen (`F + MENU`).
- **Studio-Grade 24 kHz DAC1 Sidetone & Non-Blocking A1A CW TX (`App/cw/cw_audio.c`, `App/cw/cw_rf.c`, `App/driver/backlight.c`)**: Dedicated 24 kHz 12-bit hardware DAC1 (`PA4`) + `TIM6` + `DMA1_CH3` circular double-buffer sine synthesizer with exact **5.0 ms raised-cosine attack/release**, zero-crossing start, continuous phase, silent idle `TIM6`/DMA parking at static `2048` DC, ultrasonic **24 kHz LCD backlight PWM** (`TIM7`, zero audible whine), and complete immunity to LCD SPI blits (zero entry, first-key, or trailing pops/clicks!). Non-blocking 16-step raised-cosine APC RF keying (`~4.2 ms` edges), fast break-in TX entry with 1 kHz RX paddle polling, VHF VR floor guard (`>= 20`), band-aware PA gate settling (25 ms VHF / 80 ms UHF), and Practice mode (`break_in = 0`, hard zero RF).
- **Pro 5-Mode Keyer & Crisp Debouncer (`App/cw/cw_keyer.c`)**:
  - Per-contact asymmetric Kenneth Kuhn integrator debouncer (2 ms press qualification, 3 ms release hysteresis, latched rising-edge capture rejecting 1 ms EMI/`REG_64` spikes without sticky release drag).
  - Phase-locked intra-character clock (drift-free across 1.4 ms single-line TX LCD blits).
  - `Straight` (with 10 s stuck-key cutoff)
  - `Curtis A` (Iambic A with single-tap memory and clean squeeze stop)
  - `Pro Enhanced Curtis B` (default `40%/40%`, latency `2/8` — fresh opposite & same-paddle taps always latch while preventing accidental Mode B bite on early squeeze release; **Classic 8044B** `0%/0%` preset also included)
  - `Ultimatic` (last-closed priority with 5 ms opening chatter guard)
  - `Non-Squeeze` (single-lever)
  - Weight (35–65%), Auto Character Space (0/2/3/4 dits), Paddle Latency (0–8/8 dit), and Paddle Swap.
- **Unmodified Hardware Inputs**: 3.5 mm TRS paddle (via `BK4819 REG_64` 4-state sensing), `SIDE1`/`SIDE2` squeeze paddles, and `PTT` straight key (configurable `PTT`, `3.5MM`, `SIDE`, or `BOTH`).
- **Noise-Immune Goertzel Audio & RSSI RX/TX Decoder (`App/cw/cw_rx_dsp.c`, `App/cw/cw_decoder.c`)**: Continuous 8 kHz `TIM3`→`ADC1` (`PA4` + Battery)→`DMA1_CH1` 13-bin Hann-windowed Goertzel passband filter (±75 Hz narrowband CW selectivity with trimmed out-of-band noise floor & QRM skirt rejection), variance-adaptive RSSI fallback, 5 SNR margin presets (`+4/+5/+6/+8/+12 dB`, default `+6 dB`), cold-acquisition confidence gate, 51-symbol ITU + prosign table (`<AS> <KA> <KN> <SK> <VE> <BK> <AR> <BT>`), and `>= 7 dits` (`<ERR>`) word erase.
- **8 CW Memories, 32 CW Channels & Flashlight**: Ready-to-use ham CW macros with `{CALL}` expansion (plus M1/M2 beacon repeat timer), pre-populated VHF/UHF CW calling/QRP/beacon frequencies, and built-in LED flashlight (`F + *` or Menu).

---

## Morse Training Suite (Morserino-32 + Alt2 v9.00)

All training modes run inside a **hard zero-RF local audio session** (`CW_RF_LocalBegin`: PLL/VCO/PA off, speaker sidetone only).

### Training Modes
0. **Today Session (about 8 minutes, hold `MENU` on the home screen or `F + 1`, `1`)**:
   - Runs without choices: `Review (characters that are due) -> the pair you confuse most, side by side -> new characters -> current lesson -> words & QSO phrases -> one-minute speed test`. Prompts are sound only.
   - **Review spacing** counts finished sessions, because the radio has no clock: a character that is copied right comes back after 1, 2, 4, 8, 16, then 32 sessions; a mistake brings it back to every session.
   - **Recognition time**: from the end of the sound to the first paddle touch. Slow characters (over 0.6 s) and weak ones are drawn more often.
   - **Listening checks**: some prompts are answered on keys `1-4`, so a sending slip isn't scored as a copying mistake (`Trainer Options > Listen Check`).
   - **Auto pace**: gaps between characters shrink by 1 WPM when at least 11 of 12 longer prompts are right and grow when fewer than 60% are (`Trainer Options > Auto Pace`). Character speed is never changed.
   - Pauses by itself when nobody answers; touch the paddle to go on.
1. **Guided Course (Alt2 14-Step Coach VM + Full Resume Persistence)**:
   - Automatic progression from scratch: `Paddle Check -> Explore Keying (3-pill DIT/DAH/MIX checklist + scrolling decode + *:SKIP) -> Per-Lesson Loop (Intro 3x -> Listen 4x3 -> Sight Drill 3x4 -> Echo Warmup 8 -> Words/Abbrevs Warmup 5 -> Master Char >=90% over 50 chars + >=80% newest with anti-boredom 1-char/2-char/word interleaving) -> Smart Coach Milestone Summary -> Post-Course Stages (Groups of 3 -> Words -> Abbreviations -> Callsigns -> Speed +1 WPM) -> Mixed Mastery / QSO Bot`.
   - Exact mid-session step, trial, and adaptive weakness weights persist to A/B CRC32 flash (both every 10 prompts and on exit) so quitting or powering off mid-lesson resumes seamlessly where you left off.
2. **Smart Coach Session Summary (`MT_ST_SUMMARY`)**:
   - Analyzes session accuracy, 50-char rolling window, newest-char mastery, weakest symbols, and Farnsworth speed gap to recommend and launch the exact best next action in one `MENU` press: **Unlock & Learn Next Char**, **Drill Weakest Chars** (auto-populates Practice Set), **Continue Guided Step**, **Try Real Words**, **Pace Up +1 WPM**, or **Launch QSO Bot**.
   - **What passes a lesson**: 90% of the last 50 characters, 80% of the newest one, and no single character under 75% of its recent tries. Each course keeps its own score, and text that was on the screen never counts as copied.
3. **Koch Trainer (5 Curricula)**:
   - **Morserino-32** (51 symbols), **LCWO** (40), **CW Academy** (40, with official session stops), **LICW** (40, with Carousel 0–13 rotation), and **Custom Course**.
   - **Learn New Character** (2× large character, graphical dot-dash blocks, 3-in-a-row streak pips), **Preview / Hear Chars**, **Koch CW Generator**, and **Koch Echo Trainer**.
4. **Echo Trainer (Standalone & Koch)**:
   - 8 prompt sources: Random (Letters / Numbers / Punctuation / Prosigns / All), **242 Morserino-32 CW Abbreviations**, **451 English Words**, **180 Continent-Weighted Callsign Prefixes**, Mixed, Custom **4 KiB File Player**, and user **Practice Set**.
   - Exact **Levenshtein DP grading** showing `EXP:R .-. GOT:K -.-` on errors.
   - **Alt2 Split-Letter Join Recovery** & session-adaptive inter-element spacing (prevents false errors from slightly hesitant keying while coaching tighter spacing).
   - **Alt2 `<ERR>` / `<HH>` Morse Erase Command**: Hold `>= 7` consecutive dits (`<ERR>` shown live) in Echo/Guided/Learn to instantly delete all keyed characters and reset the answer (`ERASED! TRY AGAIN`); in Free Keying, QSO Bot, and CW TRX, `7–9` dits erases the last word and `>= 10` dits (`<CLR>`) wipes the full buffer.
   - **Adaptive Weakness Weighting** (`+4` missed, `+2` neighbors, `-1` right, persisted across sessions) + **Adaptive Speed** (`±1 WPM`) + **Echo Max Key WPM** cap + `EEEE` answer reset + **Tone Shift** (`±1/2 semitone`).
5. **CW Generator (Head-Copy & Paper-Copy)**:
   - ARRL Farnsworth (Listen WPM + Pace WPM) or Manual Inter-Char / Inter-Word spacing (`ICS` 3–45 dits, `IWS` 7–105 dits).
   - Display modes (`OFF`, `CHAR`, `WORD`), **Each Word 2x** (`OFF`, `2x`, `2x Less-ICS`, `2x True-WPM`), **Auto-Stop** (`DIT=Repeat`, `DAH=Next`), Max Words limit, and **Weak-Char Boost** (`3x Mod`, `8x Strong`).
6. **QSO Bot (`App/trainer/qso_bot.c`)**:
   - The other station's text stays hidden (`0` shows it, `Trainer Options > QSO Text` makes that permanent). After its first over you key the **name, place and report** you heard; `?` repeats just that detail.
   - Follows your own trainer speed: **Easy** = the same, **Normal** = pace +2 WPM, **Fast** = +3 WPM characters and +5 WPM pace.
   - Interactive simulated CW QSOs in **Standard**, **SOTA/POTA**, and **Contest** styles with continent-matched DX callsigns, names, QTHs, rigs, antennas, weather, and SOTA/POTA refs.
   - Recognizes cut numbers (`5NN`) and live operator commands (`AGN`, `RPT`, `?`, `QRS`, `QRQ`).
7. **Free Keying Practice** (scrolling 3-line decode + live DIT/DAH/PTT indicators + memory triggers + 7-dit word erase / 10-dit clear) and **Hardware Paddle Check** (live DIT/DAH/PTT boxes + `REG_64` diagnostic readout).
8. **3-Page Progress Dashboard**:
   - **Page 1**: Course lesson progress bar, 50-char rolling window, newest-char mastery, total prompts/accuracy/streak/minutes/QSOs, weakest character, and one-press `Add Next Char`.
   - **Page 2**: Per-character mastery bars (`%`, `NEW`, `LOCK`), recognition time in seconds, and one-press **Practice Set (`P`)** toggling.
   - **Page 3**: Chart of the last 32 speed tests (accuracy, pace, recognition time) and your most frequent mix-ups.
9. **4 Named Snapshots** & **Guest Mode**:
   - Save/recall 4 full trainer + keyer presets; toggle `Save Progress = OFF` for Guest mode.

---

## Persistent Storage (Dual-Copy A/B Atomic CRC32)

All data is stored in the per-bank external PY25Q16 flash tail (`0x004000–0x00FFFF`, automatically bank-shifted per multiboot slot):

- `0x004000 / 0x005000`: Learning record since v1.1.0 (recognition times, review spacing, mix-ups, speed tests, scores of the other courses).
- `0x006000 / 0x007000`: Learning options since v1.1.0 (Listen Check, Auto Pace, QSO Text).
- `0x00B000 / 0x00C000`: Settings, 8 CW Memories, 4 Snapshots, 32 CW Channels (A/B alternating with sequence number + CRC32).
- `0x00D000 / 0x00E000`: Trainer Progress across all 5 courses, per-symbol tries/right/heard counters, 50-char & 20-char rolling windows, Practice Set, Custom Course, and File Player bookmark (A/B atomic CRC32).
- `0x00F000`: 4 KiB Custom File Player text buffer (uploadable over USB via `host/k1cw_tool.py`).

The settings and progress records keep their exact v1.0.0 layout, so you can go back to v1.0.0 without losing progress. Never append fields to them: v1.0.0 rejects a longer record and starts again at lesson 2.

---

## Keymap Quick Reference

### CW Transceiver Home
| Key | Action |
| :--- | :--- |
| `UP` / `DOWN` | Zero-mute **Virtual VFO flywheel** (tap = 1 step immediately, hold = smooth accelerating glide) |
| `0–9` | Direct frequency entry (`EXIT` = clear, `MENU` = apply) |
| `*` (short / long) | Short: Cycle RX decoder SNR margin (`+4..+12 dB`) · Long: **Auto-Zero-Beat** onto CW carrier |
| `MENU` (short / long) | Short: Open 2-level Hierarchical Main Menu · Long: start the **Today session** |
| `EXIT` | Clear RX/TX decoded text panes |
| `F + MENU` | Open **CW Pan-Tuner & ±16 kHz Band-Scan** (`1/3`: ±10 Hz, `4/6`: ±100 Hz, `7/9`: ±1 kHz, `5`: Auto-ZB, `F`: Scan) |
| `F + 1` | Open **Quick Mode Hub** (9 entries, `1` = Today) |
| `F + 2` | Open **CW Memories** popup (`1–8`/`MENU` send, `*` edit) |
| `F + 3` | Open **CW Channels** picker (`MENU` = tune, `*` = save current freq) |
| `F + 4` | Toggle **Practice Mode** (Zero RF vs Break-In TX) |
| `F + 5` | Cycle TX power (`LOW1..HIGH`) |
| `F + 6` | Toggle RIT on/off (zero-mute) |
| `F + 7` | Cycle tuning step (`10 Hz..12.5 kHz`, 10 CW steps) |
| `F + 8` | Cycle Keyer Mode |
| `F + 9` | Cycle Squelch (`0..9`) |
| `F + 0` | Smart **Auto-Zero-Beat** (or Spot tone if no carrier) |
| `F + *` | Toggle built-in LED **Flashlight** |
| `F + EXIT` | Play reference **Spot** tone (always) |
| `F + UP/DN` | Adjust Keyer WPM (`5..60`) |

### Hierarchical Menu & Training Screens
- **Main Menu**: `1–6` jumps straight to any category (`Transceiver`, `Guided Course`, `Morse Trainer`, `Progress/Stat`, `Keyer & Audio`, `Radio & Sys`); `MENU` opens an inline value slider (`UP/DOWN` adjust, `MENU` save, `EXIT` cancel).
- **Inside Trainer**: `UP/DOWN` adjust WPM (or browse chars in Preview), `*` Repeat / Pause, `MENU` opens the Context Action Panel (`Resume`, `Repeat`, `Skip`, `Submit`, `Prompt Display`, `Add Next Char`, `Swap Paddles`, `End Session`), `EXIT` saves progress and exits cleanly.
- **QSO Bot**: `*` repeat DX over, `F` next DX station, `0` show/hide the text, `EXIT` end session.
- **Listening check**: `1–4` pick the character you heard; keying it works too.

---

## Building, Testing & Installing

### 1. Cross-Compile Firmware (Docker `uvk1-uvk5v3`)
```bash
./compile-firmware.sh CW
```
Outputs `build/CW/k1cw.bin` (packaged firmware + assets), `build/CW/k1cw.image.bin`, and `build/CW/k1cw.assets.bin`. Runs `./tools/check-protected.sh`, minimal `printf` validation, and `check_mb_ramfunc` automatically.

### 2. Run Host Unit Tests & Render 128×64 UI Screenshots
```bash
make -C tests all
```
Runs all 22 host test suites (Morse tables, 5-mode keyer, RX/TX decoder, corpora, A/B CRC32 storage & failover, Echo/join/progression, QSO Bot, hierarchical menu, crisp 2 ms/3 ms debouncer & latched closures, `<ERR>` 7-dit/10-dit erase commands, Guided Explore Keying & mid-session persistence, Smart Coach recommendations, 24 kHz DAC1 raised-cosine sidetone synth, Pro Iambic B + phase-locked clock, 13-bin Goertzel RX DSP + Auto-Zero-Beat accuracy, and 30 s static/QRN noise-proof RX decoder, v1.0.0 record compatibility, lesson scoring rules, simulated Today sessions, review spacing, QSO copy check) with `-Wall -Wextra -Werror` and renders all 37 LCD screens into `tests/screenshots/`.

### 3. Multiboot Slot Installation (Safe — Never Overwrites Main)
Install `build/CW/k1cw.bin` into a user multiboot slot (e.g. Slot 1) using `k1ctl` or UV Studio:
```bash
k1ctl slot-install --slot 1 build/CW/k1cw.bin
```
Hold `MENU` while powering on the radio to open the multiboot switcher and select Slot 0 (Main) or Slot 1 (K1-CW) at any time.

### 4. Host Utility & USB CAT (`host/k1cw_tool.py`)
```bash
./host/k1cw_tool.py info
./host/k1cw_tool.py stats
./host/k1cw_tool.py set-call DL1CW
./host/k1cw_tool.py set-mem 1 "CQ CQ DE {CALL} {CALL} K"
./host/k1cw_tool.py upload-text article.txt
./host/k1cw_tool.py cat FA
./host/k1cw_tool.py monitor
./host/k1cw_tool.py history                # speed tests of your Today sessions
./host/k1cw_tool.py backup                 # save all settings & progress to ~/k1cw-backups
./host/k1cw_tool.py show FILE              # read a backup
./host/k1cw_tool.py compare OLD NEW        # are settings & progress the same?
```

---

## Acknowledgements & License

- Built on the Quansheng UV-K1 / F4HWN multiboot platform (`Core/`, `Drivers/`, `Middlewares/`, multiboot flash/overlay infrastructure).
- Morse training concepts, curricula, and corpora adapted from [Morserino-32](https://github.com/oe1wkl/Morserino-32) (Willi Kraml, OE1WKL) and the Alt2 v9.00 trainer architecture.
- Licensed under the Apache License 2.0 (see [LICENSE](LICENSE) and [NOTICE](NOTICE)).
