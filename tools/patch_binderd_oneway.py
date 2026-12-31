#!/usr/bin/env python3
"""
Patch libbinderd_kk.so (arm64): one-way transactions must not use "nested call" routing.

Real binder (binder_transaction): only a NON-one-way transaction sent from a thread that is itself inside a
transaction is routed to the waiting thread of the target process ("from_parent" walk). One-way transactions always
go to the target process's thread pool.

binderd's proc_kick(proc, sender) walks the sender's transaction stack for any work item. The only call site that
passes a sender (main, 0x5784) passes it for every transaction, so IWindow.resized (one-way) from system_server's
relayout thread lands on the app's MAIN thread while it is blocked in relayout(). SurfaceView.MyWindow.resized()
then calls IWindowSession.finishDrawing() synchronously, nested; the two replies are matched the wrong way round, the
relayout() caller gets finishDrawing's empty reply, its Surface is never filled in, and GLSurfaceView throws
"Make sure the SurfaceView or associated SurfaceHolder has a valid Surface".

Patch: at 0x577c (normal path only) jump to a cave in the dead atexit/pthread_atfork stubs (0x3b44) that repeats the
original `str x9,[x0,#0x28]`, then loads the work item's TF_ONE_WAY byte ([x9+0x19]) and passes
x1 = one_way ? NULL : sender.

usage: patch_binderd_oneway.py IN.so OUT.so
"""
import struct, sys, hashlib
from capstone import Cs, CS_ARCH_ARM64, CS_MODE_ARM

src, dst = sys.argv[1], sys.argv[2]
d = bytearray(open(src, 'rb').read())
md = Cs(CS_ARCH_ARM64, CS_MODE_ARM)
off = lambda a: a - 0x1000                      # .text: vaddr 0x3aec <-> file offset 0x2aec
dis = lambda b, a: [f"{i.mnemonic} {i.op_str}" for i in md.disasm(bytes(b), a)]
enc_b = lambda s, t: struct.pack('<I', 0x14000000 | (((t - s) // 4) & 0x3ffffff))

HOOK, BACK, CAVE = 0x577c, 0x5784, 0x3b44
assert dis(d[off(HOOK):off(HOOK) + 4], HOOK) == ['str x9, [x0, #0x28]'], "not the expected libbinderd_kk.so"
assert dis(d[off(0x5780):off(0x5780) + 4], 0x5780) == ['mov x1, x27']
assert dis(d[off(BACK):off(BACK) + 4], BACK) == ['bl #0x64d8']
stub = dis(d[off(CAVE):off(CAVE) + 0x40], CAVE)
assert stub[0] == 'bti c' and stub[-1].startswith('b #0x7aa0'), "cave is not the dead stub area"

cave = b''.join([
    bytes(d[off(HOOK):off(HOOK) + 4]),                              # str x9,[x0,#0x28]   (original instruction)
    struct.pack('<I', 0x39400000 | (0x19 << 10) | (9 << 5) | 10),   # ldrb w10,[x9,#0x19] (TF_ONE_WAY of the item)
    struct.pack('<I', 0x7100001f | (10 << 5)),                      # cmp  w10,#0
    struct.pack('<I', 0x9a800000 | (31 << 16) | (27 << 5) | 1),     # csel x1,x27,xzr,eq
])
cave += enc_b(CAVE + len(cave), BACK)                               # b -> bl proc_kick
d[off(CAVE):off(CAVE) + len(cave)] = cave
d[off(HOOK):off(HOOK) + 4] = enc_b(HOOK, CAVE)
open(dst, 'wb').write(d)
print("patched", dst, hashlib.md5(d).hexdigest())
