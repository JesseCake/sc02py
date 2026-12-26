"""sc02py -- Votrax SC-02 / SSI-263 speech on a PC: English text or phonemes in, audio out.

A ctypes binding to the sc02 C library (https://github.com/JesseCake/sc02lib), the same code that runs on the
microcontroller, so it sounds identical and runs ~200x faster than real time.  pip compiles the C at install time.

    import sc02py
    v = sc02py.Voice(pitch=100, rate=10)
    v.play("Hello, this is a cloned Votrax.")          # PulseAudio / PipeWire, else sounddevice, else a player program
    v.save_wav("hello.wav", "Hello, this is a cloned Votrax.")
    pcm = v.say("Hello")                               # array('h') of 16-bit samples at v.out_rate
    pcm = v.say_phonemes("@pitch=110 HF EH1 L OU PA")  # the sequencer's own phoneme format
    sc02py.text_to_phonemes("Hello")                   # 'HF.1 UH3.2 LF.1 O.2 OU.1 U.3 PA'

Lower layers, one for one with the C API: Chip (sc02.h: registers, A/R, render) and Sequencer (sc02_seq.h).

Command line (also python -m sc02py):
    sc02py "Hello there."                              # speak it
    sc02py -o out.wav --pitch 80 --rate 6 "Hello there."
    sc02py --phonemes "@pitch=110 HF EH1 L OU"
    sc02py --show "Hello there."                       # print the phonemes only
    echo "Text from a pipe." | sc02py
"""
import array
import ctypes as C
import os
import shutil
import subprocess
import sys
import tempfile
import wave

__version__ = "0.1.0"

__all__ = ["Voice", "Chip", "Sequencer", "Attrs", "SC02Error", "text_to_phonemes", "phoneme_name", "phoneme_code",
           "PHONEMES", "write_wav", "play"]


class SC02Error(Exception):
    pass


# ----------------------------------------------------------------------------------------------------- load the library

def _library_path():
    if os.environ.get("SC02_LIB"):                 # a library you built yourself
        return os.environ["SC02_LIB"]
    try:
        from . import _sc02                         # the C library, built by pip as an (empty) extension module
    except ImportError as e:
        raise SC02Error("the compiled part of sc02py is missing (%s): install with pip, e.g. pip install ., "
                        "rather than running from the source tree" % e) from None
    return _sc02.__file__


_lib = C.CDLL(_library_path())


class _Config(C.Structure):
    _fields_ = [("out_rate_hz", C.c_uint32), ("xck_hz", C.c_uint32), ("strict_ar", C.c_bool), ("pcm_gain", C.c_float)]


class Attrs(C.Structure):
    """sc02_attrs_t: rate 0..15, artic 0..7, amp 0..15, tone 0..255 (0xE4 default), r1, r2lo (pitch; see Chip.pitch_regs)."""
    _fields_ = [("rate", C.c_uint8), ("artic", C.c_uint8), ("amp", C.c_uint8), ("tone", C.c_uint8),
                ("r1", C.c_uint8), ("r2lo", C.c_uint8)]


class _Row(C.Structure):
    _fields_ = [("r", C.c_uint8 * 5)]


_LOOKUP = C.CFUNCTYPE(C.c_void_p, C.c_char_p, C.c_void_p)


class _TextCfg(C.Structure):
    _fields_ = [("word_gap", C.c_ubyte), ("comma_gap", C.c_ubyte), ("sentence_gap", C.c_ubyte), ("dark_l", C.c_ubyte),
                ("intonation", C.c_byte), ("user_lookup", _LOOKUP), ("user_ctx", C.c_void_p)]


def _sig(name, res, *args):
    f = getattr(_lib, name)
    f.restype, f.argtypes = res, list(args)
    return f


