"""The bus's test jobs (platform/bus/), for tests/run_tests.py.

run_tests.py appends them to its suite: jobs(R) takes the run_tests module (its sh, cc_link,
INCLUDE, TMP, count, linked_check, gate_skip) and returns [(name, function)], each function
printing its result lines and returning success, as every other job does.

Harnesses (the bus test plan):
  H  host, -O1 -g with ASan, UBSan and the alignment sanitizer, UB_HOST_TEST, a private
     UB_BUS_ROOT per test binary;
  Q  the same tests static for ARMv7 Thumb under qemu-arm -cpu cortex-a9;
  T  ThreadSanitizer (the key lease only);
  F  bus_payload_arm: the bus sources compiled as payload code (payload CFLAGS, -fPIC,
     -fno-stack-protector, no UB_HOST_TEST) and linked -shared -z defs against the player's
     glibc 2.20 (both firmware extracts): its imports by their 2.20 names, no division helper,
     no TLS, only the relocations the injector supports, no constructor, linux44_check, and
     the seqlock barriers (K17: build.py's one check on platform/os/seqlock.h); then a driver linked against the same libc runs the bus
     under qemu-arm with the firmware's ld-2.20 and libc-2.20.
"""
import shlex
from pathlib import Path

# the bus sources a payload may link (everything but engage's own parts)
PAYLOAD_SOURCES = ['platform/bus/sys.c', 'platform/bus/keys.c', 'platform/bus/link.c', 'platform/bus/json.c',
                   'platform/bus/server.c', 'platform/bus/client.c', 'platform/bus/report.c', 'platform/bus/blob.c']
# engage's own parts, linked statically with glibc 2.39 and platform/os/linux44.c as engage is
ENGAGE_SOURCES = ['platform/bus/dirs.c', 'platform/bus/blob_reap.c', 'platform/bus/ctl.c']
# the calls glibc 2.39's headers rename that the bus binds by their 2.20 names: each must be imported so
PAYLOAD_NEEDS = ['getsockopt', 'setsockopt', 'recvmsg']
HOST_SAN = ('-std=gnu11 -Wall -Wextra -Werror -Wno-unused-function -DUB_HOST_TEST -pthread -O1 -g '
            '-fsanitize=address,undefined,alignment -fno-sanitize-recover=all -fno-omit-frame-pointer')
ARM_STATIC = ('-std=gnu11 -static -mthumb -march=armv7-a -mfpu=neon -mfloat-abi=hard -Os -Wall -Wextra -Werror '
              '-Wno-unused-function -fno-strict-aliasing -DUB_HOST_TEST -pthread')
PAYLOAD_CFLAGS = '-std=gnu11 -mthumb -march=armv7-a -mfpu=neon -mfloat-abi=hard -Os -Wall -Wextra -Werror -fPIC -fno-stack-protector'
# the imports glibc 2.39's headers rename for 64-bit time: never in a payload
TIME64 = ('__getsockopt64', '__setsockopt64', '__recvmsg64', '__sendmsg64', '__fstat64_time64', '__fcntl_time64',
          '__clock_gettime64', '__stat64_time64', '__lstat64_time64', '__fstatat64_time64', '__ppoll64')
# the relocations the injector supports (platform/delivery/image.h)
RELOCS = {'R_ARM_RELATIVE', 'R_ARM_ABS32', 'R_ARM_GLOB_DAT', 'R_ARM_JUMP_SLOT'}

SERVICE = ['platform/bus/sys.c', 'platform/bus/link.c', 'platform/bus/json.c', 'platform/bus/server.c',
           'platform/bus/client.c', 'platform/bus/report.c']
