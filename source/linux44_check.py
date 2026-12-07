"""Linked-syscall check: no Helper artifact may call a syscall the player's kernel lacks.

The player runs Linux 4.4.8 (arm64) with 32-bit user space. Its AArch32 table
(compat_sys_call_table) has 390 entries: el0_svc_compat loads sc_nr = 0x186 in the
1.82 and 1.85 kernels (decoded/MAIN/fma4-kernel-uncompressed.bin). A higher number,
other than the ARM private calls compat_arm_syscall serves (0xf0001..0xf0005), reaches
do_ni_syscall: ENOSYS, and "<comm>[pid]: syscall N" with a register dump on the console
and in dmesg. glibc 2.39 (the static engage) tries statx (397), rseq (398) and the time64
calls (403...) first; platform/os/linux44.c replaces or turns those off (platform/os/linux44.h).

A call site is an `svc 0` (number in r7, any condition), a direct call or branch to
glibc's __libc_do_syscall (number in ip) or to syscall() (number in r0; syscall@plt in a
payload), also through a linker veneer. Its numbers are every constant that can reach
that register on any path inside the function: backwards over fall-through and every
direct branch into the path, a conditional write adding its value to what was there
(mov, movw/movt, a pc-relative literal word, a register copy; a call clobbers r0-r3/ip,
except __libc_do_syscall, which keeps ip). A number the kernel lacks fails, unless GATED
names the site with a condition this artifact is checked to meet; a site whose numbers
are not all known constants fails unless NOT_CONSTANT names its function. An indirect
call (blx rN) is not seen here: run_tests.py traces the helper's code under qemu-arm for
that. objdump needs the artifact's symbols (engage.full, not engage).

  python linux44_check.py <objdump -d output> <elf> [label]   (exit 1 on a finding)
"""
import re
import struct
import sys

FIRST_UNKNOWN = 390          # 4.4.8 __NR_compat_syscalls (sc_nr 0x186); platform/os/linux44.h
ARM_PRIVATE = {0xf0001: 'breakpoint', 0xf0002: 'cacheflush', 0xf0003: 'usr26', 0xf0004: 'usr32',
               0xf0005: 'set_tls'}     # 4.4's compat_arm_syscall
NAMES = {390: 'mlock2', 391: 'copy_file_range', 392: 'preadv2', 393: 'pwritev2',
         394: 'pkey_mprotect', 395: 'pkey_alloc', 396: 'pkey_free', 397: 'statx', 398: 'rseq',
         399: 'io_pgetevents', 403: 'clock_gettime64', 404: 'clock_settime64',
         405: 'clock_adjtime64', 406: 'clock_getres_time64', 407: 'clock_nanosleep_time64',
         408: 'timer_gettime64', 409: 'timer_settime64', 410: 'timerfd_gettime64',
         411: 'timerfd_settime64', 412: 'utimensat_time64', 413: 'pselect6_time64',
         414: 'ppoll_time64', 416: 'io_pgetevents_time64', 417: 'recvmmsg_time64',
         418: 'mq_timedsend_time64', 419: 'mq_timedreceive_time64', 420: 'semtimedop_time64',
         421: 'rt_sigtimedwait_time64', 422: 'futex_time64', 423: 'sched_rr_get_interval_time64',
         424: 'pidfd_send_signal', 434: 'pidfd_open', 435: 'clone3', 436: 'close_range',
         437: 'openat2', 439: 'faccessat2', 441: 'epoll_pwait2', 451: 'cachestat', 452: 'fchmodat2'}