_P, _I16, _F32 = C.c_void_p, C.POINTER(C.c_int16), C.POINTER(C.c_float)
_sizeof_chip = _sig("sc02_py_sizeof_chip", C.c_size_t)
_sizeof_seq = _sig("sc02_py_sizeof_seq", C.c_size_t)
_init = _sig("sc02_init", None, _P, C.POINTER(_Config))
_write = _sig("sc02_write", None, _P, C.c_uint, C.c_uint)
_read_reg = _sig("sc02_read_reg", C.c_uint, _P, C.c_uint)
_request = _sig("sc02_request", C.c_bool, _P)
_set_xck = _sig("sc02_set_xck", None, _P, C.c_uint32)
_set_snap = _sig("sc02_set_snap_pitch", None, _P, C.c_bool)
_set_tract = _sig("sc02_set_tract", None, _P, C.c_uint)
_set_lowpass = _sig("sc02_set_lowpass", None, _P, C.c_float)
_set_bass = _sig("sc02_set_bass", None, _P, C.c_float)
_ticks = _sig("sc02_ticks", C.c_uint32, _P)
_render_f32 = _sig("sc02_render_f32", C.c_size_t, _P, _F32, C.c_size_t)
_render_i16 = _sig("sc02_render_i16", C.c_size_t, _P, _I16, C.c_size_t)
_until_f32 = _sig("sc02_render_until_request_f32", C.c_size_t, _P, _F32, C.c_size_t)
_until_i16 = _sig("sc02_render_until_request_i16", C.c_size_t, _P, _I16, C.c_size_t)
_ph_name = _sig("sc02_phoneme_name", C.c_char_p, C.c_uint)
_ph_code = _sig("sc02_phoneme_code", C.c_int, C.c_char_p)
_power_on = _sig("sc02_power_on", None, _P, C.c_uint, C.POINTER(Attrs))
_pitch_regs = _sig("sc02_pitch_regs", C.c_float, _P, C.c_float, C.POINTER(C.c_uint8), C.POINTER(C.c_uint8))
_seq_init = _sig("sc02_seq_init", None, _P, _P, C.c_uint, C.POINTER(Attrs))
_seq_push_row = _sig("sc02_seq_push_row", C.c_bool, _P, C.POINTER(_Row))
_seq_push = _sig("sc02_seq_push", C.c_bool, _P, C.c_uint)
_seq_say_ex = _sig("sc02_seq_say_ex", C.c_int, _P, _P, C.POINTER(C.c_void_p), C.POINTER(C.c_int))
_seq_pending = _sig("sc02_seq_pending", C.c_size_t, _P)
_seq_space = _sig("sc02_seq_space", C.c_size_t, _P)
_seq_idle = _sig("sc02_seq_idle", C.c_bool, _P)
_seq_interrupt = _sig("sc02_seq_interrupt", None, _P)
_seq_apply_now = _sig("sc02_seq_apply_now", None, _P)
_seq_render_f32 = _sig("sc02_seq_render_f32", C.c_size_t, _P, _F32, C.c_size_t)
_seq_render_i16 = _sig("sc02_seq_render_i16", C.c_size_t, _P, _I16, C.c_size_t)
_text_cfg_init = _sig("sc02_text_cfg_init", None, C.POINTER(_TextCfg))
_text_to_ph = _sig("sc02_text_to_phonemes", C.c_long, C.c_char_p, C.c_char_p, C.c_size_t, C.POINTER(_TextCfg))

PHONEMES = tuple(_ph_name(i).decode() for i in range(64))


def phoneme_name(code):
    """The data book's name of phoneme code 0..63 ('PA', 'E', ... 'LB')."""
    n = _ph_name(code)
    if n is None:
        raise ValueError("phoneme code must be 0..63")
    return n.decode()


def phoneme_code(name):
    """Code of a phoneme name (case-insensitive); -1 if unknown."""
    return _ph_code(name.encode())


def _render(fn, handle, n, floats):
    buf = (C.c_float if floats else C.c_int16) * n
    b = buf()
    got = fn(handle, b, n)
    out = array.array("f" if floats else "h")
    out.frombytes(memoryview(b).cast("B")[:got * C.sizeof(b._type_)])
    return out