TESTS = {
    # name: (test source, bus sources)
    'bus_wire_test': ('tests/platform/bus/bus_wire_test.c', ['platform/bus/sys.c']),
    'bus_keys_test': ('tests/platform/bus/bus_keys_test.c', ['platform/bus/sys.c', 'platform/bus/keys.c']),
    'bus_session_test': ('tests/platform/bus/bus_session_test.c', SERVICE),
    'bus_client_test': ('tests/platform/bus/bus_client_test.c', SERVICE),
    'bus_blob_test': ('tests/platform/bus/bus_blob_test.c', [*SERVICE, 'platform/bus/blob.c', 'platform/bus/blob_reap.c']),
    'bus_ctl_test': ('tests/platform/bus/bus_ctl_test.c', [*SERVICE, 'platform/bus/keys.c', 'platform/bus/ctl.c']),
    'bus_model_test': ('tests/platform/bus/bus_model_test.c', [*SERVICE, 'platform/bus/keys.c', 'platform/bus/ctl.c',
                                                              'platform/bus/blob.c', 'platform/bus/blob_reap.c']),
}
ARM_TESTS = {'bus_wire_arm': 'bus_wire_test', 'bus_keys_arm': 'bus_keys_test'}


def jobs(R):
    root = Path(R.ROOT)

    def src(paths):
        return [R.linux(root / p) for p in paths]

    def bus_root(name):
        return f"'-DUB_BUS_ROOT=\"{R.TMP}/{name}\"'"

    def result(name, out, rc):
        line = [l for l in out.splitlines() if l.startswith(name + ' ')]
        good = not rc and bool(line) and ' passed' in line[-1]
        print(line[-1] if line and good else f'{name} FAILED' + chr(10) + out[-6000:])
        return good

    def host(name):
        test, bus = TESTS[name]
        rc, out = R.sh(R.cc_link('gcc', f'{HOST_SAN} {R.INCLUDE} {bus_root(name)}', src([test, *bus]), f'{R.TMP}/{name}', HOST_SAN))
        if rc:
            print(f'{name} BUILD FAILED' + chr(10) + out[-6000:])
            return False
        rc, out = R.sh(f'{R.FIXTURE_LOCK} {R.TMP}/{name}')
        return result(name, out, rc)

    def arm(name):
        base = ARM_TESTS[name]
        test, bus = TESTS[base]
        rc, out = R.sh(R.cc_link('arm-linux-gnueabihf-gcc', f'{ARM_STATIC} {R.INCLUDE} {bus_root(name)}', src([test, *bus]),
                                 f'{R.TMP}/{name}', ARM_STATIC))
        if rc:
            print(f'{name} BUILD FAILED' + chr(10) + out[-6000:])
            return False
        rc, out = R.sh(f'{R.FIXTURE_LOCK} qemu-arm -cpu cortex-a9 {R.TMP}/{name}')
        return result(name, out.replace(base + ' ', name + ' '), rc)

    def tsan():
        name = 'bus_keys_tsan_test'
        flags = (f'-std=gnu11 -Wall -Wextra -Werror -Wno-unused-function -DUB_HOST_TEST -pthread -O1 -g -fsanitize=thread -Wno-tsan '
                 f'-DKT_COUNT={R.count(1000000, 100000)}u')
        rc, out = R.sh(R.cc_link('gcc', f'{flags} {R.INCLUDE} {bus_root(name)}',
                                 src(['tests/platform/bus/bus_keys_tsan_test.c', 'platform/bus/sys.c', 'platform/bus/keys.c']),
                                 f'{R.TMP}/{name}', flags))
        if rc:
            print(f'{name} BUILD FAILED' + chr(10) + out[-6000:])
            return False
        # TSAN_OPTIONS: any report fails the run. ThreadSanitizer does not model a standalone
        # fence (-Wno-tsan): every lease word is accessed atomically, so it still sees every access
        # setarch -R: ThreadSanitizer's shadow layout needs the address space without the host's
        # full mmap randomisation
        rc, out = R.sh(f'TSAN_OPTIONS=halt_on_error=1:exitcode=66 setarch "$(uname -m)" -R {R.TMP}/{name}')
        return result(name, out, rc)

    def chokes():
        client = (root / 'platform/bus/client.c').read_text(encoding='utf-8')
        server = (root / 'platform/bus/server.c').read_text(encoding='utf-8')
        fails = choke_points(client, server)
        missed = [name for name, (c, s) in choke_controls(client, server).items() if not choke_points(c, s)]
        if fails or missed:
            print('bus_choke_points FAILED: ' + '; '.join(fails + [f'control not caught: {m}' for m in missed]))
            return False
        print(f'bus_choke_points passed (in the function bodies, comments and strings removed: close() only in the named '
              f'functions and as often as named, the callers of every close path exactly the named ones, deadlines read '
              f'before they close, LOST/ABANDONED/COALESCED only as retire() arguments; {len(choke_controls(client, server))} '
              f're-inserted violations caught)')
        return True

    return [*[(n, (lambda n=n: host(n))) for n in TESTS], *[(n, (lambda n=n: arm(n))) for n in ARM_TESTS],
            ('bus_keys_tsan_test', tsan), ('bus_payload_arm', lambda: payload_arm(R)), ('bus_choke_points', chokes)]


