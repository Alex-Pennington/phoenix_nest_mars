#!/usr/bin/env python3
"""Check the real ALSA config parser with no audio device open."""
import ctypes as c
from pathlib import Path
import tempfile
import unittest

TEMPLATE = Path(__file__).resolve().parents[1] / "alsa" / "asound.conf"
OVERRIDES = "/etc/draws-station/audio-endpoints.conf"

alsa = c.CDLL("libasound.so.2")
P = c.c_void_p
alsa.snd_config_update_r.argtypes = [c.POINTER(P), c.POINTER(P), c.c_char_p]
alsa.snd_config_update_free.argtypes = [P]
alsa.snd_config_search_hooks.argtypes = [P, c.c_char_p, c.POINTER(P)]
alsa.snd_config_get_string.argtypes = [P, c.POINTER(c.c_char_p)]
alsa.snd_config_get_integer.argtypes = [P, c.POINTER(c.c_long)]
alsa.snd_config_delete.argtypes = [P]


class AudioSetup(unittest.TestCase):
    def check_config(self, config, capture, playback):
        root, update = P(), P()
        self.assertGreaterEqual(alsa.snd_config_update_r(c.byref(root), c.byref(update),
                                                        bytes(config)), 0)
        self.addCleanup(alsa.snd_config_update_free, update)
        self.addCleanup(alsa.snd_config_delete, root)
        for direction, expected in (("capture", capture), ("playback", playback)):
            card_node, device_node = P(), P()
            prefix = f"pcm.draws_{direction}_hw".encode()
            self.assertEqual(alsa.snd_config_search_hooks(root, prefix + b".card", c.byref(card_node)), 0)
            self.assertEqual(alsa.snd_config_search_hooks(root, prefix + b".device", c.byref(device_node)), 0)
            card, device = c.c_char_p(), c.c_long()
            self.assertEqual(alsa.snd_config_get_string(card_node, c.byref(card)), 0)
            self.assertEqual(alsa.snd_config_get_integer(device_node, c.byref(device)), 0)
            self.assertEqual((card.value.decode(), device.value), expected)

    def test_optional_capture_override_keeps_default_playback(self):
        with tempfile.TemporaryDirectory() as scratch:
            config = Path(scratch) / "asound.conf"
            override = Path(scratch) / "audio-endpoints.conf"
            template = TEMPLATE.read_text()
            default_card = next(line.split()[1] for line in template.splitlines()
                                if line.strip().startswith("card "))
            config.write_text(template.replace(OVERRIDES, str(override)))
            self.check_config(config, (default_card, 0), (default_card, 0))
            override.write_text("pcm.!draws_capture_hw { type hw card CaptureFixture device 2 }\n")
            self.check_config(config, ("CaptureFixture", 2), (default_card, 0))


if __name__ == "__main__":
    unittest.main()
