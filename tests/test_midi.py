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
