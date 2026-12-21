"""Play a list of words from a MIDI keyboard: each note says the next word, at the note's pitch.

    note on        the next word in the list (round and round), at that note's pitch, as loud as the velocity
    note off       nothing (the word finishes) or, with gate=True, silence at once; with hold=True, the word stays on
                   its last vowel until the key is let go, then finishes
    a new note     cuts the word that is playing and starts the next one at once
    mod wheel      (CC 1) the speaking rate, live, mid-word: 0..127 across rate_range (default 4..14)
    pitch bend     up to bend_range semitones (default 2), live

Words are English ("hello") or phonemes in brackets ("[U.1 N.2 O.1]"), one per entry; English words are said without
intonation, since the notes are the tune.  Needs mido and python-rtmidi for live MIDI (pip install ".[midi]"), and
PulseAudio, PipeWire or sounddevice for sound.
"""
import array
import collections
import math
import os
import select
import shutil
import sys

from . import Chip, Sequencer, SC02Error, text_to_phonemes


def load_words(path):
    """a word list: one entry per line; blank lines and lines starting with # are skipped"""
    words = []
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if line and not line.startswith("#"):
                words.append(line)
    if not words:
        raise SC02Error("%s: no words in it (one per line)" % path)
    return words


_VOWELS = set("E E1 Y AY IE I A AI EH EH1 AE AE1 AH AH1 AW O OU OO IU IU1 U U1 UH UH1 UH2 UH3 ER :A :OH :U :UH E2".split())


def split_hold(ph):
    """Where a word is held: its last run of vowels, at the longest of them (the first, if equal), so a diphthong's
    glide comes on release.  -> (phonemes up to and including that vowel, the vowel's name, the phonemes after it); the
    name is None if there is no vowel."""
    toks = ph.split()
    names = [t.split(".")[0].upper() for t in toks]
    end = max((i for i, n in enumerate(names) if n in _VOWELS), default=None)
    if end is None:
        return ph, None, ""
    start = end
    while start and names[start - 1] in _VOWELS:
        start -= 1
    at = min(range(start, end + 1), key=lambda i: toks[i].partition(".")[2] or "2")
    return " ".join(toks[:at + 1]), names[at], " ".join(toks[at + 1:])


