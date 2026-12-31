"""Require firmware shader compiler and a shell-side memory round trip."""
import re
import sys
from pathlib import Path
from check_modes import check_modes


def check_driver(path):
    check_modes(path)
    log = Path(path).read_text(errors="replace")
    for dll in ['qcdx9um8960', 'd3d10level9', 'qca2xxcompiler8960']:
        if not re.search(r'P252 mapped '+dll+r'\.dll at \w+ status=(0|40000003)\b',log,re.I):
            raise SystemExit('Missing firmware module '+dll)
    pos = 0
    for call in ['OpenAdapterFromDeviceName','CreateDevice','CreateAllocation2','Lock','Unlock']:
        match = re.compile(r'P252 T\d+ D3DKMT'+call+r'\[\w+\] \w+ -> 00000000').search(log,pos)
        if not match:
            raise SystemExit('Missing driver call '+call)
        pos = match.end()
    print('Firmware driver, compiler, graphics device and memory access passed')


if __name__ == '__main__':
    check_driver(sys.argv[1])