# ------------------------------------------------------------------------------------------------------------- the chip

class Chip:
    """One SC-02 (sc02.h).  Write registers, watch A/R, pull audio."""

    def __init__(self, out_rate=22050, xck_hz=0, strict_ar=False, pcm_gain=0.0):
        self.out_rate = out_rate
        self._mem = C.create_string_buffer(_sizeof_chip() + 16)
        self._h = (C.addressof(self._mem) + 15) & ~15          # sc02_t wants 8-byte alignment; give it 16
        _init(self._h, C.byref(_Config(out_rate, xck_hz, strict_ar, pcm_gain)))

    def write(self, reg, value):
        """Register write as on the bus: reg 0..7 (RS2..RS0; 4..7 all mean R4), value 0..255."""
        _write(self._h, reg, value)

    def read_reg(self, reg):
        return _read_reg(self._h, reg)

    def request(self):
        """A/R is asserted: the phoneme finished and the chip wants the next one."""
        return _request(self._h)

    def set_xck(self, hz):
        _set_xck(self._h, hz)

    def set_snap_pitch(self, on):
        _set_snap(self._h, on)

    def set_tract(self, phoneme):
        """Put the vocal tract straight into a phoneme's shape (a code or a name), as if it had been sounding.  The model
        powers up with every formant at 0, and a first vowel glides up from there through R's colouring; the Sequencer
        does this itself, so call it only when driving the chip directly."""
        code = phoneme if isinstance(phoneme, int) else phoneme_code(phoneme)
        if not 0 <= code <= 63:
            raise ValueError("unknown phoneme %r" % (phoneme,))
        _set_tract(self._h, code)

    def set_lowpass(self, hz):
        """Dull the output like an old board and speaker: cutoff in Hz (2500-4000 sounds period), 0 or None for off."""
        _set_lowpass(self._h, float(hz or 0))

    def set_bass(self, db):
        """Boost everything below about 300 Hz by db (0..24; 6-12 is plenty), for a fuller voice.  0 or None for off."""
        _set_bass(self._h, float(db or 0))

    @property
    def ticks(self):
        return _ticks(self._h)

    def render(self, n, floats=False):
        """Exactly n samples: array('h'), or array('f') with floats=True."""
        return _render(_render_f32 if floats else _render_i16, self._h, n, floats)

    def render_until_request(self, n, floats=False):
        """Up to n samples, stopping at the first tick where A/R is asserted."""
        return _render(_until_f32 if floats else _until_i16, self._h, n, floats)

    def power_on(self, mode=3, attrs=None, **kw):
        """The power-up sequence.  attrs: an Attrs, or keywords rate/artic/amp/tone/r1/r2lo."""
        a = attrs or Attrs(**{"rate": 9, "artic": 5, "amp": 15, "tone": 0xE4, **kw})
        _power_on(self._h, mode, C.byref(a))

    def pitch_regs(self, hz):
        """(r1, r2lo, actual_hz) for a pitch near hz in mode 3."""
        r1, r2 = C.c_uint8(), C.c_uint8()
        got = _pitch_regs(self._h, hz, C.byref(r1), C.byref(r2))
        return r1.value, r2.value, got


# -------------------------------------------------------------------------------------------------------- the sequencer

