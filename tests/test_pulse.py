"""Choosing between the sound server and the fallbacks (no sound is made)."""
import array
import os
import sys
import unittest
from unittest import mock

import sc02py
from sc02py import pulse


class TestPulse(unittest.TestCase):
    def test_no_server_is_unavailable(self):
        with mock.patch.dict(os.environ, {"PULSE_SERVER": "unix:/nonexistent/sc02py"}):
            with self.assertRaises(pulse.Unavailable):
                pulse.open_stream(22050)

    def test_play_prefers_the_sound_server(self):
        sd = mock.MagicMock()
        with mock.patch.object(pulse, "play") as p, mock.patch.dict(sys.modules, {"sounddevice": sd}):
            sc02py.play(array.array("h", [0] * 10), 22050)
        p.assert_called_once()
        sd.play.assert_not_called()

    def test_play_falls_back(self):
        """no server, no sounddevice: player programs, going on past one that fails"""
        ran = []

        def run(cmd, **kw):
            ran.append(cmd[0])
            return mock.Mock(returncode=0 if cmd[0] == "aplay" else 1)
        with mock.patch.object(pulse, "play", side_effect=pulse.Unavailable), \
                mock.patch.dict(sys.modules, {"sounddevice": None}), \
                mock.patch("shutil.which", return_value="/x"), mock.patch("subprocess.run", side_effect=run):
            sc02py.play(array.array("h", [0] * 10), 22050)
        self.assertEqual(ran, ["paplay", "pw-play", "aplay"])

    def test_other_errors_do_not_fall_back(self):
        """a server that is there but fails is reported, not worked round"""
        with mock.patch.object(pulse, "play", side_effect=sc02py.SC02Error("no such device")):
            with self.assertRaises(sc02py.SC02Error):
                sc02py.play(array.array("h", [0] * 10), 22050)


if __name__ == "__main__":
    unittest.main()
