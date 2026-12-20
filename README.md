# sc02py — Votrax SC-02 / SSI-263 speech on a PC

Type English and hear it in the voice of the Votrax SC-02 (Silicon Systems SSI-263), the speech chip of 1980s talking
computers and reading machines. Or write its phonemes directly.

This is a Python binding to the [sc02 C library](https://github.com/JesseCake/sc02lib), the same code that runs on a
Raspberry Pi Pico 2, so the two sound identical. It renders about 200× faster than real time. `pip` compiles the C when you
install it, so you need a C compiler (gcc or clang on Linux, Xcode's command-line tools on a Mac, Visual Studio Build Tools on
Windows). Nothing else is required.

## Install

```
pip install git+https://github.com/JesseCake/sc02py.git
pip install "sc02py[play] @ git+https://github.com/JesseCake/sc02py.git"    # also sounddevice + numpy for playback
```

Without `[play]`, playback uses `aplay`, `pw-play` or `paplay` (Linux) or `afplay` (macOS) if one is on your PATH.
Writing WAV files never needs anything extra.

## Command line

```
sc02py "Hello, this is a cloned Votrax."                  # speak it
sc02py -o hello.wav --pitch 80 --rate 6 "Hello there."   # write a WAV file
sc02py --phonemes "@pitch=110 HF EH1 L OU"               # phonemes, not English
sc02py --show "Hello there."                             # print the phonemes and stop
echo "Text from a pipe." | sc02py
```

`--pitch` in Hz (default 100), `--rate` 0–15 (default 9, higher is faster), `--dur` 0–3 (default 2, 0 is longest),
`--out-rate` sample rate (default 22050), `--strict` for strict A/R timing (see the C library's README). `python -m sc02py`
works too.

## From Python

```python
import sc02py

v = sc02py.Voice(pitch=100, rate=9)
v.play("Hello, this is a cloned Votrax.")
v.save_wav("hello.wav", "Hello, this is a cloned Votrax.")

pcm = v.say("Hello")                     # array('h'): 16-bit mono samples at v.out_rate
pcm = v.say("Hello", floats=True)        # array('f'): the model's native float output
v.set(pitch=120, rate=7)                 # settings carry over to what's said next

sc02py.text_to_phonemes("Hello")         # 'HF EH L OU PA'
v.say_phonemes("@pitch=110 HF EH1 L OU PA")
```

numpy users: `numpy.frombuffer(pcm, dtype=numpy.int16)`.

**Your own pronunciations:** `Voice(lookup={"votrax": "V OU T R AE1 K S"})`, or a function `word -> phoneme string or None`.
Words arrive lower-case.

**The phoneme format:** phonemes are the data book's names (`PA E E1 Y … HF HFC HN Z S J SCH V F THV TH M N NG :A :OH :U :UH
E2 LB`; `sc02py.PHONEMES` lists all 64). Settings apply to what follows: `@rate=0..15 @artic=0..7 @amp=0..15 @tone=0..255
@dur=0..3 @pitch=<Hz>`.

**Lower layers:** `sc02py.Chip` is the bare chip, with `write(reg, value)`, `request()` (the A/R line), `render(n)`,
`render_until_request(n)`, `power_on()` and `pitch_regs(hz)`. `sc02py.Sequencer` is the phoneme queue, with `push`,
`push_row`, `say`, `idle` and `render`. They map one to one onto the C API, which the C library's README documents.

## How it sounds, and what it isn't

Flat and robotic, like the original. The text-to-phoneme stage uses simple rules plus a 1,500-word exception dictionary,
with no intonation, so some words come out wrong. The C library's README explains what was tested and what wasn't.
In short: the chip model matches its reference closely, and the phoneme choices have not yet been tuned by ear.

## Development

```
pip install -e .                       # builds the extension in place
python -m unittest discover tests
tools/update_vendor.sh ../sc02lib      # refresh csrc/ from a checkout of the C library
```

`csrc/` is a copy of the C library's sources. Change the C code in [sc02lib](https://github.com/JesseCake/sc02lib),
then run `tools/update_vendor.sh` here. `csrc/VENDORED` records which revision was copied. The only file of its own in `csrc/`
is `sc02_pyext.c`, which makes the library loadable as a Python extension.

## Licence

MIT (`LICENSE`). The bundled C library carries notices that apply to this package too: see `NOTICE`, and `csrc/NOTICE`,
`csrc/CMUDICT_LICENSE` and `csrc/MAME_LICENSE`.
