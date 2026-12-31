#!/usr/bin/env python3
"""Differential test: the same random traffic to two daemons, every byte they send back must match.
usage: difftest.py "<reference command>" "<candidate command>" [seeds] [steps]   (-s <socket> is appended)"""
import os, random, select, shlex, shutil, socket, struct, subprocess, sys, tempfile, time, array

MAGIC = 0x4d390000
T = lambda a, b: (ord(a) << 24) | (ord(b) << 16) | (ord('*') << 8) | 0x85
BINDER, WEAK, HANDLE, WHANDLE, FD = T('s', 'b'), T('w', 'b'), T('s', 'h'), T('w', 'h'), T('f', 'd')

class Conn:
    def __init__(s, path, pid, tid):
        s.pid, s.tid, s.buf, s.fds, s.calls = pid, tid, b'', [], 0
        s.s = socket.socket(socket.AF_UNIX); s.s.connect(path); s.open = True
    def send(s, typ, body=b'', fds=()):
        h = struct.pack('<IHHII', 16 + len(body), typ, len(fds), s.tid, MAGIC)
        anc = [(socket.SOL_SOCKET, socket.SCM_RIGHTS, array.array('i', fds))] if fds else []
        try: s.s.sendmsg([h + body], anc)
        except OSError: s.open = False
    def drain(s):
        out = []
        while s.open and select.select([s.s], [], [], 0)[0]:
            try: d, anc, _, _ = s.s.recvmsg(65536, socket.CMSG_SPACE(64 * 4))
            except OSError: d, anc = b'', []
            for _, _, c in anc:
                a = array.array('i'); a.frombytes(c[:len(c) // 4 * 4]); s.fds += list(a)
            if not d: s.open = False; break
            s.buf += d
        while len(s.buf) >= 16 and len(s.buf) >= struct.unpack_from('<I', s.buf)[0]:
            ln, typ, nfds, seq, fl = struct.unpack_from('<IHHII', s.buf)
            body, s.buf = s.buf[16:ln], s.buf[ln:]
            got = []
            for fd in s.fds[:nfds]:
                os.lseek(fd, 0, 0); got.append(os.read(fd, 32)); os.close(fd)
            s.fds = s.fds[nfds:]
            out.append((typ, nfds, seq, fl, body, tuple(got)))
        return out

def run(cmd, seed, steps):
    rng = random.Random(seed)
    d = tempfile.mkdtemp(); path = d + '/s'
    log = open(d + '/log', 'w')
    p = subprocess.Popen(shlex.split(cmd) + ['-s', path], stdout=log, stderr=log)
    for _ in range(500):
        if os.path.exists(path): break
        time.sleep(0.01)
    time.sleep(0.05)
    trace, marker = [], [0]
    conns = {}
    sentinel = None
    def sync():
        sentinel.send(1, struct.pack('<IIII', 999, 0, 0, 0))
        if not select.select([sentinel.s], [], [], 5)[0]: raise RuntimeError('daemon hung')
        if not sentinel.s.recv(4096): raise RuntimeError('daemon gone')
    def collect(tag):
        for k in sorted(conns):
            c = conns[k]
            for m in c.drain():
                trace.append((tag, k) + m)
                if m[0] == 66:                       # a call arrived: remember whether it wants a reply
                    if not struct.unpack_from('<I', m[4], 8)[0] & 1: c.calls += 1
    def open_conn(k):
        pi, ti = k
        c = Conn(path, 100 + pi * 10, 100 + pi * 10 + ti); conns[k] = c
        c.send(1, struct.pack('<IIII', c.pid, 1000 + pi, 1000 + pi, 2 if ti == 3 else int(ti == 0)))
    keys = [(p_, t) for p_ in range(3) for t in range(4)]
    for k in keys: open_conn(k)
    sentinel = Conn(path, 999, 999)
    sync(); collect('hello')
    conns[(0, 0)].send(2); sync()
    for k in keys:
        if k[1] < 3: conns[k].send(8, struct.pack('<I', 1)); conns[k].send(11)
    for pi in range(3): conns[(pi, 0)].send(3, struct.pack('<I', 5))
    sync(); collect('setup')

    def parcel(receiver_fd_ok=True):
        data, offs, fds = b'', [], []
        use_fd = rng.random() < 0.2
        for _ in range(rng.choice([0, 0, 1, 1, 2, 3])):
            data += b'\0' * rng.choice([0, 4, 8])
            offs.append(len(data))
            kinds = [BINDER, BINDER, BINDER, WEAK, FD] if use_fd else [BINDER, BINDER, WEAK, HANDLE, HANDLE, WHANDLE]
            k = rng.choice(kinds)
            if k in (BINDER, WEAK):
                ptr = rng.choice([0x1000, 0x2000, 0x3000])
                data += struct.pack('<IIII', k, 0x7f, ptr, ptr + (2 if rng.random() < 0.03 else 1))
            elif k == FD:
                marker[0] += 1
                fd = os.memfd_create('m'); os.write(fd, b'fd%d' % marker[0]); fds.append(fd)
                data += struct.pack('<IIII', k, 0, 0, 0)
            else:
                data += struct.pack('<IIII', k, 0, rng.randrange(0, 5), 0)
        data += b'x' * rng.choice([0, 4, 40])
        return data, b''.join(struct.pack('<Q', o) for o in offs), fds
    def txn(handle, code, flags, data, offs):
        return struct.pack('<IIIIIIQQQQ', handle, code, flags, 0, 0, 0, 0, 0, len(data), len(offs)) + data + offs

    try:
     for step in range(steps):
        k = rng.choice(keys)
        c = conns[k]
        if not c.open:
            c.s.close(); open_conn(k); sync(); collect(step)
            if k[1] < 3: conns[k].send(8, struct.pack('<I', 1))
            sync(); collect(step); continue
        r = rng.random()
        if c.calls and r < 0.45:
            data, offs, fds = parcel()
            c.send(5, txn(0, 0, 0, data, offs), fds); c.calls -= 1
        elif r < 0.30: c.send(11); fds = []
        elif r < 0.62:
            data, offs, fds = parcel()
            h = rng.choice([0, 0, 1, 1, 2, 3, 4, 9])
            c.send(4, txn(h, rng.randrange(1, 6), 1 if rng.random() < 0.3 else 0x10, data, offs), fds)
        elif r < 0.70: c.send(6, struct.pack('<II', rng.randrange(0, 6), rng.randrange(0, 5))); fds = []
        elif r < 0.76: c.send(9, struct.pack('<IIQ', rng.randrange(0, 2), rng.randrange(0, 5), rng.randrange(1, 9))); fds = []
        elif r < 0.83: c.send(14); fds = []
        elif r < 0.86: c.send(12); fds = []
        elif r < 0.89: c.send(8, struct.pack('<I', rng.randrange(0, 3))); fds = []
        elif r < 0.91: c.send(rng.choice([7, 10, 15, 30])); fds = []
        elif r < 0.915: c.send(2); fds = []
        elif r < 0.918: c.send(4, b'\0' * 8); fds = []                    # short transaction
        elif r < 0.93 and k != (0, 0):
            c.send(13); fds = []
        elif r < 0.945 and k != (0, 0):
            c.drain(); c.s.close(); c.open = False; fds = []
            sync(); collect(step); open_conn(k); conns[k].open = True
            sync(); collect(step)
            if k[1] < 3: conns[k].send(8, struct.pack('<I', 1))
        elif r < 0.95:                                                  # the whole process dies
            victim = rng.choice([1, 2]); fds = []
            for t in range(4): conns[(victim, t)].drain(); conns[(victim, t)].s.close(); conns[(victim, t)].open = False
            sync(); collect(step)
        else: c.send(11); fds = []
        sync(); collect(step)
        for fd in fds: os.close(fd)
    except (OSError, RuntimeError) as e:
        time.sleep(0.5); print('daemon failed:', e, 'at step', step, 'exit', p.poll())
    alive = p.poll() is None
    if not alive or os.environ.get("SHOWLOG"): print(open(d + "/log").read()[-3000:])
    # the fault lines BinderGuard.kt reads from the log must come out the same number of times too
    text = open(d + "/log", errors="replace").read()
    trace.append(('log', 0, 0, text.count('ОТВЕТ ГОЛЫМ ОБЪЕКТОМ')))
    shutil.rmtree(d, ignore_errors=True)
    p.kill(); p.wait()
    for c in list(conns.values()) + [sentinel]: c.s.close()
    return trace, alive

if __name__ == '__main__':
    ref, new = sys.argv[1], sys.argv[2]
    seeds = int(sys.argv[3]) if len(sys.argv) > 3 else 20
    steps = int(sys.argv[4]) if len(sys.argv) > 4 else 600
    bad, total, kinds = 0, 0, {}
    first = int(os.environ.get('FIRST', 0))
    for seed in range(first, first + seeds):
        a, aa = run(ref, seed, steps)
        b, ba = run(new, seed, steps)
        total += len(a)
        for m in a: kinds[m[2]] = kinds.get(m[2], 0) + 1
        if a != b or not (aa and ba):
            bad += 1
            i = next((i for i, (x, y) in enumerate(zip(a, b)) if x != y), min(len(a), len(b)))
            print('seed', seed, 'DIFFERS at message', i, 'alive', aa, ba, len(a), len(b))
            print('  ref', a[i:i + 2]); print('  new', b[i:i + 2])
    print('%d seeds, %d mismatching, %d messages compared, by type %s' % (seeds, bad, total, dict(sorted(kinds.items()))))
    sys.exit(bad > 0)