# ---- the runtime model's two choke points, checked in the source -------------------------------
# Every close() of the bus client and server, by function and count: a connection's descriptor in
# conn_drop / conn_close only; the rest are explicit close, the listener and the lock, and the
# accepted sockets refused before any read (at the limit, no role).
CLOSE_SITES = {
    'client': {'conn_drop': 1, 'ub_bus_client_close': 1},
    'server': {'conn_close': 1, 'accept_all': 2, 'listen_open': 1, 'ub_bus_server_open': 1,
               'ub_bus_server_close': 2, 'ub_bus_server_dispatch': 1},
}
# Who may end a connection, exactly: a deadline (tick_work) is not among them, except through
# the server's closing_due (CLOSING, which never reads).
CLOSE_CALLERS = {
    ('client', 'conn_drop'): {'conn_closed', 'link_refused'},
    ('client', 'conn_closed'): {'try_connect', 'hello_ack', 'mutate_answer', 'query_answer', 'frame_in',
                                'ub_bus_client_next'},
    ('client', 'link_refused'): {'hello_ack', 'frame_in'},
    ('server', 'conn_close'): {'hello', 'frame_in', 'send_one', 'conn_flush', 'ub_bus_server_close',
                               'ub_bus_server_dispatch', 'closing_due', 'ub_bus_server_next'},
}
# The deadline helpers, word for word (whitespace aside).
EXACT_BODIES = {
    ('client', 'expire'): 'c->expire = 1; c->rx_budget = C_RX_BUDGET;',
    ('server', 'expire'): 'c->expire = 1; c->rx_budget = S_RX_BUDGET;',
    ('server', 'closing_due'): 'if (c->state != C_CLOSING || now < c->due) return 0; conn_close(s, c, 0); return 1;',
}
ENDS = ('UB_BUS_M_LOST', 'UB_BUS_M_ABANDONED', 'UB_BUS_M_COALESCED')


def strip_c(text):
    """C text without comments, string and character literals (newlines kept)."""
    out, i, n = [], 0, len(text)
    while i < n:
        if text.startswith('/*', i):
            j = text.find('*/', i + 2)
            j = n if j < 0 else j + 2
            out.append('\n' * text.count('\n', i, j))
            i = j
        elif text.startswith('//', i):
            j = text.find('\n', i)
            i = n if j < 0 else j
        elif text[i] in '"\'':
            q, j = text[i], i + 1
            while j < n and text[j] != q:
                j += 2 if text[j] == '\\' else 1
            out.append(q + q)
            i = j + 1
        else:
            out.append(text[i])
            i += 1
    return ''.join(out)


