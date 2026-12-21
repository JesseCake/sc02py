"""The MIDI word player, driven directly (no MIDI hardware or mido needed)."""
import array
import os
import tempfile
import unittest

from sc02py import midi, phoneme_code


def chip_hz(p):
    r1, r2 = p.chip.read_reg(1), p.chip.read_reg(2)
    i = ((r2 >> 3) & 1) * 2048 + (r1 >> 3) * 64 + (r2 & 7)
    return 1e6 / (8 * (4096 - i))


def peak(samples):
    return max(abs(v) for v in samples) if len(samples) else 0.0


WORDS = ["[U.1 N.2 O.1]", "[D.2 O.1 S.1]", "hello"]


class TestMidi(unittest.TestCase):
    def test_load_words(self):
        fd, path = tempfile.mkstemp(suffix=".txt")
        with os.fdopen(fd, "w") as f:
            f.write("# numbers\n[U.1 N.2 O.1]\n\nhello\n")
        self.assertEqual(midi.load_words(path), ["[U.1 N.2 O.1]", "hello"])
        os.remove(path)

    def test_notes_step_through_words_at_their_pitch(self):
        p = midi.WordPlayer(WORDS, out_rate=22050)
        for note, hz in ((48, 130.8), (55, 196.0), (45, 110.0), (52, 164.8)):
            p.note_on(note, 100)
            p.render(1000)
            self.assertAlmostEqual(chip_hz(p), hz, delta=hz * 0.02)
        self.assertEqual([w for w, _ in p.log], WORDS + WORDS[:1])           # round and round

    def test_new_note_cuts_the_word(self):
        p = midi.WordPlayer(["[AH.0 AH.0 AH.0 AH.0 AH.0 AH.0]", "[E.0]"], out_rate=22050)
        p.note_on(48, 100)
        p.render(2000)
        p.note_on(50, 100)
        p.render(64)
        self.assertEqual(p.chip.read_reg(0) & 0x3F, phoneme_code("E"))       # E, at once
        self.assertEqual(p.seq.pending, 0)                                    # the rest of the AHs dropped

    def test_one_shot_and_gate(self):
        for gate, expect_quiet in ((False, False), (True, True)):
            p = midi.WordPlayer(["[AH.0 AH.0 AH.0 AH.0 AH.0 AH.0 AH.0 AH.0]"], out_rate=22050, gate=gate)
            p.note_on(48, 100)
            p.render(2000)
            p.note_off(48)
            p.render(2000)                                                    # the pause's fade
            self.assertEqual(peak(p.render(2000)) < 0.01, expect_quiet, "gate=%s" % gate)

    def test_back(self):
        p = midi.WordPlayer(WORDS, out_rate=22050)

        def play():
            p.note_on(48, 100)
            p.render(100)
            return p.log[-1][0]
        p.back()                                                              # nothing said yet: stays at the start
        self.assertEqual([play(), play()], WORDS[:2])
        p.back()
        self.assertEqual(play(), WORDS[1])                                    # again
        for _ in range(5):
            p.back()
        self.assertEqual(play(), WORDS[0])                                    # no further than the start
        self.assertEqual([play(), play(), play()], [WORDS[1], WORDS[2], WORDS[0]])
        p.back()
        p.back()
        self.assertEqual(play(), WORDS[2])                                    # back over the join

    def test_status_line(self):
        p = midi.WordPlayer(["one", "two", "[" + "AH.0 " * 40 + "]"], out_rate=22050)
        self.assertEqual(midi.status_line(p).split(), ["now:", "-", "next:", "one"])
        for _ in range(2):
            p.note_on(48, 100)
            p.render(100)
        for width in (20, 40, 80, 200):
            self.assertEqual(len(midi.status_line(p, width)), width - 1)      # never wraps, always covers the last one
        self.assertIn("now: two", midi.status_line(p))
        self.assertIn("next: [AH.0", midi.status_line(p))
        p.back()
        p.render(100)
        self.assertEqual(midi.status_line(p).split(), ["now:", "two", "next:", "two"])

    def test_hold(self):
        self.assertEqual(midi.split_hold("L.1 O.2 OU.1 U.3"), ("L.1 O.2 OU.1", "OU", "U.3"))
        self.assertEqual(midi.split_hold("S.0 T.2"), ("S.0 T.2", None, ""))
        p = midi.WordPlayer(["[S.1 E.0 T.2]"], out_rate=22050, hold=True)
        p.note_on(48, 100)
        for _ in range(3):                                                    # 3 s, far longer than the word
            p.render(22050)
            self.assertEqual(p.chip.read_reg(0) & 0x3F, phoneme_code("E"))
            self.assertGreater(peak(p.render(500)), 0.01)
        p.note_off(50)                                                        # some other key
        p.render(4000)
        self.assertEqual(p.chip.read_reg(0) & 0x3F, phoneme_code("E"))
        p.note_off(48)
        seen = set()
        for _ in range(60):
            p.render(220)
            seen.add(p.chip.read_reg(0) & 0x3F)
        self.assertIn(phoneme_code("T"), seen)                                # the ending is said
        p.render(5000)
        self.assertTrue(p.seq.idle())
        p.note_on(48, 100)                                                    # let go straight away: the whole word
        p.note_off(48)
        p.render(22050)
        self.assertTrue(p.seq.idle())

    def test_mod_wheel_and_bend(self):
        p = midi.WordPlayer(WORDS, out_rate=22050, rate_range=(4, 14))
        p.note_on(57, 127)
        p.render(500)
        self.assertEqual(p.chip.read_reg(3) & 15, 15)                         # full velocity: full amp
        for value, rate in ((0, 4), (64, 9), (127, 14)):
            p.control(1, value)
            p.render(100)
            self.assertEqual(p.chip.read_reg(2) >> 4, rate)
        p.pitchbend(8191)
        p.render(100)
        self.assertAlmostEqual(chip_hz(p), 246.9, delta=3)                    # A3 + 2 semitones

    def test_velocity(self):
        p = midi.WordPlayer(WORDS, out_rate=22050)
        p.note_on(48, 40)
        p.render(500)
        self.assertEqual(p.chip.read_reg(3) & 15, 5)
        p.note_on(48, 0)                                                      # note-on at 0 is a note-off
        self.assertEqual(len(p.log), 1)


if __name__ == "__main__":
    unittest.main()
