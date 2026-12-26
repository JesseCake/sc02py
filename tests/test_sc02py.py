"""python -m unittest discover tests   (after pip install .)"""
import os
import tempfile
import unittest
import wave

import sc02py


class TestSc02py(unittest.TestCase):
    def test_text_to_phonemes(self):
        self.assertEqual(sc02py.text_to_phonemes("Hello", intonation=0), "HF.1 UH3.2 LF.1 O.2 OU.1 U.3 PA")
        self.assertEqual(sc02py.text_to_phonemes("Hello"),
                         "@semi=-1 HF.1 UH3.2 @semi=+2 LF.1 O.1 @semi=-2 OU.0 U.2 PA")   # the last word: longer

    def test_lowpass(self):
        bright = sc02py.Voice().say_phonemes("S.0 S.0 S.0 S.0", floats=True)        # hiss: mostly above the cutoff
        dull = sc02py.Voice(lowpass=2500).say_phonemes("S.0 S.0 S.0 S.0", floats=True)
        self.assertEqual(len(bright), len(dull))
        hf = lambda x: sum((x[i] - x[i - 1]) ** 2 for i in range(1, len(x)))
        self.assertLess(hf(dull), 0.3 * hf(bright))
        self.assertEqual(sc02py.Voice(lowpass=0).say("Hi"), sc02py.Voice().say("Hi"))

    def test_bass(self):
        plain = sc02py.Voice().say("Boom", floats=True)
        full = sc02py.Voice(bass=12).say("Boom", floats=True)
        self.assertEqual(len(plain), len(full))
        self.assertNotEqual(list(plain), list(full))
        self.assertEqual(sc02py.Voice(bass=0).say("Hi"), sc02py.Voice().say("Hi"))

    def test_markup(self):
        self.assertIn("R.2 I.0", sc02py.text_to_phonemes("It is *really* good."))        # emphasis: longer
        self.assertIn(" V OU T R AE1 K S PA", sc02py.text_to_phonemes("Say [V OU T R AE1 K S] please."))
        sc02py.Voice().say("[@pitch=80] Lower. *Really* lower.")                          # the sequencer takes it all

    def test_intonation(self):
        q = sc02py.text_to_phonemes("Are you going home?")
        self.assertEqual(q.rsplit("@semi=", 1)[1].split()[0], "+4")          # a yes/no question ends high
        w = sc02py.text_to_phonemes("Where are you going?")
        self.assertEqual(w.rsplit("@semi=", 1)[1].split()[0], "-2")          # a wh-question ends low
        self.assertIn("@semi=+8", sc02py.text_to_phonemes("Are you going home?", intonation=8))
        with self.assertRaises(ValueError):
            sc02py.text_to_phonemes("hi", intonation=40)
        v = sc02py.Voice()                       # intoned speech slows a little on the last word; flat speech doesn't
        flat = sc02py.Voice(intonation=0)
        a, b = len(v.say("Are you going home?")), len(flat.say("Are you going home?"))
        self.assertTrue(b < a < b * 1.15, (a, b))
        self.assertEqual(sc02py.text_to_phonemes("votrax", lookup={"votrax": "V OU T R AE1 K S"}, intonation=0), "V OU T R AE1 K S PA")
        self.assertIn("TH.1 R.2 E.0", sc02py.text_to_phonemes("3", intonation=0))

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


class TestSetTract(unittest.TestCase):
    def test_set_tract(self):
        c = sc02py.Chip(22050)
        c.set_tract("AH1")
        c.set_tract(0)
        with self.assertRaises(ValueError):
            c.set_tract("XX")


if __name__ == "__main__":
    unittest.main()