def c_functions(text):
    """{name: body} of every function definition of a C file, comments and literals removed
    (brace matching; a definition is the '{' at depth 0 whose head ends in a parameter list)."""
    import re
    t = strip_c(text.replace('\r\n', '\n'))
    out, depth, start, head_from = {}, 0, None, 0
    for i, ch in enumerate(t):
        if ch == '{':
            if depth == 0:
                head = t[head_from:i]
                m = re.search(r'(\w+)\s*\(([^;{}]*)\)\s*$', head)
                start = (m.group(1), i + 1) if m and not re.search(r'=\s*$', head) else None
            depth += 1
        elif ch == '}':
            depth -= 1
            if depth == 0:
                if start:
                    out[start[0]] = t[start[1]:i]
                start, head_from = None, i + 1
        elif ch == ';' and depth == 0:
            head_from = i + 1
    return out


def calls(body, name):
    """The argument lists of every call of name in body (split at depth-0 commas)."""
    import re
    found = []
    for m in re.finditer(r'(?<![\w.>])' + name + r'\s*\(', body):
        i, depth, args, cur = m.end(), 1, [], ''
        while i < len(body) and depth:
            ch = body[i]
            depth += ch == '('
            depth -= ch == ')'
            if depth == 1 and ch == ',':
                args.append(cur.strip())
                cur = ''
            elif depth:
                cur += ch
            i += 1
        found.append(args + [cur.strip()])
    return found


def enclosing_call(body, pos):
    """The name of the innermost call whose parentheses hold body[pos] ('' when none)."""
    import re
    depth = 0
    for i in range(pos - 1, -1, -1):
        ch = body[i]
        if ch == ')':
            depth += 1
        elif ch == '(':
            if depth == 0:
                m = re.search(r'(\w+)\s*$', body[:i])
                return m.group(1) if m else ''
            depth -= 1
        elif ch in ';{}' and depth == 0:
            return ''
    return ''


def choke_points(client, server):
    """The two choke points of the runtime model in the source: one close path per endpoint,
    one retire path for the client's tickets. Returns the violations."""
    import re
    fails = []
    fns = {'client': c_functions(client), 'server': c_functions(server)}
    for side, want in CLOSE_SITES.items():
        got = {n: len(calls(b, 'close')) for n, b in fns[side].items() if calls(b, 'close')}
        if got != want:
            fails.append(f'{side}: close() sites {got}, expected {want}')
    for (side, fn), want in CLOSE_CALLERS.items():
        got = {n for n, b in fns[side].items() if calls(b, fn)}
        if got != want:
            fails.append(f'{side}: {fn}() called from {sorted(got)}, expected {sorted(want)}')
    for (side, fn), want in EXACT_BODIES.items():
        got = ' '.join(fns[side].get(fn, '<missing>').split())
        if got != want:
            fails.append(f'{side}: {fn}() is "{got}", expected "{want}"')
    for name, body in fns['client'].items():
        for m in re.finditer(r'\b(' + '|'.join(ENDS) + r')\b', body):
            if enclosing_call(body, m.start()) not in ('retire', 'retire_t'):
                fails.append(f'client: {m.group(1)} outside retire() in {name}')
        for fn, k in (('note_mut', 4), ('note_t', 2)):
            for args in calls(body, fn):
                # retire() passes its own state on; note_t() is checked at its own calls
                if name not in ('retire', 'note_t') and (len(args) <= k or not re.fullmatch(r'UB_BUS_M_\w+', args[k]) or args[k] in ENDS):
                    fails.append(f'client: {fn}() in {name} with the state {args[k] if len(args) > k else "?"}')
    return fails


