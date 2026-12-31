"""Static import closure of a WP8 image: ui_deps.py phone.raw [MobileUI.exe] [out.json]
Reads PE import tables from MainOS System32. Nothing is executed."""
import json, sys
from pathlib import Path
import pefile
sys.path.insert(0, str(Path(__file__).parent))
from wp8_nt import mainos

GFX = ('gdi32', 'user32', 'd3d11', 'dxgi', 'dcomp', 'd2d1', 'dwrite', 'win32u', 'uixrender',
       'compserver', 'compclient', 'coreui', 'shellchrome', 'uixmobile', 'uixn')


def main():
    raw = sys.argv[1]
    root = (sys.argv[2] if len(sys.argv) > 2 else 'MobileUI.exe')
    out = sys.argv[3] if len(sys.argv) > 3 else 'ui-deps.json'
    nt = mainos(open(raw, 'rb'))
    d = nt.mft.get('Windows/System32')
    files = {n.lower(): n for n in d.listdir()}
    cache, order, missing, apiset = {}, [], set(), set()

    def imports(name):
        data = d.get(files[name.lower()]).open().read()
        pe = pefile.PE(data=data, fast_load=True)
        pe.parse_data_directories(directories=[1])
        return [e.dll.decode().lower() for e in getattr(pe, 'DIRECTORY_ENTRY_IMPORT', [])]

    todo = [root.lower()]
    while todo:
        n = todo.pop(0)
        if n in cache:
            continue
        if n.startswith(('api-ms-', 'ext-ms-')):
            apiset.add(n); cache[n] = []; continue
        if n not in files:
            missing.add(n); cache[n] = []; continue
        cache[n] = imports(n); order.append(n)
        todo += [x for x in cache[n] if x not in cache]
    gfx = {n: [x for x in cache[n] if x.split('.')[0] in GFX] for n in order}
    report = {
        'root': root, 'images': len(order), 'api_sets': len(apiset), 'missing': sorted(missing),
        'closure': order,
        'graphics_edges': {k: v for k, v in gfx.items() if v},
        'direct': cache[root.lower()],
    }
    Path(out).write_text(json.dumps(report, indent=1))
    print(f"{root}: {len(order)} images, {len(apiset)} api sets, missing {sorted(missing)}")
    for k, v in report['graphics_edges'].items():
        print(f"  {k} -> {', '.join(v)}")


main()
