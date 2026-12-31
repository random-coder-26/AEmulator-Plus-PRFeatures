"""Check the shell's mode discovery independently of frame presentation."""
import re
import sys
from pathlib import Path
from check_power import check_power


def check_modes(path):
    check_power(path)
    log = Path(path).read_text(errors='replace')
    pos = 0
    for call in ['RegisterSharedInputGlobal', 'D3DKMTEnumAdapters',
                 'NtUserDisplayConfigGetDeviceInfo', 'D3DKMTQueryAdapterInfo',
                 'NtUserEnumDisplayDevices', 'D3DKMTGetDisplayModeList',
                 'D3DKMTGetDisplayModeList']:
        result = '00000001' if call.startswith('Register') else '00000000'
        match = re.compile(r'P252 T\d+ '+call+r'\[\w+\] \w+ -> '+result).search(log,pos)
        if not match:
            raise SystemExit('Missing successful call '+call)
        pos = match.end()
    print('Shared input registration and DXGI mode enumeration passed')


if __name__ == '__main__':
    check_modes(sys.argv[1])
