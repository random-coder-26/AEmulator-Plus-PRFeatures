"""Read WP8 MainOS directly from a verified FFU or imported phone.raw."""
import argparse
import io
import struct
from pathlib import Path

from dissect.ntfs import NTFS
from dissect.util.stream import RangeStream
from wp8_ffu import layout


class Disk(io.RawIOBase):
    def __init__(self, file, info):
        self.file = file
        self.size, self.block, plan, payload = info
        # Updates to GPT blocks can appear more than once. Last write wins.
        self.index = {offset: payload + i * self.block
                      for i, offsets in enumerate(plan) for offset in offsets}
        self.pos = 0

    def tell(self):
        return self.pos

    def seek(self, offset, whence=0):
        pos = (0, self.pos, self.size)[whence] + offset
        if pos < 0:
            raise ValueError("negative disk offset")
        self.pos = pos
        return pos

    def read(self, size=-1):
        left = self.size - self.pos
        if size >= 0:
            left = min(left, size)
        data = bytearray()
        while left > 0:
            delta = self.pos % self.block
            count = min(left, self.block - delta)
            address = self.index.get(self.pos - delta)
            if address is None:
                data.extend(bytes(count))
            else:
                self.file.seek(address + delta)
                part = self.file.read(count)
                if len(part) != count:
                    raise EOFError("short FFU block")
                data.extend(part)
            self.pos += count
            left -= count
        return bytes(data)


def mainos(disk):
    disk.seek(512)
    header = disk.read(512)
    if header[:8] != b'EFI PART':
        raise ValueError("missing GPT")
    table, entries, stride = struct.unpack_from('<QII', header, 72)
    if entries > 4096 or stride != 128:
        raise ValueError("unsupported GPT")
    disk.seek(table * 512)
    for _ in range(entries):
        entry = disk.read(stride)
        if entry[56:].decode('utf-16le').rstrip('\0').lower() == 'mainos':
            first, last = struct.unpack_from('<QQ', entry, 32)
            return NTFS(RangeStream(disk, first * 512, (last + 1 - first) * 512))
    raise ValueError("missing MainOS")


class TrackedDisk:
    """Collect original sectors for an on-device sparse phone.raw test."""
    def __init__(self, disk):
        self.disk = disk
        self.blocks = set()

    def seek(self, *args):
        return self.disk.seek(*args)

    def tell(self):
        return self.disk.tell()

    def read(self, length):
        offset = self.tell()
        data = self.disk.read(length)
        self.blocks.update(range(offset // 16384, (offset + len(data) + 16383) // 16384))
        return data


def stage(source, dest):
    with source.open('rb') as file:
        source_disk = Disk(file, layout(file)) if source.suffix.lower() == '.ffu' else file
        disk = TrackedDisk(source_disk)
        nt = mainos(disk)
        # Include all GPT entries, the NTFS boot sector and complete MFT.
        disk.seek(0)
        disk.read(32768)
        nt.mft.get(0).open().read()
        dest.mkdir(parents=True, exist_ok=True)
        for name in ('ntdll.dll', 'smss.exe', 'c_1252.nls', 'c_437.nls', 'l_intl.nls',
                     'combase.dll', 'kernelbase.dll', 'rpcrt4.dll', 'sechost.dll', 'msvcrt.dll',
                     'mincoredload.dll', 'kernel32legacy.dll', 'minsrv.dll', 'conkbd.dll',
                     'locale.nls', 'wininit.exe', 'profapi.dll', 'csrss.exe', 'csrsrv.dll',
                     'basesrv.dll', 'bootprep.exe', 'apisetschema.dll', 'config/SYSTEM',
                     'config/SOFTWARE'):
            r = nt.mft.get('Windows/System32/' + name)
            if not 0 < r.size() <= 16 << 20:
                raise ValueError(name)
            data = r.open().read()
            if len(data) != r.size() or (name.endswith(('.dll', '.exe')) and data[:2] != b'MZ'):
                raise ValueError('invalid ' + name)
            print(name, len(data))

        seen = set()

        def profile(r):
            if r.segment in seen or r.is_reparse_point():
                return
            seen.add(r.segment)
            if r.is_dir():
                for item in r.iterdir():
                    profile(item.dereference())
            else:
                if r.size() > 16 << 20:
                    raise ValueError('profile file too large')
                r.open().read()

        for path in ('Users', 'Windows/System32/config/SystemProfile', 'Windows/ServiceProfiles'):
            profile(nt.mft.get(path))

        # Coalesce adjacent reads. The test uses dd to place these extents at
        # the same LBAs. No mount, loop device or full disk transfer required.
        runs = []
        for b in sorted(disk.blocks):
            if runs and b == runs[-1][0] + runs[-1][1]:
                runs[-1][1] += 1
            else:
                runs.append([b, 1])
        with (dest / 'blocks.bin').open('xb') as out:
            for first, count in runs:
                source_disk.seek(first * 16384)
                data = source_disk.read(count * 16384)
                if len(data) != count * 16384:
                    raise EOFError('disk extent')
                out.write(data)
        with (dest / 'blocks.txt').open('x') as manifest:
            for first, count in runs:
                print(first, count, file=manifest)
        print(len(disk.blocks) * 16384, 'bytes in', len(runs), 'extents')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source', type=Path)
    parser.add_argument('dest', type=Path)
    args = parser.parse_args()
    stage(args.source, args.dest)