class Sequencer:
    """A queue in front of a Chip (sc02_seq.h): push rows, phonemes or phoneme text; render; it answers A/R."""

    def __init__(self, chip, mode=3, attrs=None):
        self.chip = chip                                          # keep it alive: the C side holds a pointer to it
        self._mem = C.create_string_buffer(_sizeof_seq() + 16)
        self._h = (C.addressof(self._mem) + 15) & ~15
        _seq_init(self._h, chip._h, mode, C.byref(attrs) if attrs else None)

    def push_row(self, regs):
        """Queue five register values R0..R4; False if the queue is full."""
        return _seq_push_row(self._h, C.byref(_Row((C.c_uint8 * 5)(*regs))))

    def push(self, phoneme):
        """Queue one phoneme (a code or a name); False if the queue is full."""
        code = phoneme if isinstance(phoneme, int) else phoneme_code(phoneme)
        if not 0 <= code <= 63:
            raise ValueError("unknown phoneme %r" % (phoneme,))
        return _seq_push(self._h, code)

    def say(self, text):
        """Take as much of a phoneme string ("@pitch=110 HF EH1 L OU") as fits in the queue.
        Returns (phonemes_queued, rest): rest is the text not yet taken ('' when all of it was).
        Raises SC02Error on an unknown phoneme or bad setting."""
        buf = C.create_string_buffer(text.encode())
        rest, pushed = C.c_void_p(), C.c_int()
        r = _seq_say_ex(self._h, C.addressof(buf), C.byref(rest), C.byref(pushed))
        tail = buf.raw[(rest.value or C.addressof(buf)) - C.addressof(buf):].split(b"\0", 1)[0].decode()
        if r == 1:
            raise SC02Error("bad token at: %r" % tail[:40])
        return pushed.value, tail

    @property
    def pending(self):
        return _seq_pending(self._h)

    @property
    def space(self):
        return _seq_space(self._h)

    def idle(self):
        """The queue is empty and the last phoneme has finished."""
        return _seq_idle(self._h)

    def interrupt(self):
        """Cut off what is playing: queued rows are dropped and the next phoneme pushed starts at once at the next
        render (or, if none is pushed, a pause starts at once)."""
        _seq_interrupt(self._h)

    def apply_now(self):
        """Apply settings just given with say("@rate=12") to the sound playing now and to the rows still queued."""
        _seq_apply_now(self._h)

    def render(self, n, floats=False):
        return _render(_seq_render_f32 if floats else _seq_render_i16, self._h, n, floats)


# ------------------------------------------------------------------------------------------------------- text, made easy

def _make_text_cfg(word_gap=None, comma_gap=None, sentence_gap=None, dark_l=None, lookup=None, intonation=None):
    cfg = _TextCfg()
    _text_cfg_init(C.byref(cfg))
    if intonation is not None and not 0 <= intonation <= 36:
        raise ValueError("intonation is a range in semitones, 0..36")
    for k, v in (("word_gap", word_gap), ("comma_gap", comma_gap), ("sentence_gap", sentence_gap), ("dark_l", dark_l),
                 ("intonation", intonation)):
        if v is not None:
            setattr(cfg, k, int(v))
    keep = []
    if lookup is not None:
        get = lookup.get if isinstance(lookup, dict) else lookup

        def cb(word, _ctx):
            s = get(word.decode())
            if not s:
                return None
            b = C.create_string_buffer(s.encode())
            keep[:] = [b]                         # must stay valid until the next call
            return C.addressof(b)
        cfg.user_lookup = _LOOKUP(cb)
        keep_cb = cfg.user_lookup
    else:
        keep_cb = None
    return cfg, (keep, keep_cb)


def text_to_phonemes(text, *, word_gap=None, comma_gap=None, sentence_gap=None, dark_l=None, lookup=None, intonation=None):
    """English text -> the SC-02 phoneme string the sequencer reads ("HF.1 UH3.2 LF.1 O.2 OU.1 U.3 PA").
    lookup: a dict or a function word -> phoneme string (or None) to say chosen words your way; words arrive lower-case.
    intonation: the pitch range in semitones (default 4; 0 for one flat pitch), written as @semi=N tokens."""
    cfg, _keep = _make_text_cfg(word_gap, comma_gap, sentence_gap, dark_l, lookup, intonation)
    src = text.encode("utf-8", "replace")
    cap = 256 + 64 * len(src)
    while True:
        out = C.create_string_buffer(cap)
        n = _text_to_ph(src, out, cap, C.byref(cfg))
        if n >= 0:
            return out.value.decode()
        cap *= 2


