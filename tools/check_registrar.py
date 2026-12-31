"""Check the real RM820 registrar startup and matched ALPC transactions."""
import re
import sys
from pathlib import Path
from check_ui import check_ui


def verify(path):
    check_ui(path)
    log = Path(path).read_text(errors='replace')
    hosts = re.findall(r'P(\d+) mapped coreui\.dll at \w+ status=(?:0|40000003)\b', log, re.I)
    port = r'\BaseNamedObjects\CoreUIRegistrar'
    if 'ALPC server port '+port+' ' not in log:
        raise SystemExit('Registrar listener missing')
    for pid in set(hosts)-{'252'}:
        if not re.search(r'SCM status P'+pid+r' instance \w+ type 20 state 4 win32 0 ', log):
            continue
        received = re.findall(r'ALPC receive on '+re.escape(port)+r': type (\d+) id (\d+) len \d+ from P(\d+)', log)
        pending, complete = set(), set()
        for kind, ident, sender in received:
            if kind == '1' and sender == '252':
                pending.add(ident)
            elif kind == '2' and sender == pid and ident in pending:
                complete.add(ident)
        if complete:
            print('Registrar PID', pid, 'matched requests and replies', len(complete))
            return
    raise SystemExit('No matching registrar service and request/reply pair')


if __name__ == '__main__':
    verify(sys.argv[1])
