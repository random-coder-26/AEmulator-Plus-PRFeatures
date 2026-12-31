"""Stage local firmware for an experimental Android engine build. Never commits firmware."""
import argparse
from pathlib import Path
import shutil
from wp8_panel import panel

cli = argparse.ArgumentParser(description=__doc__)
cli.add_argument('bundle', type=Path)
cli.add_argument('disk', type=Path)
args = cli.parse_args()
target = Path(__file__).resolve().parents[1] / 'app/src/main/assets/wp8'
files = [args.bundle/'firmware'/name for name in ('QEMU_EFI-qcdx.fd', 'nvram.fd')]
files.append(args.bundle/'qemu/share/qemu/vgabios-stdvga.bin')
aml = panel(args.disk)
for f in files:
    if not f.is_file():
        raise FileNotFoundError(f)
target.mkdir(exist_ok=False)
for f in files:
    shutil.copyfile(f, target/f.name)
(target/'qcdx-native.aml').write_bytes(aml)

