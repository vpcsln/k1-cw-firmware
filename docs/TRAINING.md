# Training guide

Nothing is transmitted in any practice mode: the transmitter stays off and you only hear the sidetone.

- [Today session](#today-session)
- [How a lesson is passed](#how-a-lesson-is-passed)
- [All practice modes](#all-practice-modes)
- [QSO bot](#qso-bot)
- [Progress screens](#progress-screens)
- [Options](#options)
- [Where the method comes from](#where-the-method-comes-from)

## Today session

![Today session](images/today_lesson.png)

The daily routine, about 8 minutes. Hold `MENU` on the home screen, or press `F`, `1`, `1`.

| Block | What happens |
| :--- | :--- |
| Review | Characters that are due again, up to 12 |
| Mix-ups | The two characters you confuse most, side by side |
| New characters | Only if your lesson has some you haven't practised yet |
| Lesson | Your current lesson, for about 3½ minutes |
| Words and QSO | Words, abbreviations and QSO phrases made of characters you know, for 2 minutes |
| Speed test | One minute, one try for each prompt. The result goes into your chart |

Listen, then key what you heard. If you stop answering, the session pauses. Touch the paddle to go on.

**What decides which characters you get**
- **Recognition time:** the time from the end of the sound to your first paddle touch. The goal is under 0.6 seconds. Slower characters come up more often.
- **Recent mistakes:** weak characters come up more often too.
- **Review spacing:** a character you copy correctly comes back after 1, 2, 4, 8, 16, then 32 sessions. A mistake brings it back in the next session. Sessions are counted instead of days because the radio has no clock.

**Listening checks**

![Listening check](images/today_listening_check.png)

Some prompts show four characters. Press `1` to `4` for the one you heard. This way a sending slip isn't scored as a copying mistake. Keying the answer works too.

**Pace**

Characters are always sent at your chosen speed. Only the gaps between them change: they get shorter when at least 11 of your last 12 longer prompts were right, and longer when fewer than 60% were.

## How a lesson is passed

The next character unlocks when all three are true:

1. At least 90% of your last 50 characters were right.
2. At least 90% of your last 20 tries of the newest character were right (10 tries are enough to judge it).
3. No character of the lesson is below 75% of its recent tries. If one is, the screen says which: "WORK ON U TO PASS".

Each course keeps its own score. Characters that were shown on the screen never count as copied.

## All practice modes

Press `F`, `1` for the mode hub, or open `MENU` → **Morse Trainer** for the full list.

| Mode | What it's for |
| :--- | :--- |
| **Today** | The daily session described above |
| **Guided Course** | Step by step from the first paddle check: new character, listening, sending drill, warm-ups, then the lesson. Continues where you stopped, even after switching off |
| **Koch Learn / Preview** | Learn or listen to single characters of your lesson |
| **Koch Echo Trainer** | Hear it, key it back, characters of your lesson only |
| **Echo Trainer** | The same with random groups, words, abbreviations, callsigns, prefixes, your own text or your practice set |
| **CW Generator** | Listen only, for copying in your head or on paper |
| **QSO Bot** | A simulated contact, see below |
| **Free Keyer** | Key anything and see it decoded |
| **Paddle Check** | Test paddle and PTT, swap the paddles |

**Courses:** Morserino-32 (51 characters), LCWO (40), CW Academy (40), LICW (40), or your own order.

**Keys while practising**

| Key | Action |
| :--- | :--- |
| `UP` / `DOWN` | Character speed |
| `*` | Repeat the prompt, or pause the generator |
| `MENU` | Actions: repeat, skip, submit, add the next character, swap paddles, summary |
| `0` | Show or hide the prompt text (Echo Trainer and Generator only) |
| `EXIT` | Save and leave |
| 7 or more dits | Delete your answer and start it again |

If you pause too long inside a character, the trainer joins the two halves and tells you to keep the dots closer.

## QSO bot

![QSO bot copy check](images/qso_copy_check.png)

A simulated contact with another station. Answer its CQ, or call CQ yourself.

- After its first long over, key the **name**, the **place** and the **report** you heard. A wrong answer repeats that detail once. One wrong letter in a longer word counts as a sending slip.
- The text stays hidden. `0` shows it.
- Send `?` or `AGN` to hear it again, `QRS` for slower, `QRQ` for faster.
- `*` repeats the last over, `F` moves on to the next station.

**Styles:** standard, SOTA/POTA, contest. The copy questions are for the first two: standard asks for all three details, SOTA/POTA only for the report.

**Speed** follows your trainer settings: Easy is the same, Normal has a 2 WPM faster pace, Fast sends characters 3 WPM faster with a 5 WPM faster pace.

## Progress screens

`MENU` → **Progress/Stat**. Switch pages with `*`.

1. **Overview:** lesson, last 50 characters, totals, weakest character.
2. **Characters:** accuracy and recognition time for each one. `MENU` adds a character to your practice set.
3. **Chart:** accuracy, pace and recognition time of the last 32 speed tests, and your most frequent mix-ups.

![Progress chart](images/stats_chart.png)

On Linux, `python3 host/k1cw_tool.py history` prints the speed tests over USB.

## Options

`MENU` → **Morse Trainer** → **Trainer Options**. The most useful ones:

| Option | What it does | Default |
| :--- | :--- | :--- |
| Course | Character order | M32 |
| Koch Lesson | Number of characters in use | 2-4, depending on the course |
| Listen WPM | Speed of each character | 20 |
| Pace (Eff) | Overall speed including the gaps | 10 |
| Key WPM | Your sending speed | 18 |
| Echo Retries | Extra tries after a mistake. Today allows one, and none in the speed test | 3 |
| Think Time | Seconds to start answering | 5 |
| Listen Check | Answer some prompts on keys `1`-`4` | On |
| Auto Pace | Let your results change the pace | On |
| QSO Text | Show the QSO bot's text | Hide |
| Save Progr. | `GUEST` lets someone else practise without touching your progress | On |

**Snapshots** store four complete sets of trainer and keyer settings.

**Your own text:** `python3 host/k1cw_tool.py upload-text article.txt` loads up to 1020 bytes for the `FILE` source.

## Where the method comes from

- A controlled [Harvard study by Taylor (1943)](http://www.ks0man.org/Harvard_on_learning_code_1943.pdf) found that neither the order of characters nor the character speed changed how fast people learned. That is why K1-CW leaves both to you. Taylor suggested, but didn't prove, that spaced practice, frequent speed tests and progress charts help.
- Short, spread-out sessions and adding characters at 90% go back to [Koch](https://www.qsl.net/ng3p/haminfo/pierpont/c29.htm).
- The 0.6 second goal comes from [Morse Code World](https://morsecode.world/labs/adaptive-icr-2/), and copying contact details without text from the [CW Academy](https://cwops.org/cw-academy/). Both are teaching practice, not proven results.
