"""Run with python -B tools/test_display.py."""
from pathlib import Path
from check_primary import check_primary
import struct
import unittest
from live_display import decode, point, record


class DisplayTest(unittest.TestCase):
    def test_touch(self):
        self.assertEqual(point(320,320,640,640,384,640), (384,640))
        self.assertIsNone(point(120,320,640,640,384,640))
        self.assertEqual(point(900,-2,640,640,384,640,True), (767,0))
        self.assertEqual(record("D", 567,1220), "D05671220")
        with self.assertRaises(ValueError):
            record("U",0,1280)

    def test_setup_images(self):
        project = Path(__file__).resolve().parents[1]
        check_primary(project / "screen-70.png")
        with self.assertRaisesRegex(SystemExit, "emergency call.*get started"):
            check_primary(project / "oobe-69.png")
        with self.assertRaisesRegex(SystemExit, "welcome"):
            check_primary(project / "screen-69.png")

    def test_device_pixels(self):
        raw = struct.pack("<4sIII", b"WPFB", 2, 1, 3) + bytes.fromhex("11223300445566ff")
        number, image = decode(raw)
        self.assertEqual(number, 3)
        self.assertEqual(image.size, (2, 1))
        self.assertEqual(image.tobytes(), bytes.fromhex("332211665544"))
        for invalid in [raw[:-1], raw[:8], b"FAKE"+raw[4:], raw+b"x",
                        raw[:12]+bytes(4)+raw[16:]]:
            self.assertIsNone(decode(invalid))


if __name__ == "__main__":
    unittest.main()
