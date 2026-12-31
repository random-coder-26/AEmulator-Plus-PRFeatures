"""Require display discovery and graphics DLL mapping by MobileUI."""
from pathlib import Path
import re
import sys
from check_registrar import verify


def check_graphics(path):
    verify(path)
    log=Path(path).read_text(errors='replace')
    for pattern in [r'ALPC server port .*?\[CoreUI\]-PID\(252\)-TID\(',
                    r'P252 T0 NtUserEnumDisplaySettings\[1004\] \w+ -> 00000000',
                    r'P252 local thread open tid=\d+ access=100000',
                    r'P252 mapped d3d11\.dll at \w+ status=(0|40000003)\b',
                    r'P252 mapped dxgi\.dll at \w+ status=(0|40000003)\b',
                    r'P252 T\d+ NtUserEnumDisplaySettings\[1004\] \w+ -> 00000000']:
        if not re.search(pattern,log,re.I):
            raise SystemExit('Missing graphics startup milestone '+pattern)
    print('MobileUI port, display mode and D3D11/DXGI mapping passed')


if __name__ == '__main__':
    check_graphics(sys.argv[1])
