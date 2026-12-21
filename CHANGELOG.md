# Changelog

## 1.1.0 (2026-12-21)

First packaged release.

### Training
- **Today session:** about 8 minutes, one button. Review, mix-ups, new characters, lesson, words and QSO phrases, and a one-minute speed test. It pauses when you stop answering.
- **Recognition time** is measured for every character. Slow, weak and often confused characters come up more often.
- **Listening checks** on keys `1`-`4`, so a sending slip isn't scored as a copying mistake.
- **Automatic pace:** the gaps between characters follow your results. Character speed doesn't change.
- **Progress chart** on the radio and over USB.
- **QSO bot:** hides the other station's text, asks for name, place and report, and follows your own speed.

### Changed scoring
- Text that was on the screen no longer counts as copied.
- Each course keeps its own score, so a pass in one course can't unlock a character in another.
- A lesson doesn't pass while one of its characters is below 75% of its recent tries.

### Transceiver
- New receive filter with tuning aid and auto zero-beat, and a decoder that stays quiet on static.
- CW tuner with a ±16 kHz band scan, finer tuning steps, RIT.
- Cleaner sidetone, and more reliable paddle handling.

### Fixed
- The QSO bot sent no name or place if you called CQ yourself.

### Tools
- `k1cw_tool.py` can back up, show and compare your settings and progress.

Settings and progress from version 1.0.0 are kept, and version 1.0.0 can still read them afterwards.

## 1.0.0

First version: CW transceiver, guided course, Koch and echo trainers, CW generator and QSO bot, based on the [F4HWN firmware](https://github.com/armel/uv-k1-k5v3-firmware-custom).
