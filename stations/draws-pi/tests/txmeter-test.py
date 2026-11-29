#!/usr/bin/python3 -I
"""Tests of draws-txmeter, the read-only TX meter helper, with no Pi and no radio.

    TMPDIR=<scratch> python3 -I -B tests/txmeter-test.py

Against tests/fake-rigctld-meter.py, which logs the bytes Hamlib 4.6.2's raw send would put on
the serial port. The only frames that ever reach the wire are 00 00 00 00 F7 and 00 00 00 00 BD.
0xBE, 0xBB, 0xBC and every other opcode are refused in code before anything is sent, and the fake
rigctld sees no line at all. Unkeyed, F7's PTT bit gives BD a one-byte read; keyed, a two-byte
read, decoded as raw nibbles and in both sources' layouts. rigctld's two reply forms (hex, and
text that stops at 0x00), a short reply, an RPRT error and a silent rigctld are handled.
"""

import importlib.machinery
import importlib.util
import json
import os
import socket
import subprocess
import sys
import tempfile
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
METER = os.path.join(os.path.dirname(HERE), "bin", "draws-txmeter")
FAKE = os.path.join(HERE, "fake-rigctld-meter.py")


def load_meter(port):
    os.environ["DRAWS_RIGCTLD_PORT"] = str(port)
    loader = importlib.machinery.SourceFileLoader("draws_txmeter", METER)
    spec = importlib.util.spec_from_loader("draws_txmeter", loader)
    mod = importlib.util.module_from_spec(spec)
    loader.exec_module(mod)
    return mod


