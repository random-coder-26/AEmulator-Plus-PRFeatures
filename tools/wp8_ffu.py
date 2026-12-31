"""Extract a single-store full WP8 FFU to a new sparse raw disk."""
import argparse
import hashlib
import os
import re
import struct
import subprocess
from pathlib import Path


def layout(f):
    """Verify an open FFU and leave it positioned at the payload."""
    def read(fmt):
        return struct.unpack('<'+fmt, f.read(struct.calcsize('<'+fmt)))

    def align():
        f.seek((-f.tell()) % chunk, 1)

    size, magic, kb, algorithm, catalog, hashes = read('I12s4I')
    if magic != b'SignedImage ' or size != 32 or kb != 128:
        raise ValueError('Expected WP8 SignedImage with 128 KiB chunks')
    chunk = kb * 1024
    if algorithm != 0x800c or catalog > chunk or hashes > (16 << 20) or hashes % 32:
        raise ValueError('Unsupported FFU hash table')
    f.seek(catalog, 1)
    table = f.read(hashes)
    align()
    # Verify the image before creating the destination. The hash table
    # detects corruption but does not authenticate the signing catalog.
    start = f.tell()
    for i in range(0, hashes, 32):
        data = f.read(chunk)
        if len(data) != chunk or hashlib.sha256(data).digest() != table[i:i+32]:
            raise ValueError(f'Corrupt FFU chunk {i // 32}')
    if f.read(1):
        raise ValueError('Unexpected trailing data')
    f.seek(start)
    size, magic, length, unit = read('I12sII')
    if (size, magic, unit) != (24, b'ImageFlash  ', kb) or length > 16 << 20:
        raise ValueError('Unsupported image header')
    manifest = f.read(length)

    def field(name):
        return int(re.search(rb'(?mi)^'+name+rb'\s*=\s*(\d+)', manifest)[1])

    disk = field(b'MinSectorCount') * field(b'SectorSize')
    align()
    update, major, minor, full, rev, platform, block, count, length, _, validation = read('I4H192s5I')
    if (update, major, full, block) != (0, 1, 2, chunk) or not 0 < disk <= 128 << 30 or disk % block:
        raise ValueError('Unsupported store')
    f.seek(24 + validation, 1)
    end = f.tell() + length
    if count > 524288 or length > (16 << 20):
        raise ValueError('Store too large')
    plan = []
    for _ in range(count):
        n, blocks = read('II')
        if not 0 < n <= 256 or blocks != 1:
            raise ValueError('Unsupported write descriptor')
        destinations = []
        for _ in range(n):
            method, index = read('II')
            offset = index * block if method == 0 else disk - (index + 1) * block
            if method not in (0, 2) or not 0 <= offset <= disk - block:
                raise ValueError('Invalid disk location')
            destinations.append(offset)
        plan.append(destinations)
    if f.tell() != end:
        raise ValueError('Descriptor length mismatch')
    align()
    if f.tell() + count * block != os.fstat(f.fileno()).st_size:
        raise ValueError('Payload length mismatch')
    print(platform.rstrip(bytes(1)), disk, count)
    return disk, block, plan, f.tell()


def extract(source, target):
    with open(source, 'rb') as f:
        disk, block, plan, _ = layout(f)
        with open(target, 'x+b') as out:
            try:
                if os.name == 'nt':
                    subprocess.run(['fsutil', 'sparse', 'setflag', target], check=True)
                out.truncate(disk)
                for destinations in plan:
                    data = f.read(block)
                    if len(data) != block:
                        raise EOFError()
                    for offset in destinations:
                        out.seek(offset)
                        out.write(data)
                for pos in (512, disk - 512):
                    out.seek(pos)
                    if out.read(8) != b'EFI PART':
                        raise ValueError('Missing GPT')
            except BaseException:
                out.close()
                Path(target).unlink()
                raise


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('ffu')
    parser.add_argument('raw')
    args = parser.parse_args()
    extract(args.ffu, args.raw)