class Voice:
    """Text in, audio out.  One Chip and one Sequencer; settings persist between calls (as @settings do on the chip).

    out_rate: sample rate in Hz.  pitch: Hz (the chip steps about a semitone near 100 Hz).  rate 0..15 (higher = faster).
    dur 0..3 (0 longest): for phonemes without their own duration, which in English text means only the pauses between
    words (the text layer gives every phoneme its own, e.g. EH1.1).  artic 0..7, amp 0..15, tone 0..255.  strict_ar: see the README.  lookup: dict or function
    word -> SC-02 phoneme string for words you want said your way.  lowpass: a cutoff in Hz to dull the output like the
    boards and speakers these chips played through (2500-4000; default None, off).  bass: a boost in dB below about 300 Hz
    for a fuller voice (6-12; default None, off).  intonation: the rise and fall of the voice, as a range in
    semitones (default 4; 0 speaks on one pitch).  word_gap/comma_gap/sentence_gap/dark_l: as sc02_text."""

    def __init__(self, out_rate=22050, pitch=100, rate=10, dur=2, artic=None, amp=None, tone=None, strict_ar=False,
                 xck_hz=0, pcm_gain=0.0, mode=3, lookup=None, word_gap=None, comma_gap=None, sentence_gap=None, dark_l=None,
                 intonation=None, lowpass=None, bass=None):
        self.out_rate = out_rate
        self.chip = Chip(out_rate, xck_hz, strict_ar, pcm_gain)
        self.seq = Sequencer(self.chip, mode)
        self.chip.set_lowpass(lowpass)
        self.chip.set_bass(bass)
        self.text_options = dict(word_gap=word_gap, comma_gap=comma_gap, sentence_gap=sentence_gap, dark_l=dark_l,
                                 lookup=lookup, intonation=intonation)
        self.set(pitch=pitch, rate=rate, dur=dur, artic=artic, amp=amp, tone=tone)

    def set(self, **settings):
        """Change pitch / rate / dur / artic / amp / tone for what is said next."""
        s = " ".join("@%s=%d" % (k, round(v)) for k, v in settings.items() if v is not None)
        if s:
            n, rest = self.seq.say(s)
            if rest:
                raise SC02Error("could not apply %r" % s)

    def phonemes(self, text):
        return text_to_phonemes(text, **self.text_options)

    def say_phonemes(self, phonemes, floats=False, tail_s=0.25, max_s=600):
        """Speak a phoneme string (with @settings) and return all of its audio."""
        out = array.array("f" if floats else "h")
        rest = phonemes
        while rest.strip():
            _, rest = self.seq.say(rest)
            if rest.strip():
                out += self.seq.render(2048, floats)        # queue full: let it drain a little
        limit = int(max_s * self.out_rate)
        while not self.seq.idle() and len(out) < limit:
            out += self.seq.render(512, floats)
        out += self.seq.render(int(tail_s * self.out_rate), floats)
        return out

    def say(self, text, floats=False, tail_s=0.25):
        """Speak English text; returns array('h') (or array('f')) of samples at self.out_rate."""
        return self.say_phonemes(self.phonemes(text), floats, tail_s)

    def save_wav(self, path, text, phonemes=False):
        pcm = self.say_phonemes(text) if phonemes else self.say(text)
        write_wav(path, pcm, self.out_rate)
        return len(pcm) / self.out_rate

    def play(self, text, phonemes=False):
        play(self.say_phonemes(text) if phonemes else self.say(text), self.out_rate)


# ------------------------------------------------------------------------------------------------------------ audio out

