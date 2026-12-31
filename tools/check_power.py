"""Require guest power service startup and a real shell RPC exchange."""
from pathlib import Path
import re
import sys
from check_graphics import check_graphics


def check_power(path):
    check_graphics(path)
    log=Path(path).read_text(errors='replace')
    for pid in re.findall(r'P(\d+) mapped powernotif\.dll at ',log,re.I):
        if not re.search(r'SCM status P'+pid+r' instance \w+ type 20 state 4 win32 0 ',log):
            continue
        if 'P'+pid+' battery state full on AC' not in log:
            continue
        requests=set()
        for port,kind,mid,src in re.findall(r'ALPC receive on (\\RPC Control\\LRPC-[\w-]+): type ([12]) id (\d+) len \d+ from P(\d+)',log):
            if kind=='1' and src=='252':
                requests.add((port,mid))
            if kind=='2' and src==pid and (port,mid) in requests:
                print('MobileUI received firmware power service reply from PID',pid)
                return
    raise SystemExit('Power service or RPC exchange missing')


if __name__ == '__main__':
    check_power(sys.argv[1])
