# sc02py — Votrax SC-02 / SSI-263 speech on a PC

Type English and hear it in the voice of the Votrax SC-02 (Silicon Systems SSI-263), the speech chip of 1980s talking
computers and reading machines. Or write its phonemes directly.

This is a Python binding to the [sc02 C library](https://github.com/JesseCake/sc02lib), the same code that runs on a
Raspberry Pi Pico 2, so the two sound identical. It renders about 200× faster than real time.

## Quick start: run it from a folder

Download it, run the setup once, then make it talk:

```
git clone https://github.com/JesseCake/sc02py.git
cd sc02py
./setup.sh
./sc02say "Hello, this is a cloned Votrax."
./sc02say -o hello.wav "Hello, this is a cloned Votrax."    # record to a WAV file instead
```

On Windows, use `setup.bat` and `sc02say` in the same way (untested so far).

`setup.sh` checks that you have what the build needs, and says what to install if you don't (see
[What you need](#what-you-need)). It then builds everything into a `.venv` folder inside the download, so nothing is
installed anywhere else, and it takes a few seconds. To remove it all, delete the folder. `./sc02say` takes every option the
`sc02py` command does (see [The `sc02py` command](#the-sc02py-command)), and works from any folder:
`~/sc02py/sc02say "Hi"`. To update later, run `git pull` and then `./setup.sh` again. `./setup.sh --no-play` skips the
sounddevice and numpy packages (see [Sound playback](#sound-playback-what-play-is-for)).

To use sc02py from your own Python code, or to have an `sc02py` command everywhere, install it instead (see [Installing](#installing)).

## What you need

- **Python 3.9 or newer.** Check with `python3 --version`.
- **A C compiler and Python's development headers.** `pip` compiles the C library while it installs sc02py, so these are
  needed once, at install time:

  | System | Install with |
  |---|---|
  | Debian, Ubuntu, Raspberry Pi OS | `sudo apt install build-essential python3-dev python3-venv` |
  | Fedora | `sudo dnf install gcc python3-devel` |
  | Arch | `sudo pacman -S base-devel` (the headers come with `python`) |
  | macOS | `xcode-select --install` |
  | Windows | [Visual Studio Build Tools](https://visualstudio.microsoft.com/visual-cpp-build-tools/), with the "Desktop development with C++" workload |

- **Git**, because the install command fetches the code from GitHub.

## Installing

`pip install` builds the package and creates a command called `sc02py`. Choose one of the two ways below. (Running it from a
folder, as in the quick start, needs neither.)

### Option 1: in a virtual environment (best if you want to use it from Python)

A virtual environment is a private folder of Python packages, so sc02py doesn't touch your system's Python. Newer Linux
distributions refuse `pip install` outside one, with an error about an "externally-managed-environment".

```
python3 -m venv ~/sc02-env                 # make the environment (once)
source ~/sc02-env/bin/activate             # use it (in each new terminal)
pip install "sc02py[play] @ git+https://github.com/JesseCake/sc02py.git"
```

On Windows, make and activate it with `py -m venv %USERPROFILE%\sc02-env` and `%USERPROFILE%\sc02-env\Scripts\activate`.
(The Windows and macOS installs have not been tried yet; Linux has.)

While the environment is active, `sc02py` and `import sc02py` both work. `deactivate` leaves it.

### Option 2: with pipx (best if you only want the command)

[pipx](https://pipx.pypa.io/) makes its own environment and puts the `sc02py` command on your PATH, so there is nothing to
activate:

```
pipx install "sc02py[play] @ git+https://github.com/JesseCake/sc02py.git"
```

### From a copy you downloaded or cloned

```
git clone https://github.com/JesseCake/sc02py.git
cd sc02py
pip install ".[play]"                      # inside a virtual environment, as above
```

Running `python3 src/sc02py/__init__.py` from the clone without installing won't work. The C part only exists once pip
has built it.

### Sound playback: what `[play]` is for

On Linux, sc02py talks straight to the desktop's sound server (PulseAudio, or PipeWire through its PulseAudio interface). It
uses the speakers and microphone chosen in your sound settings, and appears there and in `pavucontrol` as "sc02py", so you
can move it to another device while it runs. This needs nothing extra beyond `libpulse`, which desktop Linux already has.

`[play]` also installs `sounddevice` and `numpy`. sounddevice plays the audio where there is no sound server, and on macOS and
Windows. Without either, sc02py falls back to `paplay`, `pw-play` or `aplay` (Linux), `afplay` (macOS) or `ffplay`, whichever
is on your PATH. On Windows, playback needs
`[play]` or ffplay. Writing WAV files (`-o file.wav`) never needs anything extra. To install without `[play]`, use
`pip install git+https://github.com/JesseCake/sc02py.git`.

### Check that it works

```
sc02py --show "Hello there."               # prints phonemes: the library loaded
sc02py -o test.wav "Hello there."          # writes test.wav: the speech engine runs
sc02py "Hello there."                      # speaks: playback works
```

## The `sc02py` command

```
sc02py "Hello, this is a cloned Votrax."                  # speak it
sc02py -o hello.wav --pitch 80 --rate 8 "Hello there."   # write a WAV file instead
sc02py --show "Hello there."                             # print the phonemes and stop
sc02py --phonemes "@pitch=110 HF.1 EH1.1 UH3.2 LF.0 O.2 OU.1 U.3"   # phonemes, not English
echo "Text from a pipe." | sc02py                         # no text given: read it from the input
sc02py < story.txt                                        # a whole file
```

| Option | Meaning |
|---|---|
| `-o FILE`, `--out FILE` | write a 16-bit mono WAV file instead of playing |
| `--show` | print the phonemes the text turns into, and stop |
| `--phonemes` | the text is SC-02 phonemes (see [The phoneme format](#the-phoneme-format)), not English |
| `--pitch HZ` | voice pitch in Hz (default 100; the chip moves in steps of about a semitone) |
| `--rate N` | speed, 0–15, higher is faster (default 10, the chip maker's typical setting) |
| `--word-gap N` | pauses between words, 0–4 (default 1, about 50 ms). 0 runs the words together, as people speak; during a pause the chip relaxes to a neutral "uh" shape, and the next word glides in from it |
| `--intonation N` | how much the voice rises and falls, in semitones (default 4; 0 is flat, 8 is lively). See [Intonation](#intonation). |
| `--dur N` | 0–3, 0 longest (default 2): the length of phonemes that don't give their own. For English text that is only the pauses between words. |
| `--tone N` | the size of the voice, 0–255 (default 228): lower moves every resonance down for a bigger, deeper voice (try 214–222); higher is smaller. See [A deeper voice](#a-deeper-voice). |
| `--bass DB` | boost the low end for a fuller voice, in dB (default 0, off; 6–12 is plenty). See [A deeper voice](#a-deeper-voice). |
| `--lowpass HZ` | dull the sound like an old cabinet, board or toy speaker: a cutoff such as 3000 (default 0, off). See [Sounding older](#sounding-older). |
| `--calibrate`, `--mimic WAV`, `--mask` | listen to your voice: see [Your voice](#your-voice-calibration-mimic-and-the-live-mask) |
| `--midi WORDS` | play a list of words from a MIDI keyboard, one word per note: see [Playing words from MIDI](#playing-words-from-midi) |
| `--out-rate HZ` | sample rate of the audio (default 22050) |
| `--strict` | strict A/R timing (see `strict_ar` in the C library's README) |

`python -m sc02py` does the same as `sc02py`. `sc02py --help` lists the options.

## Using it from Python

A complete script:

```python
import sc02py

voice = sc02py.Voice(pitch=100, rate=10)

voice.play("Hello, this is a cloned Votrax.")              # speak and wait until done
voice.save_wav("hello.wav", "Hello, this is a cloned Votrax.")

voice.set(pitch=130)                                       # settings carry over to what's said next
voice.play("Now a little higher.")

print(sc02py.text_to_phonemes("Hello", intonation=0))      # HF.1 UH3.2 LF.1 O.2 OU.1 U.3 PA
```

**Getting the audio yourself:** `voice.say(text)` returns the samples as an `array('h')`: 16-bit mono at `voice.out_rate`
(22050 Hz unless you pass `out_rate=`). `voice.say(text, floats=True)` returns the engine's native float output instead.
With numpy: `numpy.frombuffer(voice.say(text), dtype=numpy.int16)`. `sc02py.write_wav(path, samples, rate)` and
`sc02py.play(samples, rate)` take those samples.

**Voice settings** (as `Voice(...)` arguments, or later with `voice.set(...)`): `pitch` (Hz), `rate` (0–15), `dur` (0–3),
`artic` (0–7, how quickly sounds blend), `amp` (0–15, loudness), `tone` (0–255, the chip's filter clock: higher makes every
formant higher and the voice smaller). `Voice(out_rate=..., strict_ar=..., intonation=...)` are fixed when the voice is made.

**Your own pronunciations:** `Voice(lookup={"votrax": "V OU T R AE1 K S"})`, or a function that takes a word and returns a
phoneme string, or `None` to leave the word to the built-in rules. Words arrive lower-case.

**Phonemes directly:** `voice.say_phonemes("@pitch=110 HF.1 EH1.1 UH3.2 LF.0")` and
`voice.play("...", phonemes=True)`. A bad phoneme raises `sc02py.SC02Error`.

**Lower layers:** `sc02py.Chip` is the bare chip, with `write(reg, value)`, `request()` (the A/R line), `render(n)`,
`render_until_request(n)`, `power_on()` and `pitch_regs(hz)`. `sc02py.Sequencer` is the phoneme queue, with `push`,
`push_row`, `say`, `idle` and `render`. They map one to one onto the C API, which the C library's README documents.

### The phoneme format

Tokens separated by spaces. **Phonemes** are the data book's names: `PA E E1 Y YI AY IE I A AI EH EH1 AE AE1 AH AH1 AW O OU OO
IU IU1 U U1 UH UH1 UH2 UH3 ER R R1 R2 L L1 LF W B D KV P T K HV HVC HF HFC HN Z S J SCH V F THV TH M N NG :A :OH :U :UH E2 LB`
(`sc02py.PHONEMES` lists them; `PA` is a pause). A phoneme can carry its own duration, written as in the data book:
`EH1.1`, where the digit is 0 (longest, about 100 ms at the default rate) to 3 (shortest, about 25 ms). **Settings** apply to
everything after them: `@rate=0..15 @artic=0..7 @amp=0..15 @tone=0..255 @dur=0..3 @pitch=<Hz> @semi=<±semitones> @glide=0..7`. Use `--show` (or
`text_to_phonemes`) on a sentence to see how the built-in rules spell things, then edit from there.

## Troubleshooting

| You see | What to do |
|---|---|
| `error: externally-managed-environment` | Install inside a virtual environment (Option 1) or with pipx (Option 2). |
| `command 'gcc' failed`, `cl.exe not found`, `xcrun: error` | No C compiler: see [What you need](#what-you-need). |
| `Python.h: No such file or directory` | Python's development headers are missing: `python3-dev` (Debian/Ubuntu) or `python3-devel` (Fedora). |
| `sc02say: not set up yet` | Run `./setup.sh` in the folder first. |
| `sc02py: command not found` | Activate the virtual environment (`source ~/sc02-env/bin/activate`). With pipx, run `pipx ensurepath` and open a new terminal. |
| `no way to play audio` | Install with `[play]`, or install `aplay`/`pw-play`/`paplay`/`ffplay`, or write a WAV with `-o`. |
| `the compiled part of sc02py is missing` | You are running it from the source folder. Install it with pip first (see above). |
| No sound with `[play]` on Linux | Check the output chosen in your sound settings: sc02py uses that one. With no sound server (PulseAudio or PipeWire), sounddevice needs the PortAudio library (`sudo apt install libportaudio2`); without it sc02py falls back to a player program. |

## Updating and removing

```
pip install --upgrade --force-reinstall "sc02py[play] @ git+https://github.com/JesseCake/sc02py.git"
pip uninstall sc02py
```

With pipx: `pipx reinstall sc02py` and `pipx uninstall sc02py`. To remove a virtual environment, delete its folder.

## Intonation

The voice rises and falls the way 1980s rule-based synthesizers did it:

- the pitch drifts down through each sentence, then starts again higher;
- the stressed syllable of each important word goes up, while small words like "the", "of" and "you" stay low;
- `.` ends low; `?` ends high, except after a question word ("Where are you going?" ends low, as people say it); a word before
  a comma rises a little, as in "red, green, and blue";
- the last word before `.`, `?`, `!` or a comma is said a little slower, as people slow down at the end of a sentence (the
  "me" of "please help me"). With `--intonation 0` the timing is left alone.

`--intonation N` (or `Voice(intonation=N)`, `text_to_phonemes(..., intonation=N)`) sets the range in semitones: 4 by default,
0 for the old flat voice, 6–8 for a livelier one. It only changes pitch, never timing. It works on your `--pitch`, so a lower
voice keeps the same tune. The rules don't understand the sentence, so they can't stress the word a person would choose.

Very low voices have less room. The chip has a break in its pitch range near 60 Hz that a tune can't glide across, so with
`--pitch 60` the voice can't fall below about 61 Hz, and below 57 Hz it can't rise above 59 Hz. From `--pitch 75` up there is
room both ways.

High voices get a rougher tune. The chip's pitch comes in steps, and the steps get wider as the pitch rises: under a
semitone at 100 Hz, about two at 200 Hz, about four at 400 Hz. Each move is rounded to the nearest step, so up high some
small moves disappear and others come out larger than asked. A smaller `--intonation` doesn't help much there; a lower
`--pitch` does. (Glide speed is handled for you: `@pitch` picks the chip's glide setting so a slide takes about as long at
any pitch.)

In phoneme strings the tune is written as `@semi=N`: semitones up (`+3`) or down (`-2`) from the last `@pitch`, with `@semi=0`
going back to it. `@glide=0..7` sets how quickly the chip slides between pitches;
`@pitch` sets it to suit the pitch, so write `@glide` after `@pitch` to choose your own. `--show` prints them, so you can copy a
sentence and adjust its tune by hand.

## Emphasis and inline phonemes

Two kinds of markup work in English text:

- **`*word*`** emphasises a word, or `*several words*`: a bigger rise in pitch, a longer stressed vowel, and no stress on
  anything after it in the sentence, which is how people say it. Compare `"I didn't say he took it"` with
  `"I didn't say *he* took it"` and `"I didn't say he *took* it"`.
- **`[ ... ]`** passes phonemes and settings straight through. Use it for a word the rules get wrong
  (`"Say [V OU T R AE1 K S] please"`), or to change the voice partway through
  (`"Normal voice. [@pitch=70 @rate=8] Lower and slower."`). With intonation on, change pitch with `@pitch` here, not
  `@semi`, because the next word sets its own `@semi`.

```
./sc02say "I didn't say *he* took it. [@pitch=70] But someone did."
```

In a shell, keep the text in quotes so `*` and `[` reach sc02say as they are.

## Your voice: calibration, mimic and the live mask

> **Not tested thoroughly yet.** Calibration, `--mimic`, `--mask` and pitch following (`--follow`) are new. So far they have
> only been tried on synthetic voices, never on a real person's voice, and the live mask has not been run on a real
> microphone. Expect rough edges, and treat the settings and descriptions below as a first version.

sc02py can listen to you and turn your voice into SC-02 speech: what you say, how long you hold each sound, and how your
pitch moves. There is no speech recognition model and nothing goes online. It measures the sound (loudness, pitch, the
shape of the spectrum) and compares it with recordings of your own voice that you make once. This needs numpy, which
`./setup.sh` installs, and a microphone for the live parts.

**1. Calibrate once.** You say 22 short items: eleven vowel words ("heed", "hid", "head"...) and eleven held sounds
("sss", "mmm", a breathy "hhh"...). That teaches it your voice and your normal pitch.

```
./sc02say --calibrate                     # live: it shows each item, you press Enter and say it
./sc02say --script                        # or print the script, record yourself reading it...
./sc02say --calibrate --from take.wav     # ...and calibrate from that recording
```

For a recording, leave about a second of silence before the first item and between items; it splits the recording at the
silences and expects exactly 22 pieces. Your profile is saved to `~/.config/sc02py/voice.json` (`--profile FILE` to keep
several). Calibrate again with the microphone you will use, in a quiet room.

**2. Mimic a recording.**

```
./sc02say --mimic me.wav                  # say what me.wav says
./sc02say --mimic me.wav --show           # print the phonemes it heard, with your timing and pitch
./sc02say --mimic me.wav -o robot.wav --pitch 50 --tone 218
```

The phoneme string from `--show` can be edited and spoken with `--phonemes`, or sent to a Pico.

**3. The live mask.** Speak, and the chip says it back as you go, about a tenth of a second behind.

```
./sc02say --mask --pitch 50 --tone 218 --lowpass 3000
./sc02say --mask take.wav -o masked.wav   # the same thing on a recording
```

Use headphones, or the microphone will hear the chip and feed back. It uses the microphone and speakers chosen in your
system's sound settings; `--device N` goes round those to a PortAudio device instead (list them with
`.venv/bin/python -m sounddevice`). Your loudness carries over too, so speaking quietly makes it quieter.

**Pitch.** By default only your pitch *movement* is copied. Your normal pitch (from calibration) becomes `--pitch`, and
when your voice goes up three semitones the chip does too. `--follow-scale 0.5` copies half your movement and 2 doubles it;
`--follow off` keeps the chip on one pitch. Movement is limited to 12 semitones either way so a squeak can't send it flying. This
following has only been checked against synthetic test voices so far.

**What to expect.** Vowels, hiss sounds (s, sh, f), m, n and breaks between words come through well. Stops (p, t, k, b,
d, g) are guessed from a short silence followed by a burst, and often come out as the wrong stop. l, w and y are weak, and
nasal sounds can turn into each other. Your timing, pitch and rhythm carry much of the meaning, so a listener follows
better than the phonemes suggest. It has been tested on synthetic voices only, not yet on a real person's voice.

## Playing words from MIDI

Make a list of words, one per line, and play them from a MIDI keyboard. Each note says the next word in the list at that
note's pitch, going round to the start again after the last word.

```
./sc02say --midi words.txt                          # the first MIDI keyboard it finds, out of the speakers
./sc02say --midi words.txt --midi-ports             # list the MIDI inputs
./sc02say --midi words.txt --midi-port launchkey    # pick one by part of its name
./sc02say --midi words.txt -o take.wav              # record what you play (Ctrl-C to stop)
./sc02say --midi words.txt --midi-file song.mid -o song.wav   # play a MIDI file through it instead
```

A word list (lines starting with `#` are comments):

```
# numbers
[U.1 N.2 O.1]
[D.2 O.1 S.1]
[T.2 R.2 EH.1 S.1]
[K.2 W.2 AH.1 T.2 R.2 O.1]
hello
```

Lines can be English or SC-02 phonemes in brackets. English words are said with no intonation, because the notes are the
tune. Phonemes give you exact control and suit words that aren't English.

| control | what it does |
|---|---|
| note on | the next word, at the note's pitch (A = 440 Hz), as loud as the velocity |
| a new note while a word plays | cuts it off and starts the next word at once |
| note off | nothing: the word finishes. With `--gate`, letting go of the key cuts the word off. With `--hold`, the word stays on its last vowel while the key is down, and finishes when you let go |
| space bar (on the computer) | back a word: the next note says the last one again. Press again to go back further |
| mod wheel (CC 1) | speaking rate, live, even mid-word: `--mod-range 4,14` by default (0–15 possible) |
| pitch bend | ±2 semitones by default (`--bend-range`) |

`--rate` sets the speed before the mod wheel moves, and `--tone`, `--bass` and `--lowpass` work as usual. MIDI support
needs `mido` and `python-rtmidi`; `./setup.sh` installs them, or use `pip install ".[midi]"`. On Linux, building
`python-rtmidi` may need `libasound2-dev` first. A note reaches the sound in about 10 ms, plus your sound card's own delay.

While you play, one line on the screen shows the word being said and the one the next note will say.

**Tuning.** The chip sets pitch in steps, and they get coarse higher up. From B0 (31 Hz, the lowest it can go; lower notes
play as B0) up to C#3, every note is within a third of a semitone. Above that, some notes are up to a semitone off (C4
comes out nearer B3), and above C5 they can be nearly three out. Play low: B0 to C#3 is in tune, and that range suits a
robot voice anyway.

### To investigate next: words of several syllables

`--hold` stretches only a word's last vowel, so "silver" is always a quick "sil" and a long "verrr", however slow the song.
None of these ideas is built yet. All of them first need words split into syllables, which the phonemes mostly show.

- **Syllables by overlapping notes.** A second note played while the first is still down moves to the word's next syllable,
  at the new pitch, instead of to the next word. The player sets the timing exactly, and a word can carry a tune. Notes
  overlapped by accident would change the syllable, so it needs to be an option. Probably the best for playing by hand.
- **Syllables by tempo.** Each syllable before the last gets a share of a beat, and the last holds until the key is let go.
  The tempo could come from:
  - MIDI clock (24 ticks a beat), from a DAW, drum machine or sequencer. It follows tempo changes, but many keyboards don't
    send it.
  - the MIDI file, with `--midi-file`. The file also gives each note's length, so syllables could be fitted exactly.
  - a typed `--bpm`, or a tapped key.

  Open questions: what to do when the key is let go before the last syllable, and what share each syllable gets ("machine"
  wants a short first one, "silver" a longer one; the rules' own vowel lengths may help).
- **A pedal or spare key for "back a word"**, to do what the space bar does without leaving the MIDI keyboard.

## Sounding older

The model is bright: it carries everything up to the top of the audio. The real chips were heard through simple output
filters, small amplifiers and cheap speakers, which took the edge off. `--lowpass HZ` (or `Voice(lowpass=HZ)`, or
`voice.chip.set_lowpass(HZ)` at any time) adds a steep lowpass filter at that cutoff:

| `--lowpass` | sounds like |
|---|---|
| 0 | the bare chip (default) |
| 4000 | a decent amplifier and speaker |
| 3000 | an arcade cabinet or home computer speaker |
| 2000 | a toy, or a voice through a wall |

```
./sc02say --lowpass 3000 --pitch 75 --intonation 5 "Intruder alert! Intruder alert!"
```

## A deeper voice

Lowering `--pitch` alone doesn't make the voice sound much deeper. Each cycle of the chip's voice is a sharp click that
rings its resonances and dies away, with almost no energy at the pitch itself, so a low pitch sounds like a slow buzz.
What makes a voice sound big is lower resonances, as from a longer throat. `--tone` sets that: it is the chip's filter
clock, and every resonance moves with it (220 puts them about 20% lower, 214 about a third lower). Timing doesn't change.

The pitch goes down to about 30 Hz. Around 60 Hz there is a break in the chip's pitch range that a tune can't glide
across (see [Intonation](#intonation)), so for a very low voice use 50 or less rather than 60:

```
./sc02say --pitch 45 --tone 218 --lowpass 3000 "Intruder alert! Intruder alert!"
```

For more weight still, `--bass DB` (or `Voice(bass=DB)`) boosts everything below about 300 Hz and turns the rest down to
match, so it is no louder overall and doesn't clip. 6 is a touch, 12 is a lot. The real chips had no such thing; it is
there because it sounds good:

```
./sc02say --pitch 45 --tone 218 --bass 12 --lowpass 3000 "Intruder alert! Intruder alert!"
```

## How it sounds, and what it isn't

Robotic, like the original. The text-to-phoneme stage uses simple rules plus a 1,800-word exception dictionary,
so some words come out wrong. Stress sets each vowel's length and the intonation (above). The phoneme choices and durations
follow the chip maker's own programming guide. The C library's README explains what was tested and what wasn't. In short:
the chip model matches its reference closely, and the phoneme choices have not yet been checked by ear.

## Development

**Listening test.** `tools/ear_test.txt` is 28 everyday sentences that between them use every sound the text rules make
("Good morning Tommy, did you feed the cat?", "The cat jumped over the white fence."). Before each one, a note says which
words to listen to. `.venv/bin/python tools/ear_test.py` says them
one line at a time (Enter: next, r: again, b: back, q: stop), and takes any `sc02say` voice options, such as `--pitch 70`.
`--file` plays a list of your own instead.

```
git clone https://github.com/JesseCake/sc02py.git && cd sc02py
python3 -m venv .venv && source .venv/bin/activate
pip install -e .                       # builds the C extension in place; Python edits take effect without reinstalling
python -m unittest discover tests
tools/update_vendor.sh ../sc02lib      # refresh csrc/ from a checkout of the C library next to this one
```

`csrc/` is a copy of the C library's sources. Change the C code in [sc02lib](https://github.com/JesseCake/sc02lib) first,
then run `tools/update_vendor.sh` here and reinstall (C changes need a rebuild: `pip install -e .` again). `csrc/VENDORED`
records which revision was copied. The only file of its own in `csrc/` is `sc02_pyext.c`, which makes the library loadable as
a Python extension.

## Licence

MIT (`LICENSE`): Copyright (c) 2026 Jesse Stevens, and Tamas Geczy for the chip model. The bundled C library carries notices that apply to this package too: see `NOTICE`, and `csrc/NOTICE`,
`csrc/CMUDICT_LICENSE` and `csrc/MAME_LICENSE`.