RSEQ_OFF, RANGE32 = 'rseq_off', 'range32'
RSEQ_TUNABLE = b'GLIBC_TUNABLES=glibc.pthread.rseq=0\0'
# (function, number): the condition that keeps the call from being made on the player.
GATED = {
    # main thread: TUNABLE_GET (rseq), off when glibc's start-up runs platform/os/linux44.c's wrapper
    # (not when the kernel starts engage with AT_SECURE: it is not set-id, and the player has
    # no LSM that would set it)
    ('__tls_init_tp', 398): RSEQ_OFF,
    # No thread start is gated: pthread_create would also bring clone3 (435), tried first
    # by glibc's __clone_internal, and start_thread's rseq; neither is linked today.
    # glibc's own in_int32_t_range test (cmp hi, lo, asr #31): futex_time64 only for a
    # deadline whose seconds do not fit 32 bits; every other wait is futex (240)
    ('__futex_abstimed_wait_common', 422): RANGE32,
    ('__futex_lock_pi64', 422): RANGE32,
}
# Functions whose syscall number is not a constant at the site, and why that is fine.
NOT_CONSTANT = {
    '__libc_do_syscall': 'forwarder: its callers are sites',
    'syscall': 'forwarder: its callers are sites',
}
REGISTER = {'svc': 'r7', 'do_syscall': 'ip', 'syscall': 'r0'}
SITE_CALLS = {'libc_do_syscall': 'do_syscall', 'syscall': 'syscall', 'syscall@plt': 'syscall'}
BUDGET = 20000               # backward steps per site before the number counts as unknown

FUNC = re.compile(r'^([0-9a-f]+) <(.+)>:$')
INSN = re.compile(r'^\s*([0-9a-f]+):\s+(\S+)(?:\s+(.*))?$')
TARGET = re.compile(r'\b([0-9a-f]+) <([^>]+)>$')
COND = '(eq|ne|cs|hs|cc|lo|mi|pl|vs|vc|hi|ls|ge|lt|gt|le|al)'
BRANCH = re.compile(rf'^b(l|lx|x)?{COND}?(\.n|\.w)?$')
CALLER_SAVED = {'r0', 'r1', 'r2', 'r3', 'ip', 'lr'}
NO_WRITE = ('str', 'stm', 'push', 'cmp', 'cmn', 'tst', 'teq', 'vst', 'vpush', 'pld', 'pli', 'cb', 'it',
            'svc', 'nop', 'dmb', 'dsb', 'isb', 'mcr', 'vcmp', 'vmsr', 'udf', 'bkpt')
ALIAS = {'fp': 'r11', 'sl': 'r10', 'sb': 'r9', 'r12': 'ip'}


def split(mnem):
    """(operation, condition or '') of a mov/movw/movt/ldr/svc/branch mnemonic."""
    m = re.match(rf'^(movw|movt|movs|mov|mvns|mvn|ldr|svc|blx|bl|bx|b){COND}?(\.n|\.w)?$', mnem)
    if not m:
        return mnem.split('.')[0], ''
    return m.group(1), '' if m.group(2) in (None, 'al') else m.group(2)


def registers(ops):
    return [ALIAS.get(r, r) for r in re.findall(r'\b(r\d+|ip|fp|sl|sb|lr|sp|pc)\b', ops.split('@')[0])]


def writes(mnem, ops, reg):
    """Whether this instruction can change reg (an unknown form counts as a write)."""
    if not ops or BRANCH.match(mnem) or mnem.startswith(NO_WRITE):
        return False
    regs = registers(ops)
    if mnem.startswith(('pop', 'ldm')):
        return reg in regs[(0 if mnem.startswith('pop') else 1):]
    if mnem.startswith(('ldrd', 'ldrexd', 'umull', 'smull', 'umlal', 'smlal', 'vmov')):
        return reg in regs[:2]
    return bool(regs) and regs[0] == reg


def ends_flow(mnem, ops):
    """Execution never falls through to the next instruction."""
    op, cond = split(mnem)
    if cond:
        return False
    return op in ('b', 'bx') or mnem.startswith('udf') or (mnem.startswith(('pop', 'ldm')) and 'pc' in registers(ops))


def target(ops):
    m = TARGET.search(ops or '')
    return (int(m.group(1), 16), m.group(2)) if m else (None, None)


def site_kind(name):
    """'do_syscall' / 'syscall' for a call target (a veneer to one too), else None."""
    if not name or '+' in name:
        return None
    return SITE_CALLS.get(re.sub(r'_veneer$', '', name).lstrip('_'))


