#!/usr/bin/env python3
"""Differential test: run two dhdrun builds with the same arguments and environment; the program they exec reports what
it received. usage: difftest.py "<reference command>" "<candidate command>" """
import json, os, shlex, shutil, subprocess, sys, tempfile

PROBE = r'''#!/usr/bin/env python3
import os, sys, json, socket, stat
fds = {}
for fd in range(3, 1100):
    try: st = os.fstat(fd)
    except OSError: continue
    if stat.S_ISSOCK(st.st_mode):
        s = socket.socket(fileno=os.dup(fd))
        path = s.getsockname()
        mode = oct(os.stat(path).st_mode & 0o7777) if os.path.exists(path) else None
        fds[fd] = ['socket', path, mode, s.getsockopt(socket.SOL_SOCKET, socket.SO_ACCEPTCONN)]
    else:
        fds[fd] = ['file', st.st_size]
env = {k: v for k, v in os.environ.items() if k.startswith(('DHD_', 'ANDROID_', 'X_', 'Y'))}
print(json.dumps([sys.argv[1:], env, fds, os.getpgrp() == os.getpid()], sort_keys=True))
'''

def cases(d):
    a, p = d + '/area', d + '/probe'
    s = lambda n: d + '/' + n
    yield [a, '30', p, 'one', 'two words'], {}
    yield [a, '3', p], {}
    yield [a, '1000', p], {}
    for bad in ('2', '1001', 'x', '-5'): yield [a, bad, p], {}
    yield [a, '30'], {}
    yield [s('missing'), '30', p], {}
    yield [a, '30', s('noprog')], {}
    yield [a, '30', p], {'DHD_ENV_X_A': '1', 'DHD_ENV_X_B': 'a=b', 'DHD_ENV_X_EMPTY': '', 'DHD_ENV_': 'z', 'DHD_OTHER': 'k'}
    yield [a, '30', p], {'DHD_ENV_X_%02d' % i: str(i) for i in range(20)}
    yield [a, '30', p], {'DHD_SOCK_zygote': s('sk/zygote') + ',660'}
    yield [a, '30', p], {'DHD_SOCK_netd': s('n'), 'DHD_SOCK_vold': s('v') + ',600', 'DHD_SOCK_': s('e'), 'DHD_SOCK_none': ''}
    yield [a, '30', p], {'DHD_SOCK_deep': s('p/q/r/sock')}
    yield [a, '30', p], {'DHD_SOCK_long': s('L' * 120)}
    yield [a, '30', p], {'DHD_SOCK_comma': s('a,b') + ',640'}
    yield [a, '30', p], {'DHD_SOCK_s%d' % i: s('m%d' % i) for i in range(11)}
    yield [a, '4', p], {'DHD_SOCK_over': s('o')}

def run(cmd):
    out = []
    d = '/tmp/dhdrun-test'
    n = 0
    while True:
        shutil.rmtree(d, ignore_errors=True); os.makedirs(d + '/sk')
        open(d + '/area', 'wb').write(b'\0' * 12345)
        open(d + '/probe', 'w').write(PROBE); os.chmod(d + '/probe', 0o755)
        all_cases = list(cases(d))
        if n == len(all_cases): return out
        args, env = all_cases[n]; n += 1
        r = subprocess.run(shlex.split(cmd) + args, env=dict(PATH=os.environ['PATH'], **env), capture_output=True, text=True, timeout=20)
        tree = sorted(os.path.relpath(os.path.join(r_, x), d) for r_, ds, fs in os.walk(d) for x in ds + fs)
        out.append((args, env, r.returncode, r.stdout, tree))

if __name__ == '__main__':
    a, b = run(sys.argv[1]), run(sys.argv[2])
    bad = [(x, y) for x, y in zip(a, b) if x != y]
    for x, y in bad: print('DIFF', x[0], x[1], '\n ref', x[2:], '\n new', y[2:])
    print('%d cases, %d differ, %d reached the program' % (len(a), len(bad), sum(bool(x[3]) for x in a)))
    sys.exit(bool(bad))