class TxMeter(unittest.TestCase):
    def setUp(self):
        self.d = tempfile.mkdtemp(prefix="txmeter.")
        self.rigs = []

    def tearDown(self):
        for p in self.rigs:
            p.kill()
            p.wait()
        for n in os.listdir(self.d):
            os.unlink(os.path.join(self.d, n))
        os.rmdir(self.d)

    def rig(self, **env):
        n = len(self.rigs)
        portfile, log = os.path.join(self.d, f"rig{n}.port"), os.path.join(self.d, f"rig{n}.log")
        self.rigs.append(subprocess.Popen([sys.executable, "-I", "-B", FAKE, portfile, log],
                                          env=dict(os.environ, **env)))
        for _ in range(100):
            if os.path.exists(portfile):
                break
            time.sleep(0.05)
        with open(portfile) as f:
            return f.read().strip(), log

    def sent(self, log):
        if not os.path.exists(log):
            return []
        with open(log) as f:
            return f.read().splitlines()

    def wire(self, log):
        return [s[5:] for s in self.sent(log) if s.startswith("WIRE ")]

    def run_meter(self, port, *args, dry=False):
        env = dict(os.environ, DRAWS_RIGCTLD_PORT=str(port), DRAWS_DRY_RUN="1" if dry else "0")
        p = subprocess.run([sys.executable, "-I", "-B", METER, "-i", "0.2", *args], env=env,
                           capture_output=True, text=True, timeout=30)
        recs = [json.loads(s) for s in p.stdout.splitlines() if s.startswith("{")]
        return p.returncode, recs, p.stdout, p.stderr

    # --- the guard -------------------------------------------------------------------------

    def assert_refused_unsent(self, opcode=None, frm=None):
        port, log = self.rig()
        m = load_meter(port)
        rig = m.Rigctld()
        try:
            with self.assertRaises(m.Refused):
                if opcode is not None:
                    rig.send_frame(m.frame(opcode), 1)
                else:
                    rig.send_frame(frm, 1)
        finally:
            rig.close()
        time.sleep(0.2)
        self.assertEqual(self.sent(log), [], "a refused frame reached rigctld")

    def test_factory_reset_BE_is_refused_unsent(self):
        self.assert_refused_unsent(opcode=0xBE)

    def test_eeprom_read_BB_is_refused_unsent(self):
        self.assert_refused_unsent(opcode=0xBB)

    def test_eeprom_write_BC_is_refused_unsent(self):
        self.assert_refused_unsent(opcode=0xBC)

    def test_every_other_opcode_is_refused(self):
        m = load_meter(1)
        for op in range(256):
            if op in (0xF7, 0xBD):
                self.assertEqual(m.frame(op), bytes((0, 0, 0, 0, op)))
                continue
            with self.subTest(op=hex(op)):
                with self.assertRaises(m.Refused):
                    m.frame(op)
                with self.assertRaises(m.Refused):
                    m.command_line(bytes((0, 0, 0, 0, op)), 1)

    def test_BE_anywhere_in_a_frame_is_refused_unsent(self):
        for frm in (bytes((0xBE, 0, 0, 0, 0xBD)), bytes((0, 0, 0xBE, 0, 0xF7)),
                    bytes((0, 0, 0, 0, 0xBE))):
            with self.subTest(frm=frm.hex(" ")):
                self.assert_refused_unsent(frm=frm)

    def test_a_meter_opcode_with_other_parameters_is_refused(self):
        m = load_meter(1)
        for frm in (bytes((1, 0, 0, 0, 0xBD)), bytes((0, 0, 0, 0xFF, 0xF7)),
                    bytes((0, 0, 0, 0, 0xBD, 0)), bytes((0, 0, 0, 0xBD))):
            with self.subTest(frm=frm.hex(" ")):
                with self.assertRaises(m.Refused):
                    m.check(frm)

    def test_F7_reply_count_is_one(self):
        m = load_meter(1)
        with self.assertRaises(m.Refused):
            m.command_line(m.frame(0xF7), 2)

    def test_one_write_to_rigctld_and_it_is_the_guarded_line(self):
        # Every byte to rigctld goes through command_line(), so through check().
        with open(METER) as f:
            src = f.read()
        self.assertEqual(src.count(".sendall("), 1)
        self.assertEqual(src.count(".send("), 0)
        self.assertIn("line = command_line(frm, nbytes)\n        self.sock.sendall(line.encode(\"ascii\"))", src)

    # --- what goes on the wire -------------------------------------------------------------

    def test_unkeyed_reads_F7_then_BD_one_byte(self):
        port, log = self.rig(FAKE_F7="ff", FAKE_BD="00")
        rc, recs, _, err = self.run_meter(port, "-n", "3")
        self.assertEqual(rc, 0, err)
        self.assertEqual(self.wire(log), ["00 00 00 00 f7", "00 00 00 00 bd"] * 3)
        self.assertEqual([s for s in self.sent(log) if not s.startswith("WIRE")],
                         ["+W \\0x00\\0x00\\0x00\\0x00\\0xF7\\ 1",
                          "+W \\0x00\\0x00\\0x00\\0x00\\0xBD\\ 1"] * 3)
        r = recs[0]
        self.assertEqual(r["f7"], {"hex": "ff", "po": 15, "hi_swr": True, "ptt_tx": False,
                                   "meters_valid": False, "split_bit": 1})
        self.assertEqual(r["bd"]["hex"], "00")
        self.assertEqual(r["bd"]["expect_bytes"], 1)
        self.assertNotIn("nibbles", r["bd"])
        self.assertTrue(r["ok"])

    def test_no_frame_overruns_hamlibs_parse(self):
        port, log = self.rig()
        self.run_meter(port, "-n", "1")
        self.assertNotIn("overrun", self.wire(log))
        # Without the trailing backslash, the parse would read past the argument's end.
        parse = _hamlib_parse()
        self.assertIsNone(parse("\\0x00\\0x00\\0x00\\0x00\\0xBD"))
        self.assertEqual(parse("\\0x00\\0x00\\0x00\\0x00\\0xBD\\"), bytes((0, 0, 0, 0, 0xBD)))

    def test_keyed_reads_two_bytes_and_prints_both_layouts(self):
        port, log = self.rig(FAKE_F7="05", FAKE_BD="83 21")
        rc, recs, _, err = self.run_meter(port, "-n", "1")
        self.assertEqual(rc, 0, err)
        self.assertEqual(self.sent(log)[2], "+W \\0x00\\0x00\\0x00\\0x00\\0xBD\\ 2")
        r = recs[0]
        self.assertEqual(r["f7"]["po"], 5)
        self.assertTrue(r["f7"]["ptt_tx"])
        self.assertTrue(r["f7"]["meters_valid"])
        self.assertFalse(r["f7"]["hi_swr"])
        b = r["bd"]
        self.assertEqual(b["hex"], "83 21")
        self.assertTrue(b["complete"])
        self.assertEqual(b["nibbles"], {"b0_hi": 8, "b0_lo": 3, "b1_hi": 2, "b1_lo": 1})
        self.assertEqual(b["ka7oei"], {"pwr": 8, "swr": 3, "mod": 2, "alc": 1})
        self.assertEqual(b["hamlib_ft897"], {"pwr": 8, "alc": 3, "swr": 2, "mod": 1})

    def test_keyed_text_reply_below_0x80(self):
        # Every byte under 0x80: rigctld writes the bytes as text.
        port, _ = self.rig(FAKE_F7="05", FAKE_BD="52 13")
        rc, recs, _, err = self.run_meter(port, "-n", "1")
        self.assertEqual(rc, 0, err)
        self.assertEqual(recs[0]["bd"]["hex"], "52 13")
        self.assertTrue(recs[0]["bd"]["complete"])

    def test_keyed_text_reply_cut_at_zero(self):
        # 0x52 0x00: rigctld's %s stops at the 0x00; that is recovered.
        port, _ = self.rig(FAKE_F7="05", FAKE_BD="52 00")
        rc, recs, _, err = self.run_meter(port, "-n", "1")
        self.assertEqual(rc, 0, err)
        self.assertEqual(recs[0]["bd"]["hex"], "52 00")
        self.assertTrue(recs[0]["bd"]["complete"])
        # 0x00 0x13: the second byte is lost in rigctld's text form; the record says so.
        port, _ = self.rig(FAKE_F7="05", FAKE_BD="00 13")
        rc, recs, _, err = self.run_meter(port, "-n", "1")
        self.assertEqual(recs[0]["bd"]["hex"], "00")
        self.assertFalse(recs[0]["bd"]["complete"])
        self.assertNotIn("nibbles", recs[0]["bd"])

    def test_keyed_F7_zero_is_read_from_text_form(self):
        # F7 0x00: PTT on, PO 0. rigctld writes it as an empty text reply.
        port, _ = self.rig(FAKE_F7="00", FAKE_BD="00 00")
        rc, recs, _, err = self.run_meter(port, "-n", "1")
        self.assertEqual(rc, 0, err)
        self.assertEqual(recs[0]["f7"]["hex"], "00")
        self.assertTrue(recs[0]["f7"]["ptt_tx"])
        self.assertEqual(recs[0]["bd"]["expect_bytes"], 2)

    def test_bd_off_sends_only_F7(self):
        port, log = self.rig()
        rc, recs, _, err = self.run_meter(port, "-n", "2", "--bd", "off")
        self.assertEqual(rc, 0, err)
        self.assertEqual(self.wire(log), ["00 00 00 00 f7"] * 2)
        self.assertNotIn("bd", recs[0])

    def test_bd_probe_waits_for_one_byte_even_keyed(self):
        port, log = self.rig(FAKE_F7="05", FAKE_BD="83 21")
        rc, recs, _, err = self.run_meter(port, "-n", "1", "--bd", "1")
        self.assertEqual(rc, 0, err)
        self.assertEqual(recs[0]["bd"]["expect_bytes"], 1)
        self.assertEqual(recs[0]["bd"]["hex"], "83")

    # --- no reply, errors -------------------------------------------------------------------

    def test_no_bd_reply(self):
        port, _ = self.rig(FAKE_F7="ff", FAKE_BD="")
        rc, recs, _, err = self.run_meter(port, "-n", "2")
        self.assertEqual(rc, 3, err)
        self.assertIsNone(recs[0]["bd"]["hex"])
        self.assertFalse(recs[0]["ok"])
        self.assertEqual(len(recs), 2)

    def test_no_f7_reply_skips_bd(self):
        port, log = self.rig(FAKE_F7="", FAKE_BD="00")
        rc, recs, _, err = self.run_meter(port, "-n", "1")
        self.assertEqual(rc, 3, err)
        self.assertEqual(self.wire(log), ["00 00 00 00 f7"])
        self.assertFalse(recs[0]["bd"]["sent"])

    def test_short_keyed_reply_is_no_reply(self):
        # One byte when two were asked for: Hamlib's read times out and drops it.
        port, _ = self.rig(FAKE_F7="05", FAKE_BD="83")
        rc, recs, _, _ = self.run_meter(port, "-n", "1")
        self.assertEqual(rc, 3)
        self.assertIsNone(recs[0]["bd"]["hex"])

    def test_rprt_error_exits_1(self):
        port, _ = self.rig(FAKE_RPRT="-5")
        rc, _, _, err = self.run_meter(port, "-n", "3")
        self.assertEqual(rc, 1)
        self.assertIn("RPRT -5", err)

    def test_silent_rigctld_times_out(self):
        port, _ = self.rig(FAKE_SILENT="1")
        rc, _, _, err = self.run_meter(port, "-n", "1")
        self.assertEqual(rc, 1)
        self.assertIn("rigctld", err)

    def test_rigctld_not_running(self):
        rc, _, _, err = self.run_meter(1, "-n", "1")
        self.assertEqual(rc, 1)
        self.assertIn("rigctld is not answering", err)

    def test_dry_run_connects_to_nothing(self):
        rc, _, out, err = self.run_meter(1, "-n", "1", dry=True)
        self.assertEqual(rc, 0, err)
        self.assertEqual(out.splitlines(), [
            "DRY: rigctld 127.0.0.1:1 <- +W \\0x00\\0x00\\0x00\\0x00\\0xF7\\ 1",
            "DRY: rigctld 127.0.0.1:1 <- +W \\0x00\\0x00\\0x00\\0x00\\0xBD\\ 1",
            "DRY: rigctld 127.0.0.1:1 <- +W \\0x00\\0x00\\0x00\\0x00\\0xBD\\ 2"])

    def test_usage(self):
        for args in (["-n", "0"], ["-n", "601"], ["-n", "x"], ["-i", "0.1"], ["-i", "61"],
                     ["--bd", "2"], ["--bd"], ["--opcode", "be"], ["BE"]):
            with self.subTest(args=args):
                rc, _, _, err = self.run_meter(1, *args)
                self.assertEqual(rc, 2, err)
                self.assertIn("usage", err)


def _hamlib_parse():
    loader = importlib.machinery.SourceFileLoader("fake_rigctld_meter", FAKE)
    spec = importlib.util.spec_from_loader("fake_rigctld_meter", loader)
    mod = importlib.util.module_from_spec(spec)
    loader.exec_module(mod)
    return mod.hamlib_parse


if __name__ == "__main__":
    unittest.main(verbosity=2)