class Image:
    def __init__(self, data):
        self.data, self.loads = data, []
        if data[:6] != b'\x7fELF\x01\x01':
            raise ValueError('expected a little-endian ELF32 file')
        phoff = struct.unpack_from('<I', data, 28)[0]
        size, count = struct.unpack_from('<HH', data, 42)
        for i in range(count):
            kind, off, va, _, filesz = struct.unpack_from('<IIIII', data, phoff + i * size)
            if kind == 1:
                self.loads.append((va, off, filesz))

    def word(self, va):
        for start, off, size in self.loads:
            if start <= va and va + 4 <= start + size:
                return struct.unpack_from('<I', self.data, off + va - start)[0]
        return None


class Flow:
    """Backward value sets of one register in one function."""

    def __init__(self, insns, image):
        self.insns, self.image = insns, image
        at = {addr: i for i, (addr, _, _) in enumerate(insns)}
        self.preds = [[] for _ in insns]
        for i, (_, mnem, ops) in enumerate(insns):
            if i + 1 < len(insns) and not ends_flow(mnem, ops):
                self.preds[i + 1].append(i)
            op, _ = split(mnem)
            dest, _ = target(ops)
            if op in ('b',) and dest in at:          # a jump inside this function (not a call)
                self.preds[at[dest]].append(i)

    def before(self, i, reg):
        """Numbers reg can hold when insns[i] starts, or None if one of them is unknown."""
        self.steps = 0
        found = self._before(i, reg, set())
        return found if found else None

    def _transparent(self, p, reg):
        """insns[p] leaves reg as it was (and is no call that clobbers it)."""
        _, mnem, ops = self.insns[p]
        if split(mnem)[0] in ('bl', 'blx'):
            return reg not in CALLER_SAVED or (reg == 'ip' and site_kind(target(ops)[1]) == 'do_syscall')
        return not writes(mnem, ops, reg)

    def _before(self, i, reg, visiting):
        path = []                             # straight-line code walked without recursion
        try:
            while True:
                key = (i, reg)
                if key in visiting:
                    return frozenset()        # a loop adds no value of its own
                self.steps += 1
                if self.steps > BUDGET or not self.preds[i]:
                    return None               # the function entry: whatever the caller passed
                visiting.add(key)
                path.append(key)
                if len(self.preds[i]) == 1 and self._transparent(self.preds[i][0], reg):
                    i = self.preds[i][0]
                    continue
                out = set()
                for p in self.preds[i]:
                    v = self._before(p, reg, visiting) if self._transparent(p, reg) else self._effect(p, reg, visiting)
                    if v is None:
                        return None
                    out |= v
                return frozenset(out)
        finally:
            visiting.difference_update(path)

    def _effect(self, p, reg, visiting):
        """Numbers in reg after insns[p], given what reaches it."""
        _, mnem, ops = self.insns[p]
        op, cond = split(mnem)
        if op in ('bl', 'blx'):
            return None                       # a call that clobbers reg
        imm = re.match(r'\s*\S+,\s*#(-?\d+)', ops)
        copy = re.match(r'\s*\S+,\s*(r\d+|ip|fp|sl|sb|lr)\s*$', ops)
        lit = re.search(r'\[pc, #-?\d+\]\s*@\s*\(?(?:0x)?([0-9a-f]+)', ops)
        if op == 'movt' and imm:
            low = self._before(p, reg, visiting)
            value = None if low is None else {(x & 0xffff) | (int(imm.group(1)) & 0xffff) << 16 for x in low}
        elif op in ('mov', 'movs', 'movw') and imm:
            value = {int(imm.group(1)) & 0xffffffff}
        elif op in ('mov', 'movs') and copy:
            value = self._before(p, ALIAS.get(copy.group(1), copy.group(1)), visiting)
        elif op == 'ldr' and lit:
            word = self.image.word(int(lit.group(1), 16))
            value = None if word is None else {word}
        else:
            return None
        if value is None:
            return None
        if cond:                              # not taken: the value from before stays
            before = self._before(p, reg, visiting)
            return None if before is None else frozenset(value) | before
        return frozenset(value)


def parse(dump):
    """{function: [(address, mnemonic, operands)]} in file order."""
    funcs, func = {}, None
    for line in dump.splitlines():
        m = FUNC.match(line)
        if m:
            func = m.group(2)
            funcs.setdefault(func, [])
            continue
        m = INSN.match(line)
        if m and func is not None:
            funcs[func].append((int(m.group(1), 16), m.group(2), m.group(3) or ''))
    return funcs


