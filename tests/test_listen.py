"""The listening side, with the chip as the speaker: calibrate on its own voice, then recognise it."""
import array
import os
import tempfile
import unittest

import sc02py

try:
    import numpy as np
    from sc02py import listen
except ImportError:                                  # numpy is optional
    listen = None


def chip_voice(parts, path):
    """render phoneme strings with a second of silence around each, to a WAV file"""
    v = sc02py.Voice(intonation=0)
    pcm = array.array("h", bytes(2 * 22050))
    for ph in parts:
        pcm += v.say_phonemes(ph, tail_s=0.0) + array.array("h", bytes(2 * 22050))
    sc02py.write_wav(path, pcm, 22050)


HOLD = {"S": "S", "SH": "SCH", "F": "F", "TH": "TH", "V": "V", "Z": "Z", "M": "M", "N": "N", "L": "L", "R": "R", "HH": "HF"}


@unittest.skipIf(listen is None, "needs numpy")
class TestListen(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.mkdtemp()
        parts = []
        for prompt, label, kind in listen.SCRIPT:
            if kind == "word":
                parts.append(sc02py.text_to_phonemes(prompt.split()[0], intonation=0))
            else:
                parts.append(" ".join([HOLD[label] + ".0"] * 8))
        cls.cal = os.path.join(cls.dir, "cal.wav")
        chip_voice(parts, cls.cal)
        cls.profile = listen.calibrate_from_wav(cls.cal)

    def test_profile(self):
        self.assertEqual(set(self.profile["exemplars"]), {l for _, l, _ in listen.SCRIPT})
        self.assertAlmostEqual(self.profile["f0"], 100, delta=8)            # the chip's default pitch

    def test_recognises_its_own_sounds(self):
        path = os.path.join(self.dir, "say.wav")
        chip_voice(["S.0 S.0 S.0 E.0 E.0 E.0 M.0 M.0 M.0"], path)
        _, segs = listen.mimic_wav(path, self.profile)
        heard = [l for l, s, e in segs if l != "SIL" and e - s >= 5]
        self.assertEqual(heard[:3], ["S", "IY", "M"])

    def test_relative_pitch(self):
        path = os.path.join(self.dir, "high.wav")
        chip_voice(["@pitch=126 AH.0 AH.0 AH.0 AH.0"], path)                 # 4 semitones over the calibrated 100 Hz
        ph, _ = listen.mimic_wav(path, self.profile)
        self.assertIn("@semi=+4", ph)
        ph, _ = listen.mimic_wav(path, self.profile, follow="off")
        self.assertNotIn("@semi", ph)

    def test_wrong_item_count(self):
        path = os.path.join(self.dir, "short.wav")
        chip_voice(["AH.0 AH.0"], path)
        with self.assertRaises(listen.ListenError):
            listen.calibrate_from_wav(path)

    def test_mask_offline(self):
        path = os.path.join(self.dir, "m.wav")
        chip_voice(["S.0 S.0 E.0 E.0 E.0 E.0 PA.0 PA.0 PA.0 PA.0 M.0 M.0 M.0"], path)
        y = listen.mask_wav(path, self.profile)
        self.assertGreater(float(np.abs(y).max()), 0.05)                    # it spoke
        self.assertLess(float(np.abs(y[:4800]).max()), 1e-3)                # and was silent while the input was


if __name__ == "__main__":
    unittest.main()
