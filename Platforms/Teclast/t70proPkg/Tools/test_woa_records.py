#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Read display and idle records without a device or registry library."""
import runpy
import struct
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace


TOOLS = Path(__file__).resolve().parent
records = runpy.run_path(str(TOOLS / "woa-records.py"))


class Hive:
    def __init__(self, **values):
        self.values = values

    def get_key(self, name):
        if name == r"\Select":
            values = {"Current": 2}
        else:
            assert name.startswith("\\ControlSet002\\Services\\")
            values = self.values
        return SimpleNamespace(iter_values=lambda trim_values: [
            SimpleNamespace(name=k, value=v) for k, v in values.items()])


def power(*sequences):
    data = bytearray(896)
    for n in sequences:
        pos = (n - 1) % 8 * 112
        struct.pack_into("<8I", data, pos, 1, n, 2, 1, 3, 1, 1, 29)
        struct.pack_into("<5I", data, pos + 32, 0, 255, 255, 0, 0)
        struct.pack_into("<3IQ", data, pos + 52, 2240, 1400, 8960, 0x1234567800)
        struct.pack_into("<4IQ", data, pos + 72, 2240, 1400, 8960, 22, 0x1234567800)
        struct.pack_into("<4I", data, pos + 96, 42, 3, 1, 2)
    return bytes(data)


class RecordTest(unittest.TestCase):
    def test_start(self):
        raw = bytearray(108)
        struct.pack_into("<6I", raw, 0, 1, 108, 8, 0xc01e0009, 255, 0)
        struct.pack_into("<4IQ", raw, 24, 2240, 1400, 8960, 22, 0x1234567800)
        struct.pack_into("<IIQQ4I", raw, 56, 1, 1, 0x1234567800, 12544000, 2240, 1400, 8960, 1)
        struct.pack_into("<I", raw, 104, 3)
        result = records["survey_display"](Hive(MtkDisplayStart=bytes(raw)))
        self.assertIn("starts=3 step=post-mismatch status=0xc01e0009", result[0])
        self.assertEqual(result[0].count("base=0x1234567800"), 2)
        self.assertIn("MtkDisplayPower absent", result)

    def test_ring(self):
        for seq in (range(7, 15), [0xfffffffe, 0xffffffff, 1, 2]):
            text = records["display_power"](power(*seq))
            lines = [line for line in text if " #" in line]
            self.assertEqual([int(line.split()[0][1:]) for line in lines], list(seq))
            self.assertIn("ready=1", lines[0])
            self.assertIn("restored=2", lines[-1])
            self.assertIn("base=0x1234567800", text[-1])

    def test_missing_and_malformed(self):
        self.assertEqual(records["survey_display"](Hive()), ["MtkDisplayStart absent", "MtkDisplayPower absent"])
        self.assertIn("invalid size", records["display_start"](b"\x01"))
        self.assertIn("unsupported", records["display_start"](bytes(108)))
        self.assertIn("invalid size", records["display_power"](bytes(112))[0])
        self.assertIn("invalid slot", records["display_power"](b"\x02" + power(1)[1:])[0])
        self.assertIn("no events", records["display_power"](bytes(896))[0])

    def test_idle(self):
        lines = records["idle_input"](Hive(DeepIdleBootFlags=2, DeepIdleCap=1, Unrelated=72))
        self.assertEqual(len(lines), 2)
        decoder = runpy.run_path(str(TOOLS.parents[3] / "Windows/MtkCpu/decode-idle-record.py"))
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "sample.txt"
            src.write_text("\n".join(lines))
            data = decoder["read_input"](src)
        self.assertEqual(data["guard"]["DeepIdleCap"], 1)
        self.assertEqual(data["DeepIdleBootFlags"], ["no-timer"])


if __name__ == "__main__":
    unittest.main()