def calls(insns):
    """[name] of every function this one calls or branches to, once per instruction."""
    out = []
    for _, mnem, ops in insns:
        _, name = target(ops)
        if name and BRANCH.match(mnem):
            out.append(name)
    return out


def sites(funcs, image):
    """[(function, address, kind, numbers or None)] for every syscall site."""
    found = []
    for func, insns in funcs.items():
        flow = None
        for i, (addr, mnem, ops) in enumerate(insns):
            op, _ = split(mnem)
            kind = None
            if op == 'svc' and ops.strip().lstrip('#') in ('0', '0x0', '0x00000000'):
                kind = 'svc'
            elif BRANCH.match(mnem):
                kind = site_kind(target(ops)[1])
            if kind:
                flow = flow or Flow(insns, image)
                found.append((func, addr, kind, flow.before(i, REGISTER[kind])))
    return found


def rseq_off(funcs, elf_bytes):
    """glibc's start-up calls platform/os/linux44.c's __wrap___tunables_init instead of __tunables_init,
    which nothing else calls; the wrapper calls the original twice (the process environment,
    then the setting) and the setting is in the file."""
    starts = [f for f in funcs if f.startswith('__libc_start_main')]
    wrapped = any('__wrap___tunables_init' in calls(funcs[f]) for f in starts)
    direct = [f for f, insns in funcs.items() if f != '__wrap___tunables_init' and '__tunables_init' in calls(insns)]
    twice = calls(funcs.get('__wrap___tunables_init', [])).count('__tunables_init') >= 2
    return wrapped and twice and not direct and RSEQ_TUNABLE in elf_bytes


def range32(insns):
    """glibc's in_int32_t_range: a compare of the high word with the low word's sign."""
    return any(m.startswith('cmp') and 'asr #31' in ops for _, m, ops in insns)


def unknown(nr):
    return nr >= FIRST_UNKNOWN and nr not in ARM_PRIVATE


def problems(funcs, found, elf_bytes=b''):
    out, rseq = [], None
    for func, addr, kind, numbers in found:
        if numbers is None:
            if func not in NOT_CONSTANT:
                out.append(f'{func} {addr:#x}: {kind} with a number that is not a known constant on every path')
            continue
        for nr in sorted(numbers):
            if not unknown(nr):
                continue
            gate = GATED.get((func, nr))
            if gate == RSEQ_OFF:
                rseq = rseq_off(funcs, elf_bytes) if rseq is None else rseq
                if rseq:
                    continue
            if gate == RANGE32 and range32(funcs[func]):
                continue
            why = ' (rseq stays on: link platform/os/linux44.c with -Wl,--wrap=__tunables_init)' if gate == RSEQ_OFF else ''
            out.append(f'{func} {addr:#x}: syscall {nr} ({NAMES.get(nr, "unknown")}) is not in the Linux 4.4 table{why}')
    return out


def check(dump, elf_bytes, label, require_sites=True):
    """Raises ValueError listing every finding; returns a one-line summary."""
    funcs = parse(dump)
    found = sites(funcs, Image(elf_bytes))
    if require_sites and not found:
        raise ValueError(f'{label}: no syscall site found (objdump output without symbols?)')
    bad = problems(funcs, found, elf_bytes)
    if bad:
        raise ValueError(f'{label}: {len(bad)} call(s) the 4.4 kernel lacks (each prints a register dump):\n  ' + '\n  '.join(bad))
    gated = sorted({f'{NAMES[nr]} in {func}' for func, _, _, ns in found if ns for nr in ns if unknown(nr)})
    return f'{label}: {len(found)} syscall sites, none the 4.4 kernel lacks' + (f' (gated: {", ".join(gated)})' if gated else '')


if __name__ == '__main__':
    if len(sys.argv) < 3:
        raise SystemExit(__doc__)
    try:
        print(check(open(sys.argv[1], encoding='utf-8', errors='replace').read(),
                    open(sys.argv[2], 'rb').read(), sys.argv[3] if len(sys.argv) > 3 else sys.argv[2], require_sites=False))
    except ValueError as e:
        raise SystemExit(str(e))
