"""Build the standalone Android ARM64 process with Zig 0.13.0."""
import os
from pathlib import Path
import subprocess
import tempfile

here = Path(__file__).resolve().parent
jit = here.parent / "qemu_a32jit/jit"
out = here.parents[1] / "app/src/main/jniLibs/arm64-v8a/libwp8nt.so"
with tempfile.TemporaryDirectory() as temp:
    binary = Path(temp) / out.name
    subprocess.run(os.environ.get("ZIG", "zig").split() + ["cc", "-target", "aarch64-linux-musl",
                    "-static", "-fPIE", "-pie", "-O2", "-s", "-Wno-logical-not-parentheses",
                    "-I", jit, jit / "a32jit.c", here / "runner.c", "-o", binary], check=True)
    out.write_bytes(binary.read_bytes())
    print(out)