class WordPlayer:
    """The engine.  note_on/note_off/control/pitchbend may be called from any thread (they only queue the event);
    render(n) applies the events and returns n float samples, so call it from the audio thread."""

    def __init__(self, words, out_rate=48000, rate_range=(4, 14), gate=False, bend_range=2.0, velocity=True,
                 tone=None, bass=0, lowpass=0, start_rate=10, hold=False):
        self.chip = Chip(out_rate)
        self.chip.set_bass(bass)
        self.chip.set_lowpass(lowpass)
        self.seq = Sequencer(self.chip)
        self.ph = [text_to_phonemes(w, intonation=0, word_gap=0, comma_gap=0, sentence_gap=0) for w in words]
        self.hold = hold
        self.held = None                   # with hold: the vowel to stay on, while its key is down
        self.after = ""                    # and the rest of the word, for when it is let go
        self.words = list(words)
        self.out_rate, self.rate_range, self.gate = out_rate, rate_range, gate
        self.bend_range, self.velocity = bend_range, velocity
        self.events = collections.deque()
        self.idx = 0                       # words started, less any taken back: the next word is this, round and round
        self.note = None
        self.rate = start_rate
        self.bend = 0.0
        self.pending = ""                  # the part of a long entry not yet queued
        settings = "@rate=%d" % start_rate + ("" if tone is None else " @tone=%d" % tone)
        self.seq.say(settings)
        self.log = []                      # (word, note) as they are started, (next word, None) for a step back

    # ---- any thread
    def note_on(self, note, velocity=100):
        self.events.append(("on", note, velocity) if velocity > 0 else ("off", note, 0))

    def note_off(self, note):
        self.events.append(("off", note, 0))

    def control(self, cc, value):
        self.events.append(("cc", cc, value))

    def back(self):
        """step back a word: the next note says the last one again.  What is sounding carries on"""
        self.events.append(("back", 0, 0))

    def pitchbend(self, value):
        """value -8192..8191, as mido gives it"""
        self.events.append(("bend", value, 0))

    def handle(self, msg):
        """a mido message"""
        if msg.type == "note_on":
            self.note_on(msg.note, msg.velocity)
        elif msg.type == "note_off":
            self.note_off(msg.note)
        elif msg.type == "control_change":
            self.control(msg.control, msg.value)
        elif msg.type == "pitchwheel":
            self.pitchbend(msg.pitch)

    # ---- the audio thread
    def _start(self, note, velocity):
        hz = 440.0 * 2 ** ((note - 69) / 12.0)
        hz = min(2000.0, max(30.0, hz))                    # the chip's range: notes outside it play at its ends
        amp = max(1, min(15, round(15 * velocity / 127.0))) if self.velocity else 15
        word = self.idx % len(self.ph)
        self.idx += 1
        self.note = note
        self.chip.set_snap_pitch(True)                     # a new note jumps to its pitch, no glide
        self.seq.interrupt()
        bend = (" @semi=%+.2f" % self.bend) if self.bend else ""
        ph, self.held, self.after = split_hold(self.ph[word]) if self.hold else (self.ph[word], None, "")
        self.pending = "@pitch=%.2f%s @amp=%d @rate=%d %s" % (hz, bend, amp, self.rate, ph)
        self._feed()
        self.log.append((self.words[word], note))

    def _feed(self):
        if self.pending:
            _, self.pending = self.seq.say(self.pending)
        if self.held and not self.pending:                 # short slices, only just ahead, so letting go is quick
            while self.seq.pending < 2:
                self.seq.say(self.held + ".3")

    def _apply(self, ev):
        kind, a, b = ev
        if kind == "on":
            self._start(a, b)
        elif kind == "back":
            self.idx = max(0, self.idx - 1)                # not past the start
            self.log.append((self.words[self.idx % len(self.words)], None))
        elif kind == "off":
            if self.gate and a == self.note:
                self.pending = ""
                self.held = None
                self.seq.interrupt()
                self.note = None
            elif self.held and a == self.note:
                self.pending = (self.pending + " " + self.after).strip()
                self.held = None
        elif kind == "cc" and a == 1:
            lo, hi = self.rate_range
            self.rate = int(round(lo + (hi - lo) * b / 127.0))
            self.seq.say("@rate=%d" % self.rate)
            self.seq.apply_now()
        elif kind == "bend":
            self.bend = self.bend_range * a / 8192.0
            if self.note is not None:
                self.seq.say("@semi=%+.2f" % self.bend if abs(self.bend) >= 0.005 else "@semi=0")
                self.seq.apply_now()

    def render(self, n):
        while self.events:
            self._apply(self.events.popleft())
        self._feed()
        if not self.held:
            return self.seq.render(n, floats=True)
        out, step = array.array("f"), max(1, self.out_rate // 200)
        while len(out) < n:                                # the held vowel needs topping up every few ms
            self._feed()
            out += self.seq.render(min(step, n - len(out)), floats=True)
        return out


def render_midi_file(player, path):
    """a MIDI file through the player, offline: -> float samples (array('f'))"""
    try:
        import mido
    except ImportError as e:
        raise SC02Error("reading MIDI files needs mido (pip install '.[midi]'): %s" % e)
    out = array.array("f")
    blk = player.out_rate // 200                           # 5 ms
    t = 0.0
    for msg in mido.MidiFile(path):                        # messages with delta times in seconds
        t += msg.time
        while len(out) < int(t * player.out_rate):
            out += player.render(min(blk, int(t * player.out_rate) - len(out)))
        if not msg.is_meta:
            player.handle(msg)
    for _ in range(int(2.0 * player.out_rate / blk)):      # let the last word finish
        out += player.render(blk)
        if player.seq.idle() and not player.pending:
            break
    return out


def list_ports():
    try:
        import mido
        return mido.get_input_names()
    except ImportError as e:
        raise SC02Error("MIDI needs mido and python-rtmidi (pip install '.[midi]'): %s" % e)


def status_line(player, width=80):
    """the word playing (or last played) and the one the next note will say, on one line of exactly width - 1"""
    now = next((w for w, note in reversed(player.log) if note is not None), "-")
    room = max(1, (width - 20) // 2)
    now, coming = (w if len(w) <= room else w[:max(0, room - 3)] + "..."[:room]
                   for w in (now, player.words[player.idx % len(player.words)]))
    return ("  now: %-*s   next: %s" % (min(room, 24), now, coming))[:width - 1].ljust(width - 1)


class _Keys:
    """The computer's keyboard while playing: key presses, without waiting or needing Enter.  Does nothing if there is no
    terminal (or this is in the background)."""

    def __enter__(self):
        self.old = self.fd = self.win = None
        try:
            if not sys.stdin.isatty():
                return self
            if sys.platform == "win32":
                import msvcrt
                self.win = msvcrt
                return self
            import termios
            import tty
            fd = sys.stdin.fileno()
            if os.tcgetpgrp(fd) == os.getpgrp():
                self.old = termios.tcgetattr(fd)
                tty.setcbreak(fd)                          # Ctrl-C still works
                self.fd = fd
        except (AttributeError, ImportError, OSError, ValueError):
            pass
        return self

    @property
    def active(self):
        return self.fd is not None or self.win is not None

    def pressed(self):
        """the keys pressed since last asked, as a string"""
        if self.win:
            out = ""
            while self.win.kbhit():
                out += self.win.getwch()
            return out
        if self.fd is not None and select.select([self.fd], [], [], 0)[0]:
            data = os.read(self.fd, 64)
            if data:
                return data.decode(errors="replace")
            self.fd = None                                 # the terminal has gone
        return ""

    def __exit__(self, *exc):
        if self.old is not None:
            import termios
            try:
                termios.tcsetattr(sys.stdin.fileno(), termios.TCSADRAIN, self.old)
            except (termios.error, OSError, ValueError):
                pass


def run_live(player, port=None, wav=None, show=False):
    """MIDI in from `port` (part of a name; default the first that isn't a 'through' port) until Ctrl-C.  Sound to the
    speakers, or to a WAV file with wav=path."""
    import time
    try:
        import mido
    except ImportError as e:
        raise SC02Error("MIDI needs mido and python-rtmidi (pip install '.[midi]'): %s" % e)
    names = mido.get_input_names()
    if port:
        match = [n for n in names if port.lower() in n.lower()]
        if not match:
            raise SC02Error("no MIDI input matching %r; there are: %s" % (port, ", ".join(names) or "none"))
        name = match[0]
    else:
        real = [n for n in names if "through" not in n.lower()]
        if not real:
            raise SC02Error("no MIDI keyboard found (inputs: %s).  Plug one in, or name a port with --midi-port"
                            % (", ".join(names) or "none"))
        name = real[0]
    shown = [0]

    def on_msg(msg):
        player.handle(msg)

    keys = _Keys()
    in_place = show and sys.stdout.isatty()                # one line, rewritten; to a file or a pipe, a line per word
    line = [None]

    def tend():
        """between blocks of sound: the computer's keys, and showing the words"""
        for _ in range(keys.pressed().count(" ")):
            player.back()
        if in_place:
            if line[0] is None or shown[0] != len(player.log):
                shown[0] = len(player.log)
                new = status_line(player, max(20, shutil.get_terminal_size().columns))
                if new != line[0]:
                    line[0] = new
                    print("\r" + new, end="", flush=True)
        elif show:
            for w, nt in player.log[shown[0]:]:
                print("  back: next is %s" % w if nt is None else "  %s (note %d)" % (w, nt), flush=True)
            shown[0] = len(player.log)

    inport = mido.open_input(name, callback=on_msg)
    keys.__enter__()
    print("MIDI from %s: play notes to say the words.  %sCtrl-C stops."
          % (name, "Space goes back a word.  " if keys.active else ""), flush=True)
    try:
        if wav:
            out = array.array("f")
            blk = player.out_rate // 200
            t0 = time.monotonic()
            try:
                while True:                                    # render in step with the clock
                    due = int((time.monotonic() - t0) * player.out_rate)
                    while len(out) + blk <= due:
                        out += player.render(blk)
                    tend()
                    time.sleep(0.002)
            except KeyboardInterrupt:
                pass
            return out
        from . import pulse
        try:
            with pulse.open_stream(player.out_rate, latency=0.02) as out:
                try:
                    while True:                                # write blocks, so this keeps time with the speakers
                        out.write(bytes(player.render(player.out_rate // 200)))
                        tend()
                except KeyboardInterrupt:
                    return None
        except pulse.Unavailable:
            pass
        try:
            import sounddevice as sd
        except (ImportError, OSError) as e:
            raise SC02Error("playing needs PulseAudio or PipeWire, or sounddevice (./setup.sh installs it), "
                            "or use -o file.wav: %s" % e)
        import numpy as np
        errors = []

        def cb(outdata, frames, t, status):
            try:
                outdata[:, 0] = np.frombuffer(player.render(frames), np.float32)
            except Exception as e:
                errors.append(e)
                outdata[:] = 0
                raise sd.CallbackAbort

        with sd.OutputStream(samplerate=player.out_rate, blocksize=player.out_rate // 200, channels=1,
                             dtype="float32", latency="low", callback=cb):
            try:
                while not errors:
                    tend()
                    time.sleep(0.02)
            except KeyboardInterrupt:
                pass
        if errors:
            raise errors[0]
    finally:
        if line[0] is not None:
            print(flush=True)                              # leave the line, and start a fresh one
        keys.__exit__()
        inport.close()
