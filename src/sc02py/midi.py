"""Play a list of words from a MIDI keyboard: each note says the next word, at the note's pitch.

    note on        the next word in the list (round and round), at that note's pitch, as loud as the velocity
    note off       nothing (the word finishes) or, with gate=True, silence at once
    a new note     cuts the word that is playing and starts the next one at once
    mod wheel      (CC 1) the speaking rate, live, mid-word: 0..127 across rate_range (default 4..14)
    pitch bend     up to bend_range semitones (default 2), live

Words are English ("hello") or phonemes in brackets ("[U.1 N.2 O.1]"), one per entry; English words are said without
intonation, since the notes are the tune.  Needs mido and python-rtmidi for live MIDI (pip install ".[midi]"), and
sounddevice for sound.
"""
import collections
import math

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


class WordPlayer:
    """The engine.  note_on/note_off/control/pitchbend may be called from any thread (they only queue the event);
    render(n) applies the events and returns n float samples, so call it from the audio thread."""

    def __init__(self, words, out_rate=48000, rate_range=(4, 14), gate=False, bend_range=2.0, velocity=True,
                 tone=None, bass=0, lowpass=0, start_rate=10):
        self.chip = Chip(out_rate)
        self.chip.set_bass(bass)
        self.chip.set_lowpass(lowpass)
        self.seq = Sequencer(self.chip)
        self.ph = [text_to_phonemes(w, intonation=0, word_gap=0, comma_gap=0, sentence_gap=0) for w in words]
        self.words = list(words)
        self.out_rate, self.rate_range, self.gate = out_rate, rate_range, gate
        self.bend_range, self.velocity = bend_range, velocity
        self.events = collections.deque()
        self.idx = 0
        self.note = None
        self.rate = start_rate
        self.bend = 0.0
        self.pending = ""                  # the part of a long entry not yet queued
        settings = "@rate=%d" % start_rate + ("" if tone is None else " @tone=%d" % tone)
        self.seq.say(settings)
        self.log = []                      # (word, note) as they are started: for --show and tests

    # ---- any thread
    def note_on(self, note, velocity=100):
        self.events.append(("on", note, velocity) if velocity > 0 else ("off", note, 0))

    def note_off(self, note):
        self.events.append(("off", note, 0))

    def control(self, cc, value):
        self.events.append(("cc", cc, value))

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
        word = self.idx
        self.idx = (self.idx + 1) % len(self.ph)
        self.note = note
        self.chip.set_snap_pitch(True)                     # a new note jumps to its pitch, no glide
        self.seq.interrupt()
        bend = (" @semi=%+.2f" % self.bend) if self.bend else ""
        self.pending = "@pitch=%.2f%s @amp=%d @rate=%d %s" % (hz, bend, amp, self.rate, self.ph[word])
        self._feed()
        self.log.append((self.words[word], note))

    def _feed(self):
        if self.pending:
            _, self.pending = self.seq.say(self.pending)

    def _apply(self, ev):
        kind, a, b = ev
        if kind == "on":
            self._start(a, b)
        elif kind == "off":
            if self.gate and a == self.note:
                self.pending = ""
                self.seq.interrupt()
                self.note = None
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
        return self.seq.render(n, floats=True)


def render_midi_file(player, path):
    """a MIDI file through the player, offline: -> float samples (array('f'))"""
    import array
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


def run_live(player, port=None, wav=None, show=False):
    """MIDI in from `port` (part of a name; default the first that isn't a 'through' port) until Ctrl-C.  Sound to the
    speakers, or to a WAV file with wav=path."""
    import array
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

    inport = mido.open_input(name, callback=on_msg)
    print("MIDI from %s: play notes to say the words.  Ctrl-C stops." % name, flush=True)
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
                    if show:
                        for w, nt in player.log[shown[0]:]:
                            print("  %s (note %d)" % (w, nt), flush=True)
                        shown[0] = len(player.log)
                    time.sleep(0.002)
            except KeyboardInterrupt:
                pass
            return out
        try:
            import sounddevice as sd
        except (ImportError, OSError) as e:
            raise SC02Error("playing needs sounddevice (./setup.sh installs it), or use -o file.wav: %s" % e)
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
                    if show:
                        for w, nt in player.log[shown[0]:]:
                            print("  %s (note %d)" % (w, nt), flush=True)
                        shown[0] = len(player.log)
                    time.sleep(0.02)
            except KeyboardInterrupt:
                pass
        if errors:
            raise errors[0]
    finally:
        inport.close()