def choke_controls(client, server):
    """Violations the check must catch, each re-inserted into an otherwise unchanged text."""
    tick_c = 'static void tick_work(struct c_client *c) {\n uint64_t now = now_ms(c);\n'
    tick_s = 'static void tick_work(struct s_server *s) {\n uint64_t now = now_ms(s);\n'
    expire_c = 'static void expire(struct c_client *c) { c->expire = 1;'
    closing = ' if (c->state != C_CLOSING || now < c->due) return 0;'
    c, s = client.replace('\r\n', '\n'), server.replace('\r\n', '\n')
    for marker, text in ((tick_c, c), (expire_c, c), (tick_s, s), (closing, s)):
        if marker not in text:
            return {f'marker missing: {marker!r}': (client, server)}
    return {
        'a deadline closes (client)': (c.replace(tick_c, tick_c + ' conn_closed(c);\n'), s),
        'a direct LOST': (c.replace(tick_c, tick_c + ' if (c->nq) note_t(c, &c->q[0], UB_BUS_M_LOST, 0, 0);\n'), s),
        'a direct LOST marked retire in a comment': (c.replace(tick_c, tick_c + ' if (c->nq) note_t(c, &c->q[0], UB_BUS_M_LOST, 0, 0); /* retire() */\n'), s),
        'a LOST through a variable': (c.replace(tick_c, tick_c + ' { uint8_t st = UB_BUS_M_LOST; if (c->nq) note_t(c, &c->q[0], st, 0, 0); }\n'), s),
        'a LOST by its number': (c.replace(tick_c, tick_c + ' if (c->nq) note_t(c, &c->q[0], 8, 0, 0);\n'), s),
        'close() in a deadline (client)': (c.replace(tick_c, tick_c + ' if (c->fd >= 0) close(c->fd);\n'), s),
        'close () with a space': (c.replace(tick_c, tick_c + ' close (c->fd);\n'), s),
        'close() inside the one-line expire()': (c.replace(expire_c, 'static void expire(struct c_client *c) { close(c->fd); c->expire = 1;'), s),
        'close() in a new one-line helper': (c.replace(tick_c, 'static void shut(int fd) { close(fd); }\n' + tick_c + ' shut(c->fd);\n'), s),
        'a deadline closes (server)': (c, s.replace(tick_s, tick_s + ' conn_close(s, &s->c[0], 0);\n')),
        'close() through a descriptor alias (server)': (c, s.replace(tick_s, tick_s + ' { int fd = s->c[0].fd; if (fd >= 0) close(fd); }\n')),
        'the CLOSING guard inverted': (c, s.replace(closing, ' if (c->state == C_CLOSING || now < c->due) return 0;')),
    }


