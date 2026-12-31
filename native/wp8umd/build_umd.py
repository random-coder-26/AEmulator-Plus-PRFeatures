"""Build native/wp8umd/wp8umd.dll (ARMNT Thumb-2 PE) and embed it into native/wp8nt/wp8umd_bin.h."""
import os
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / "native" / "wp8umd" / "wp8umd.c"
OUT_DLL = ROOT / "native" / "wp8umd" / "wp8umd.dll"
OUT_HDR = ROOT / "native" / "wp8nt" / "wp8umd_bin.h"

zig = os.environ.get("ZIG", "zig").split()
cmd = zig + [
    "cc", "-target", "thumb-windows-gnu", "-shared", "-O2",
    "-nostdlib", "-fno-builtin", "-fno-stack-protector", "-Wall", "-Wextra",
    "-Wl,-e,DllMain",
    str(SRC), "-o", str(OUT_DLL),
]
subprocess.run(cmd, check=True)
data = OUT_DLL.read_bytes()
lines = [f"/* Auto-generated from wp8umd.c ({len(data)} bytes). */\n",
         f"static const unsigned char wp8umd_dll[{len(data)}] = {{\n"]
for i in range(0, len(data), 16):
    chunk = ", ".join(f"0x{b:02x}" for b in data[i:i+16])
    lines.append(f"    {chunk},\n")
lines.append("};\n")
OUT_HDR.write_text("".join(lines), encoding="ascii")
print(f"Built {OUT_DLL} ({len(data)} bytes) -> {OUT_HDR}")
