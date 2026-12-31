#!/bin/sh
# Host-side (x86 Linux) development run under qemu-aarch64, no device needed.
# usage: tools/host_run.sh phone.raw [log]
#   phone.raw: full sparse disk from `python tools/wp8_ffu.py RM820.ffu phone.raw`
# needs: zig (pip install ziglang), qemu-user (apt install qemu-user)
set -e
R=$(cd "$(dirname "$0")/.." && pwd)
OUT=${TMPDIR:-/tmp}/wp8nt_host
ZIG="${ZIG:-python3 -m ziglang}" sh "$R/native/wp8nt/build_host.sh" "$OUT"
printf '#!/bin/sh\nexec qemu-aarch64 %s "$@"\n' "$OUT" > "$OUT.sh"; chmod +x "$OUT.sh"
set +e
WP8_RET=1 WP8_EXE="$OUT.sh" timeout 300 qemu-aarch64 "$OUT" --disk "$1" > "${2:-wp8nt.log}" 2>&1
echo "exit $?  (log: ${2:-wp8nt.log})"
grep -n "unimplemented NT request" "${2:-wp8nt.log}" | head
