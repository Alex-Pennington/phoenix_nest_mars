#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Radio-head mixer gate using scratch state and a simulated hardware boundary."""
import fcntl
import runpy
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch


HERE = Path(__file__).resolve().parents[1]


class GainTest(unittest.TestCase):
    def test_audio_units_wait_for_saved_gain_restore(self):
        units = HERE / "systemd"
        restore = (units / "draws-gain.service").read_text()
        self.assertIn("After=sound.target draws-ptt-safe.service", restore)
        self.assertIn("StateDirectory=draws-gain", restore)
        self.assertIn("ExecStart=/usr/local/bin/draws-audio-gain --restore capture", restore)
        self.assertIn("ExecStart=/usr/local/bin/draws-audio-gain --restore playback", restore)
        for name in ("draws-rtpsend", "draws-rxrec", "draws-txplay"):
            with self.subTest(unit=name):
                unit = (units / f"{name}.service").read_text()
                self.assertIn("Requires=draws-gain.service", unit)
                self.assertIn("After=draws-gain.service", unit)

    def test_gain_refuses_busy_or_uncertain_ptt_and_survives_restart(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            lock = root / "tx.lock"
            settings = {
                "DRAWS_PLAYBACK_MIXER_CARD": "FixtureCard",
                "DRAWS_PLAYBACK_MIXER_CONTROL": "Fixture,0",
                "PTT_GPIO_LEFT": "1",
                "PTT_GPIO_RIGHT": "2",
            }
            # Supply the real shared module at the same import seam as the installed copy.
            sys.path.insert(0, self.mixer_tools)
            try:
                kit = runpy.run_path(str(HERE / "bin/draws-audio-gain"))
                from audio_levels import Mixer
            finally:
                sys.path.pop(0)
            gain = kit["gain"]
            change = {"direction": "playback", "percent": 41}
            level = gain.__globals__["ptt_low"]
            with patch.dict(gain.__globals__, ptt_low=lambda pin: pin == "1"), \
                    patch.object(Mixer, "set_percent", return_value=(40,)) as apply:
                with lock.open("a") as held:
                    fcntl.flock(held, fcntl.LOCK_EX)
                    result = gain(change, settings, root, lock)
                    self.assertFalse(result["ok"])
                    self.assertIn("busy", result["reason"])
                result = gain(change, settings, root, lock)
                self.assertFalse(result["ok"])
                self.assertIn("PTT", result["reason"])
                apply.assert_not_called()
            self.assertIs(gain.__globals__["ptt_low"], level)
            with patch.dict(gain.__globals__, ptt_low=lambda pin: True), \
                    patch.object(Mixer, "set_percent", return_value=(40,)) as apply:
                self.assertEqual(gain(change, settings, root, lock), {"ok": True, "levels": (40,)})
                self.assertEqual(gain({"direction": "playback"}, settings, root, lock, restore=True),
                                 {"ok": True, "levels": (40,)})
                self.assertEqual([call.args for call in apply.call_args_list], [(41,), (41,)])


if __name__ == "__main__":
    GainTest.mixer_tools = sys.argv.pop(1)
    unittest.main()
