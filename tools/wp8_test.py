"""Run with python tools/wp8_test.py."""
import hashlib
import json
from pathlib import Path
import struct
import tempfile
import unittest
from unittest.mock import patch

from wp8_ffu import extract
from wp8_boot import events


def fixture():
    block = 131072
    manifest = b'SectorSize = 512\r\nMinSectorCount = 768\r\n'
    header = struct.pack('<I12sII', 24, b'ImageFlash  ', len(manifest), 128) + manifest
    desc = struct.pack('<6I', 2, 1, 0, 0, 2, 0) + struct.pack('<4I', 1, 1, 0, 0)
    store = struct.pack('<I4H192s5I', 0, 1, 0, 2, 0, b'test', block, 2, len(desc), 0, 0)
    first = bytearray(block)
    first[-512:-504] = b'EFI PART'
    second = bytearray(block)
    second[512:520] = b'EFI PART'
    chunks = [header.ljust(block, b'\0'), (store + bytes(24) + desc).ljust(block, b'\0'), first, second]
    table = b''.join(hashlib.sha256(chunk).digest() for chunk in chunks)
    signature = struct.pack('<I12s4I', 32, b'SignedImage ', 128, 0x800c, 0, len(table))
    return (signature + table).ljust(block, b'\0') + b''.join(chunks)


class TestPhone(unittest.TestCase):
    @patch('wp8_ffu.subprocess.run')
    def test_extract(self, _):
        with tempfile.TemporaryDirectory() as root:
            src, dst = Path(root)/'test.ffu', Path(root)/'disk.img'
            data = fixture()
            src.write_bytes(data)
            extract(src, dst)
            self.assertEqual(dst.stat().st_size, 393216)
            self.assertEqual(dst.read_bytes()[131072:262144], bytes(131072))
            with self.assertRaises(FileExistsError):
                extract(src, dst)
            dst.unlink()
            for broken in [data[:-1], data[:-1] + b'x']:
                src.write_bytes(broken)
                with self.assertRaises(ValueError):
                    extract(src, dst)
                self.assertFalse(dst.exists())

    def test_input(self):
        for x in (0, 32767, 32768, -1):
            batch = [[dict(type='abs', data=dict(axis='x', value=x))]]
            if 0 <= x <= 32767:
                self.assertEqual(list(events(json.dumps(batch))), batch)
            else:
                with self.assertRaises(ValueError):
                    list(events(json.dumps(batch)))
        with self.assertRaises(ValueError):
            list(events('[[{"type":"quit","data":{}}]]'))


if __name__ == '__main__':
    unittest.main()