def write_wav(path, pcm, rate):
    """16-bit mono WAV from an array('h') (or any int16 buffer)."""
    if sys.byteorder != "little":
        pcm = array.array("h", pcm)
        pcm.byteswap()
    with wave.open(path, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(bytes(pcm))


def play(pcm, rate):
    """Play 16-bit mono samples and wait until done: on the speakers chosen in the system's sound settings (PulseAudio or
    PipeWire); without a sound server, sounddevice if installed, else an audio player on PATH."""
    from . import pulse
    try:
        return pulse.play(pcm, rate)
    except pulse.Unavailable:
        pass
    try:
        import sounddevice as sd
        import numpy as np
        sd.play(np.frombuffer(bytes(pcm), dtype=np.int16), rate, blocking=True)
        return
    except (ImportError, OSError):     # not installed, or its PortAudio library is missing: try a player program
        pass
    raw = bytes(pcm)
    players = [
        ("paplay", ["paplay", "--raw", "--format=s16le", "--channels=1", "--rate=%d" % rate]),
        ("pw-play", ["pw-play", "--format", "s16", "--channels", "1", "--rate", str(rate), "-"]),
        ("aplay", ["aplay", "-q", "-t", "raw", "-f", "S16_LE", "-c", "1", "-r", str(rate), "-"]),
    ]
    for exe, cmd in players:                               # one that fails (no sound server, say) passes to the next
        if shutil.which(exe) and subprocess.run(cmd, input=raw).returncode == 0:
            return
    for exe in ("afplay", "ffplay"):                       # these want a file
        if shutil.which(exe):
            fd, tmp = tempfile.mkstemp(suffix=".wav")
            os.close(fd)
            try:
                write_wav(tmp, pcm, rate)
                subprocess.run([exe] + (["-nodisp", "-autoexit", "-loglevel", "quiet"] if exe == "ffplay" else []) + [tmp],
                               check=True)
            finally:
                os.unlink(tmp)
            return
    raise SC02Error("no way to play audio: pip install sounddevice numpy, or install aplay/paplay, or use -o out.wav")


# --------------------------------------------------------------------------------------------------------- command line

def _main(argv=None):
    import argparse
    ap = argparse.ArgumentParser(prog="sc02py", description="Speak text through the SC-02 / SSI-263 model.")
    ap.add_argument("text", nargs="*", help="text to speak (default: read stdin)")
    ap.add_argument("-o", "--out", help="write a WAV file instead of playing")
    ap.add_argument("--phonemes", action="store_true", help="the text is SC-02 phonemes (\"@pitch=110 HF EH1 L OU\")")
    ap.add_argument("--show", action="store_true", help="print the phonemes and exit")
    ap.add_argument("--pitch", type=float, default=100, help="Hz (default 100)")
    ap.add_argument("--rate", type=int, default=10, help="0..15, higher is faster (default 10)")
    ap.add_argument("--dur", type=int, default=2, help="0..3, 0 is longest (default 2): phonemes without their own duration, so for English only the pauses between words")
    ap.add_argument("--word-gap", type=int, default=1, metavar="N",
                    help="pauses between words, 0..4 (default 1, about 50 ms; 0 runs the words together, as people speak)")
    ap.add_argument("--intonation", type=int, default=4, metavar="SEMITONES",
                    help="how much the voice rises and falls (default 4; 0 is flat, 8 is lively)")
    ap.add_argument("--tone", type=int, default=None, metavar="N",
                    help="the chip's filter clock, 0..255: the size of the voice. Lower moves every formant down, a bigger, "
                         "deeper voice (default 228; try 215-222); higher is smaller (233 is the data sheet's adult setting)")
    ap.add_argument("--bass", type=float, default=0, metavar="DB",
                    help="boost the low end for a fuller voice, in dB (default 0, off; 6-12 is plenty, at most 24)")
    ap.add_argument("--lowpass", type=float, default=0, metavar="HZ",
                    help="dull the sound like an old cabinet or toy: a cutoff such as 3000 (default 0, off)")
    ap.add_argument("--out-rate", type=int, default=22050, help="sample rate (default 22050)")
    ap.add_argument("--strict", action="store_true", help="strict_ar (see README)")
    g = ap.add_argument_group("your voice (needs numpy; see the README's 'Your voice' section)")
    g.add_argument("--calibrate", action="store_true",
                   help="learn your voice: say a short list of sounds into the microphone (or give --from)")
    g.add_argument("--from", dest="from_wav", metavar="WAV", help="with --calibrate: a recording of the script instead")
    g.add_argument("--script", action="store_true", help="print the calibration script, to record it yourself")
    g.add_argument("--mimic", metavar="WAV", help="say what this recording of you says, with its timing and your pitch")
    g.add_argument("--mask", nargs="?", const=True, metavar="WAV",
                   help="live: speak into the microphone and the chip says it back (use headphones).  With a WAV file, "
                        "run the mask on that instead (with -o to keep the result)")
    g.add_argument("--device", help="with --mask: use this PortAudio device (a number or part of a name; see python -m sounddevice) "
                   "instead of the microphone and speakers chosen in the system's sound settings")
    g.add_argument("--profile", metavar="FILE", help="where your voice profile is kept (default %s)" % _profile_hint())
    g.add_argument("--follow", choices=("relative", "off"), default="relative",
                   help="relative (default): the chip's pitch moves as yours does, around --pitch; off: one pitch")
    g.add_argument("--follow-scale", type=float, default=1.0, metavar="X",
                   help="how much of your pitch movement to copy (default 1.0; 0.5 half, 2 double)")
    m = ap.add_argument_group("MIDI: each note says the next word of a list, at its pitch (needs pip install '.[midi]')")
    m.add_argument("--midi", metavar="WORDS", help="a word list (one per line: English, or [PHONEMES]); play it from a "
                   "MIDI keyboard.  The mod wheel sets the speed, pitch bend bends")
    m.add_argument("--midi-port", metavar="NAME", help="which MIDI input (part of its name; default the first keyboard)")
    m.add_argument("--midi-ports", action="store_true", help="list the MIDI inputs and stop")
    m.add_argument("--midi-file", metavar="MID", help="play this MIDI file instead of a keyboard (with -o to keep it)")
    m.add_argument("--gate", action="store_true", help="releasing the key cuts the word off (default: it finishes)")
    m.add_argument("--hold", action="store_true", help="stay on the word's last vowel until the key is let go, then finish it")
    m.add_argument("--mod-range", default="4,14", metavar="LO,HI", help="the rate the mod wheel spans (default 4,14)")
    m.add_argument("--bend-range", type=float, default=2.0, metavar="SEMITONES", help="pitch bend's reach (default 2)")
    a = ap.parse_args(argv)
    if a.midi_ports or a.midi:
        return _midi_main(a, ap)
    if a.script:
        from . import listen
        print(listen.script_text())
        return 0
    if a.calibrate or a.mimic or a.mask:
        return _listen_main(a, ap)
    text = " ".join(a.text) if a.text else sys.stdin.read()
    for name, val, lo, hi in (("--rate", a.rate, 0, 15), ("--dur", a.dur, 0, 3), ("--intonation", a.intonation, 0, 36), ("--word-gap", a.word_gap, 0, 4),
                              ("--pitch", a.pitch, 30, 2000), ("--lowpass", a.lowpass, 0, 20000), ("--bass", a.bass, 0, 24), ("--tone", 228 if a.tone is None else a.tone, 0, 255)):
        if not lo <= val <= hi:
            ap.error("%s must be %g..%g (got %g)" % (name, lo, hi, val))
    v = Voice(out_rate=a.out_rate, pitch=a.pitch, rate=a.rate, dur=a.dur, strict_ar=a.strict, intonation=a.intonation,
              lowpass=a.lowpass, tone=a.tone, bass=a.bass, word_gap=a.word_gap)
    if a.show:
        print(text if a.phonemes else v.phonemes(text))
        return 0
    try:
        if a.out:
            secs = v.save_wav(a.out, text, phonemes=a.phonemes)
            print("%s: %.2f s at %d Hz" % (a.out, secs, a.out_rate))
        else:
            v.play(text, phonemes=a.phonemes)
    except SC02Error as e:
        print("sc02py: %s" % e, file=sys.stderr)
        return 1
    return 0


def _midi_main(a, ap):
    from . import midi
    try:
        if a.midi_ports:
            print("\n".join(midi.list_ports()) or "(no MIDI inputs)")
            return 0
        if a.hold and a.gate:
            ap.error("--hold and --gate both say what letting go of a key does: choose one")
        try:
            lo, hi = (int(x) for x in a.mod_range.split(","))
        except ValueError:
            ap.error("--mod-range is two numbers, LO,HI (e.g. 4,14)")
        if not (0 <= lo <= 15 and 0 <= hi <= 15):
            ap.error("--mod-range values must be 0..15")
        p = midi.WordPlayer(midi.load_words(a.midi), out_rate=48000, rate_range=(lo, hi), gate=a.gate,
                            bend_range=a.bend_range, tone=a.tone, bass=a.bass, lowpass=a.lowpass, start_rate=a.rate, hold=a.hold)
        if a.midi_file:
            out = midi.render_midi_file(p, a.midi_file)
        else:
            out = midi.run_live(p, port=a.midi_port, wav=a.out, show=True)
        if out is not None and (a.out or a.midi_file):
            pcm = array.array("h", (int(max(-1.0, min(1.0, v)) * 32767) for v in out))
            if a.out:
                write_wav(a.out, pcm, 48000)
                print("%s: %.2f s at 48000 Hz" % (a.out, len(pcm) / 48000.0))
            else:
                play(pcm, 48000)
    except (SC02Error, OSError) as e:
        print("sc02py: %s" % e, file=sys.stderr)
        return 1
    return 0


def _profile_hint():
    try:
        from . import listen
        return listen.default_profile_path()
    except ImportError:
        return "~/.config/sc02py/voice.json"


def _listen_main(a, ap):
    try:
        from . import listen
    except ImportError as e:
        print("sc02py: listening needs numpy (./setup.sh installs it, or pip install numpy): %s" % e, file=sys.stderr)
        return 1
    path = a.profile or listen.default_profile_path()
    try:
        if a.calibrate:
            prof = listen.calibrate_from_wav(a.from_wav) if a.from_wav else listen.calibrate_live()
            listen.save_profile(prof, path)
            print("Saved your voice to %s (your normal pitch: %.0f Hz)." % (path, prof["f0"]))
            return 0
        if not 0 <= a.follow_scale <= 4:
            ap.error("--follow-scale must be 0..4")
        prof = listen.load_profile(path)
        if a.mask:
            kw = dict(pitch=a.pitch, follow=a.follow, scale=a.follow_scale, tone=a.tone, bass=a.bass, lowpass=a.lowpass)
            if a.mask is True:
                dev = int(a.device) if a.device and a.device.isdigit() else a.device
                listen.mask_live(prof, device=dev, **kw)
                return 0
            y = listen.mask_wav(a.mask, prof, **kw)
            pcm = array.array("h", (listen.np.clip(y, -1, 1) * 32767).astype("int16").tobytes())
            if a.out:
                write_wav(a.out, pcm, 48000)
                print("%s: %.2f s at 48000 Hz" % (a.out, len(pcm) / 48000.0))
            else:
                play(pcm, 48000)
            return 0
        ph, _ = listen.mimic_wav(a.mimic, prof, rate=a.rate, follow=a.follow, scale=a.follow_scale)
        v = Voice(out_rate=a.out_rate, pitch=a.pitch, rate=a.rate, dur=a.dur, strict_ar=a.strict, lowpass=a.lowpass,
                  tone=a.tone, bass=a.bass)
        if a.show:
            print(ph)
        elif a.out:
            print("%s: %.2f s at %d Hz" % (a.out, v.save_wav(a.out, ph, phonemes=True), a.out_rate))
        else:
            v.play(ph, phonemes=True)
    except (listen.ListenError, SC02Error, OSError, EOFError) as e:
        print("sc02py: %s" % e, file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        print("\nsc02py: stopped", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(_main())
