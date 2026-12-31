"""Identify guest kernel dependencies for the SCM driver requests in a boot trace."""
import argparse
import io
import json
from pathlib import Path
import re

import pefile
from Registry import Registry
from wp8_nt import mainos


def describe(nt, services, name):
    key = services.subkey(name)
    path = key.value("ImagePath").value().replace("\\", "/")
    path = re.sub("^/SystemRoot/", "", path, flags=re.I)
    if not re.fullmatch(r"system32/drivers/[-.\w]+\.sys", path, re.I):
        raise ValueError("Unrecognized guest driver path")
    item = nt.mft.get("Windows/" + path)
    if not 0 < item.size() <= 32 << 20:
        raise ValueError("Invalid driver size")
    image = pefile.PE(data=item.open().read(), fast_load=True)
    image.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_IMPORT"]])
    imports = {desc.dll.decode("ascii").lower(): len(desc.imports)
               for desc in getattr(image, "DIRECTORY_ENTRY_IMPORT", [])}
    return dict(image=path, armnt=image.FILE_HEADER.Machine == 0x1c4,
                start=key.value("Start").value(), service_type=key.value("Type").value(),
                imports_by_module=imports)


def inspect(disk, trace):
    names = sorted(set(re.findall(
        r"driver request \\Registry\\Machine\\System\\CurrentControlSet\\Services\\([\w.-]+)",
        trace.read_text(errors="replace"), re.I)))
    if not names:
        raise ValueError("Trace contains no driver requests")
    with disk.open("rb") as f:
        nt = mainos(f)
        system = nt.mft.get("Windows/System32/config/SYSTEM")
        if not 0 < system.size() <= 128 << 20:
            raise ValueError("Invalid SYSTEM hive size")
        hive = Registry.Registry(io.BytesIO(system.open().read()))
        index = hive.open("Select").value("Current").value()
        services = hive.open(f"ControlSet{index:03d}\\Services")
        return {name: describe(nt, services, name) for name in names}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("disk", type=Path, help="raw GPT disk with MainOS")
    parser.add_argument("trace", type=Path)
    args = parser.parse_args()
    print(json.dumps(inspect(args.disk, args.trace), indent=2))