def payload_arm(R):
    """F harness: the payload-flavoured bus on the player's glibc 2.20 (see the module notes)."""
    import os
    root = Path(R.ROOT)
    fw = os.environ.get('UB820_FIRMWARE_DIR')
    analysis = Path(fw).parents[3] if fw else None
    if not (analysis and (analysis / 'v182/rootfs/lib/libc-2.20-2014.11.so').is_file() and
            (analysis / 'v185/rootfs/lib/libc-2.20-2014.11.so').is_file()):
        R.gate_skip('bus_payload_arm', 'needs the firmware 1.82 and 1.85 extracts (UB820_FIRMWARE_DIR)')
        return True
    W = f'{R.TMP}/bus-payload'
    S = R.linux(root)
    good = True
    notes = []
    # 1. compile once as payload code; link the .so against each firmware's libc with -z defs
    objs = []
    cmds = [f'mkdir -p {W}']
    for p in PAYLOAD_SOURCES:
        o = f'{W}/{Path(p).stem}.o'
        objs.append(o)
        cmds.append(f'arm-linux-gnueabihf-gcc {PAYLOAD_CFLAGS} {R.INCLUDE} -c {shlex.quote(R.linux(root / p))} -o {o}')
    for v in ('v182', 'v185'):
        lib = shlex.quote(R.linux(analysis / v / 'rootfs/lib'))
        cmds.append(f'arm-linux-gnueabihf-gcc -shared -fPIC -nostdlib -Wl,--hash-style=sysv -Wl,--build-id=none -Wl,-z,defs '
                    f'-o {W}/bus-{v}.so {" ".join(objs)} {lib}/libc-2.20-2014.11.so -lgcc')
    rc, out = R.sh(' && '.join(cmds))
    if rc:
        print('bus_payload_arm BUILD FAILED (payload-flavoured bus against glibc 2.20)' + chr(10) + out[-6000:])
        return False
    so = f'{W}/bus-v182.so'
    # 2. imports: 2.20 names only, never a time64 rename; no division helper, imported or linked in
    # from libgcc (the full symbol table of both linked objects)
    for v in ('v182', 'v185'):
        rc, out = R.sh(f'arm-linux-gnueabihf-nm -D --undefined-only {W}/bus-{v}.so')
        imports = sorted(set(l.split()[-1].split('@')[0] for l in out.splitlines() if l.strip()))
        rc2, syms = R.sh(f'arm-linux-gnueabihf-nm {W}/bus-{v}.so')
        names = set(l.split()[-1] for l in syms.splitlines() if l.strip())
        bad = [i for i in imports if i in TIME64] + sorted(n for n in names if 'div' in n and ('__aeabi_' in n or n.startswith('__udiv') or n.startswith('__div')))
        need = set(PAYLOAD_NEEDS) - set(imports)
        if rc or rc2 or bad or need:
            print(f'bus_payload_arm FAILED: {v} imports {imports} (time64 or division: {bad}; 2.20 names missing: {sorted(need)})')
            good = False
    notes.append('imports ' + ' '.join(imports))
    # 3. relocations, TLS, constructors
    rc, out = R.sh(f'arm-linux-gnueabihf-readelf -rW {so}; echo ===; arm-linux-gnueabihf-readelf -dW {so}; echo ===; '
                   f'arm-linux-gnueabihf-readelf -SW {so} | grep -E "^ +\\[ *[0-9]+\\]"; echo ===; arm-linux-gnueabihf-readelf -lW {so}')
    relocs = set(w for w in out.split() if w.startswith('R_ARM_'))
    tls = any(t in out for t in ('.tdata', '.tbss', ' TLS ')) or any(r.startswith('R_ARM_TLS') for r in relocs)
    if rc or relocs - RELOCS or tls or any(t in out for t in ('(INIT)', '(INIT_ARRAY)', '.init_array')):
        print(f'bus_payload_arm FAILED: relocations {sorted(relocs)}, TLS or constructors in the linked bus' + chr(10) + out[-3000:])
        good = False
    notes.append('relocations ' + ' '.join(sorted(r[6:] for r in relocs)))
    # 4. linux44_check on the linked code
    lrc, linked = R.linked_check(so, 'bus_payload')
    if lrc:
        print('bus_payload_arm FAILED: linux44_check' + chr(10) + linked[-3000:])
        good = False
    # 5. K17: the seqlock barriers in the linked code
    rc, dis = R.sh(f'arm-linux-gnueabihf-objdump -d --no-show-raw-insn {so}')
    k17 = barrier_check(dis, R.B)
    if rc or k17:
        print('bus_payload_arm FAILED: K17 ' + '; '.join(k17 or ['objdump failed']))
        good = False
    # the negative control: the same code with its fences compiled out must fail the check
    nofence = shlex.quote('-D__atomic_thread_fence(x)=((void)0)')
    rc, dis = R.sh(f'arm-linux-gnueabihf-gcc {PAYLOAD_CFLAGS} {nofence} {R.INCLUDE} -c {shlex.quote(R.linux(root / "platform/bus/keys.c"))} '
                   f'-o {W}/keys-nofence.o && arm-linux-gnueabihf-objdump -d --no-show-raw-insn {W}/keys-nofence.o')
    nof = barrier_check(dis, R.B)
    if rc or sorted(f.split(':')[0] for f in nof) != ['ub_seq_read', 'ub_seq_write'] or not all(f.endswith(' dmb ish') for f in nof):
        print('bus_payload_arm FAILED: K17 negative control (keys.c and its seqlock.h without fences) passed the barrier check' + chr(10) + dis[-2000:])
        good = False
    # 6. the driver: the same sources with the test paths, linked against each firmware's libc,
    # run by that firmware's ld-2.20 under qemu-arm
    cmds = []
    tflags = f'{PAYLOAD_CFLAGS} -DUB_BUS_TEST_PATHS ' + shlex.quote(f'-DUB_BUS_ROOT="{W}/root/bus"') + f' {R.INCLUDE}'
    for p in PAYLOAD_SOURCES:
        cmds.append(f'arm-linux-gnueabihf-gcc {tflags} -c {shlex.quote(R.linux(root / p))} -o {W}/t-{Path(p).stem}.o')
    cmds.append(f'arm-linux-gnueabihf-gcc {tflags} -c {shlex.quote(R.linux(root / "tests/platform/bus/bus_payload_arm.c"))} -o {W}/drv.o')
    tobjs = ' '.join(f'{W}/t-{Path(p).stem}.o' for p in PAYLOAD_SOURCES)
    runs = []
    for v in ('v182', 'v185'):
        lib = shlex.quote(R.linux(analysis / v / 'rootfs/lib'))
        cmds.append(f'arm-linux-gnueabihf-gcc -no-pie -o {W}/drv-{v} {W}/drv.o {tobjs} -nodefaultlibs {lib}/libc-2.20-2014.11.so -lgcc -Wl,-z,defs')
        cmds.append(f'mkdir -p {W}/sys-{v}/lib {W}/farm-{v} && ln -sfn {lib}/ld-2.20-2014.11.so {W}/sys-{v}/lib/ld-linux-armhf.so.3 && '
                    f'ln -sfn {lib}/libc-2.20-2014.11.so {W}/farm-{v}/libc.so.6')
        runs.append(f'rm -rf {W}/root && mkdir -m 0700 -p {W}/root/bus {W}/root/bus/run {W}/root/bus/blob && '
                    f'qemu-arm -L {W}/sys-{v} -E LD_LIBRARY_PATH={W}/farm-{v} -strace {W}/drv-{v} {W}/root > {W}/drv-{v}.out 2> {W}/drv-{v}.strace; '
                    f's=$?; cat {W}/drv-{v}.out; '
                    f'echo "{v} suspicious: $(grep -cE "Unknown syscall|time64" {W}/drv-{v}.strace)"; exit $s')
    rc, out = R.sh(' && '.join(cmds))
    if rc:
        print('bus_payload_arm FAILED: the glibc 2.20 driver did not build' + chr(10) + out[-4000:])
        return False
    for v, cmd in zip(('v182', 'v185'), runs):
        rc, out = R.sh(cmd)
        line = [l for l in out.splitlines() if l.startswith('bus_payload_arm driver')]
        suspicious = [l for l in out.splitlines() if 'suspicious:' in l and not l.endswith(' 0')]
        if rc or not line or 'passed' not in line[-1] or suspicious:
            print(f'bus_payload_arm FAILED: the driver under {v} glibc 2.20' + chr(10) + out[-4000:])
            good = False
        else:
            notes.append(f'{v}: ' + line[-1][len('bus_payload_arm driver '):])
    # 7. G1: engage's flavour (static glibc 2.39, 64-bit time, linux44.c) with every bus part:
    # linux44_check on the linked program, then one smoke run (server, report, blob, reap) and
    # one ctl dump under qemu-arm -strace
    est = ('-std=gnu11 -static -mthumb -march=armv7-a -mfpu=neon -mfloat-abi=hard -Os -Wall -Wextra -Werror -Wno-unused-function '
           '-fno-strict-aliasing -D_FILE_OFFSET_BITS=64 -D_TIME_BITS=64 -ffunction-sections -fdata-sections -Wl,--gc-sections '
           '-DUB_BUS_TEST_PATHS ' + shlex.quote(f'-DUB_BUS_ROOT="{W}/eroot/bus"'))
    srcs = ' '.join(shlex.quote(R.linux(root / p)) for p in
                    ['tests/platform/bus/bus_engage_smoke.c', *PAYLOAD_SOURCES, *ENGAGE_SOURCES, 'platform/os/linux44.c'])
    rc, out = R.sh(f'arm-linux-gnueabihf-gcc {est} {R.INCLUDE} {srcs} -o {W}/engage_smoke {R.LINUX44_LDFLAGS}')
    if rc:
        print('bus_payload_arm FAILED: the engage-flavoured link' + chr(10) + out[-4000:])
        return False
    erc, elinked = R.linked_check(f'{W}/engage_smoke', 'bus_engage')
    rc, out = R.sh(f'cd {W} && rm -rf eroot && mkdir -p eroot && qemu-arm -strace ./engage_smoke {W}/eroot > smoke.out 2> smoke.strace; '
                   f'echo "exit $?"; cat smoke.out; qemu-arm -strace ./engage_smoke ctl dump keys > ctl.out 2> ctl.strace; cat ctl.out; '
                   f'echo "suspicious: $(cat smoke.strace ctl.strace | grep -cE "Unknown syscall|time64|statx|rseq")"')
    if erc or 'suspicious: 0' not in out or 'bus_engage_smoke passed' not in out or '"format":"ub820-ctl"' not in out:
        print('bus_payload_arm FAILED: engage flavour' + chr(10) + elinked[-2000:] + chr(10) + out[-2000:])
        good = False
    else:
        notes.append('engage flavour: ' + elinked.strip().splitlines()[0] + '; server, report, blob and ctl run with no syscall the 4.4 kernel lacks')
    if good:
        print('bus_payload_arm passed: linked -z defs against glibc 2.20 of 1.82 and 1.85; ' + '; '.join(notes) +
              '; ' + linked.strip().splitlines()[0] + '; K17 ub_seq_write and ub_seq_read with the seqlock shape, every key lease writer and reader through them')
    return good


