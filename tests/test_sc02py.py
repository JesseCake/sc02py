"""python -m unittest discover tests   (after pip install .)"""
import os
import tempfile
import unittest
import wave

import sc02py


class TestSc02py(unittest.TestCase):
    def test_text_to_phonemes(self):
        self.assertEqual(sc02py.text_to_phonemes("Hello"), "HF.1 UH3.2 LF.1 O.2 OU.1 U.3 PA")
        self.assertEqual(sc02py.text_to_phonemes("votrax", lookup={"votrax": "V OU T R AE1 K S"}), "V OU T R AE1 K S PA")
        self.assertIn("TH.1 R.2 E.0", sc02py.text_to_phonemes("3"))

    def test_duration_suffix(self):
        self.assertGreater(len(sc02py.Voice().say_phonemes("AH.0")), len(sc02py.Voice().say_phonemes("AH.3")))
        with self.assertRaises(sc02py.SC02Error):
            sc02py.Voice().say_phonemes("AH.4")

    def test_phoneme_names(self):
        self.assertEqual(len(sc02py.PHONEMES), 64)
        self.assertEqual(sc02py.phoneme_name(0), "PA")
        self.assertEqual(sc02py.phoneme_code("hf"), sc02py.PHONEMES.index("HF"))
        self.assertEqual(sc02py.phoneme_code("XX"), -1)

    def test_say_is_deterministic_and_not_silent(self):
        a = sc02py.Voice().say("Hello there.")
        b = sc02py.Voice().say("Hello there.")
        self.assertEqual(a, b)
        self.assertGreater(len(a), 22050 // 2)
        self.assertGreater(max(abs(x) for x in a), 1000)

    def test_bad_phoneme(self):
        with self.assertRaises(sc02py.SC02Error):
            sc02py.Voice().say_phonemes("HF XX")

    def test_long_text_drains_queue(self):
        pcm = sc02py.Voice().say("The quick brown fox jumps over the lazy dog. " * 8)
        self.assertGreater(len(pcm), 22050 * 15)

    def test_chip_ar(self):
        c = sc02py.Chip()
        c.power_on(3)
        c.write(0, (3 << 6) | sc02py.phoneme_code("AH"))
        n = 0
        while not c.request() and n < 100000:
            n += len(c.render_until_request(256))
        self.assertTrue(c.request())
        self.assertGreater(n, 0)

    def test_wav(self):
        fd, path = tempfile.mkstemp(suffix=".wav")
        os.close(fd)
        try:
            secs = sc02py.Voice(out_rate=16000).save_wav(path, "Hi.")
            with wave.open(path) as w:
                self.assertEqual((w.getframerate(), w.getsampwidth(), w.getnchannels()), (16000, 2, 1))
                self.assertAlmostEqual(w.getnframes() / 16000, secs)
        finally:
            os.unlink(path)


if __name__ == "__main__":
    unittest.main()
