"""Extract files from MainOS of a phone.raw/FFU: wp8_cat.py phone.raw outdir Windows/System32/services.exe ..."""
import sys
from pathlib import Path
from wp8_nt import mainos, Disk, layout
raw, out, *names = sys.argv[1:]
with open(raw, 'rb') as f:
    nt = mainos(Disk(f, layout(f)) if Path(raw).suffix.lower() == '.ffu' else f)
    for n in names:
        d = nt.mft.get(n).open().read()
        p = Path(out) / Path(n).name
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(d)
        print(p, len(d))