def functions(dis):
    """{name: [instruction text]} of an objdump -d listing."""
    out, cur = {}, None
    for line in dis.splitlines():
        if line.endswith('>:') and '<' in line:
            cur = line[line.index('<') + 1:-2]
            out[cur] = []
        elif cur and '\t' in line:
            out[cur].append(line.split('\t', 1)[1].strip())
    return out


def reaches(fns, name):
    """The functions name reaches through direct calls and tail branches in the listing (itself included)."""
    seen, todo = set(), [name]
    while todo:
        f = todo.pop()
        if f in seen or f not in fns:
            continue
        seen.add(f)
        for ins in fns[f]:
            if ins.split('	')[0].split('.')[0] in ('bl', 'b', 'blx') and '<' in ins and '+' not in ins:
                todo.append(ins[ins.index('<') + 1:ins.index('>')])
    return seen


def barrier_check(dis, B):
    """K17 on Helper's one sequence lock (platform/os/seqlock.h): ub_seq_write and
    ub_seq_read are functions of the linked bus with build.py's seqlock shape (the one barrier check:
    store seq, dmb ish, the words, dmb ish, store seq at the same address; load seq, dmb ish, the words,
    dmb ish, load seq at the same address), and every key lease writer reaches ub_seq_write, every reader
    ub_seq_read (no snapshot is published or read past the lock). Returns the failures."""
    fns, fails = functions(dis), []
    for name in ('ub_seq_write', 'ub_seq_read'):
        if name not in fns:
            fails.append(f'{name} not in the linked code')
        else:
            fails += B.seqlock_shape(name, fns[name])
    for f, lock in (('ub_key_cl0_publish', 'ub_seq_write'), ('ub_key_cl1_publish', 'ub_seq_write'),
                    ('ub_key_cl0_restart', 'ub_seq_write'), ('ub_key_cl1_restart', 'ub_seq_write'),
                    ('ub_key_cl0_read', 'ub_seq_read'), ('ub_key_cl1_read', 'ub_seq_read')):
        if f not in fns:
            fails.append(f'{f} not in the linked code')
        elif lock not in reaches(fns, f):
            fails.append(f'{f} does not go through {lock}')
    return fails
