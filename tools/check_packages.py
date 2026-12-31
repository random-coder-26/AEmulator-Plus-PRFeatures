"""Inspect installed RM820 guest packages without copying the overlay or firmware."""
import re
import shlex
import subprocess
import sys
import xml.etree.ElementTree as ET
from collections import Counter


def inspect(disk):
    if not disk.startswith("/"):
        raise SystemExit("Supply an absolute Android disk path")
    root = shlex.quote(disk + ".wp8-state/Data/Programs")

    def read(command):
        return subprocess.check_output(["adb", "exec-out", f"cd {root} && {command}"], timeout=30)

    paths = read("find . -type f").decode().splitlines()
    ni = Counter(p.split("/")[1] for p in paths if "/NI/" in p and p.lower().endswith(".ni.dll"))
    products = set()
    for path in sorted(paths):
        match = re.fullmatch(r"\./(\{[a-fA-F0-9-]{36}\})/Install/WMAppManifest.xml", path, re.I)
        if not match:
            continue
        product = match[1]
        manifest = ET.fromstring(read("cat " + shlex.quote(path)))
        app = next(node for node in manifest.iter() if node.tag.split("}")[-1] == "App")
        attrs = {key.lower(): value for key, value in app.attrib.items()}
        if attrs["productid"].lower() != product.lower():
            raise SystemExit("Product ID mismatch " + path)
        products.add(product.lower())
        print(product, attrs.get("title", ""), "NI", ni[product])
    print(len(products), "distinct package manifests,", sum(ni.values()), "native image DLLs")
    if len(products) != 20:
        raise SystemExit("Expected 20 RM820 packages")


if __name__ == "__main__":
    inspect(sys.argv[1])
