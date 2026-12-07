"""linux44_check.py on hand-written objdump text: what counts as a site, how its number
is found, and the gates. The real-binary half (glibc's own statx, rseq and clock_gettime64
sites found without platform/os/linux44.c, none with it) is run_tests.py's linux44_guard."""
import struct
import sys
from pathlib import Path

# source/: the nearest directory above with build.py (the test's own depth may change)
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if (p / 'build.py').is_file())))
import linux44_check as L


def elf(words=None, tail=b''):
    """A minimal ELF32 with one PT_LOAD at 0x1000 holding words {address: value}, then tail."""
    words = words or {}
    body = bytearray(0x200)
    for va, value in words.items():
        struct.pack_into('<I', body, va - 0x1000, value)
    head = bytearray(52)
    head[:6] = b'\x7fELF\x01\x01'
    struct.pack_into('<I', head, 28, 52)                 # e_phoff
    struct.pack_into('<HH', head, 42, 32, 1)             # e_phentsize, e_phnum
    ph = struct.pack('<8I', 1, 84, 0x1000, 0x1000, len(body), len(body), 5, 4)
    data = bytes(head) + ph
    return data + bytes(body) + tail


def dump(*funcs):
    out = []
    for name, lines in funcs:
        out.append(f'00001000 <{name}>:')
        out += [f'   {0x1000 + 2 * i:x}:\t{ln}' for i, ln in enumerate(lines)]
        out.append('')
    return '\n'.join(out)


START = ('__libc_start_main', ['push\t{r4, lr}', 'bl\t2000 <__wrap___tunables_init>', 'pop\t{r4, pc}'])
WRAP = ('__wrap___tunables_init', ['bl\t3000 <__tunables_init>', 'bl\t3000 <__tunables_init>', 'bx\tlr'])


def findings(text, words=None, tail=L.RSEQ_TUNABLE):
    funcs = L.parse(text)
    data = elf(words, tail)
    return L.problems(funcs, L.sites(funcs, L.Image(data)), data)


def main():
    # glibc's statx in fstatat: movw ip, then __libc_do_syscall
    bad = findings(dump(('__fstatat64_time64', ['movw\tip, #397\t@ 0x18d', 'orr.w\tr2, r6, #2048', 'bl\t31a50 <__libc_do_syscall>'])))
    assert len(bad) == 1 and 'syscall 397 (statx)' in bad[0], bad
    # a known number passes; a call between number and site clobbers ip unless it is __libc_do_syscall
    assert not findings(dump(('f', ['mov.w\tip, #240\t@ 0xf0', 'bl\t31a50 <__libc_do_syscall>', 'mov\tr0, r3', 'bl\t31a50 <__libc_do_syscall>'])))
    bad = findings(dump(('g', ['mov.w\tip, #240', 'bl\t4000 <memset>', 'bl\t31a50 <__libc_do_syscall>'])))
    assert len(bad) == 1 and 'not a known constant' in bad[0], bad
    # svc with r7; movw/movt pair (ARM private cacheflush passes, a large ordinary number fails)
    assert not findings(dump(('h', ['movw\tr7, #2', 'movt\tr7, #15', 'svc\t0'])))
    bad = findings(dump(('h', ['movs\tr7, #0', 'movw\tr7, #403', 'svc\t0'])))
    assert len(bad) == 1 and 'clock_gettime64' in bad[0], bad
    # syscall() from a payload: number in r0, through a register copy and a literal word
    bad = findings(dump(('p', ['ldr\tr3, [pc, #8]\t@ (1100 <p+0x100>)', 'mov\tr0, r3', 'blx\t1950 <syscall@plt>'])), {0x1100: 435})
    assert len(bad) == 1 and 'clone3' in bad[0], bad
    assert not findings(dump(('p', ['movs\tr0, #197', 'blx\t1950 <syscall@plt>'])))
    # a branch back into the path or a return before the site: the number is not this path's
    bad = findings(dump(('q', ['movs\tr7, #4', 'b.n\t1000 <q>', 'svc\t0'])))
    assert len(bad) == 1 and 'not a known constant' in bad[0], bad
    # forwarders may take any number
    assert not findings(dump(('__libc_do_syscall', ['push\t{r7, lr}', 'mov\tr7, ip', 'svc\t0', 'pop\t{r7, pc}'])))
    # rseq: gated only while glibc's start-up calls the wrapper, the wrapper calls the original
    # twice, nothing else calls it, and the setting is in the file
    rseq = ('__tls_init_tp', ['mov.w	ip, #398	@ 0x18e', 'bl	31a50 <__libc_do_syscall>'])
    assert not findings(dump(START, WRAP, rseq))
    bad = findings(dump(('__libc_start_main', ['bl	3000 <__tunables_init>']), rseq))
    assert len(bad) == 1 and 'rseq stays on' in bad[0], bad
    bad = findings(dump(START, WRAP, ('other', ['bl	3000 <__tunables_init>']), rseq))
    assert len(bad) == 1 and 'rseq' in bad[0], bad
    bad = findings(dump(START, ('__wrap___tunables_init', ['bl	3000 <__tunables_init>', 'bx	lr']), rseq))
    assert len(bad) == 1 and 'rseq' in bad[0], bad
    bad = findings(dump(START, WRAP, rseq), tail=b'')
    assert len(bad) == 1 and 'rseq' in bad[0], bad
    # rseq anywhere else is not gated
    bad = findings(dump(START, WRAP, ('start_thread', ['mov.w	ip, #398', 'bl	31a50 <__libc_do_syscall>'])))
    assert len(bad) == 1 and 'start_thread' in bad[0], bad
    # glibc's futex_time64 only past 2038: the named function with its in_int32_t_range test
    futex = ['cmp.w	r7, r0, asr #31', 'beq.n	1008 <x>', 'movw	ip, #422', 'bl	31a50 <__libc_do_syscall>']
    assert not findings(dump(('__futex_abstimed_wait_common', futex)))
    bad = findings(dump(('__futex_lock_pi64', futex[2:])))
    assert len(bad) == 1 and 'futex_time64' in bad[0], bad
    bad = findings(dump(('other_wait', futex)))
    assert len(bad) == 1 and 'futex_time64' in bad[0], bad
    # every path into the site counts
    # (a branch around the safe number, a predicated write, a conditional svc in ARM code)
    bad = findings(dump(('r', ['movw	r7, #397', 'cmp	r0, #0', 'bne.n	1008 <r+0x8>', 'movs	r7, #4', 'svc	0'])))
    assert len(bad) == 1 and 'statx' in bad[0], bad
    bad = findings(dump(('r', ['movw	r7, #397', 'cmp	r0, #0', 'it	eq', 'moveq	r7, #4', 'svc	0'])))
    assert len(bad) == 1 and 'statx' in bad[0], bad
    bad = findings(dump(('r', ['movw	r7, #4', 'cmp	r0, #0', 'it	ne', 'movne	r7, #398', 'svc	0'])))
    assert len(bad) == 1 and 'rseq' in bad[0], bad
    bad = findings(dump(('a', ['movw	r7, #403', 'cmp	r0, #0', 'svceq	0x00000000'])))
    assert len(bad) == 1 and 'clock_gettime64' in bad[0], bad
    # through a linker veneer, as a tail call
    bad = findings(dump(('v', ['movw	ip, #435', 'b.w	5000 <____libc_do_syscall_veneer>'])))
    assert len(bad) == 1 and 'clone3' in bad[0], bad
    # only the ARM private calls 4.4 serves; negative and out-of-range numbers fail
    assert not findings(dump(('h', ['movw	r7, #5', 'movt	r7, #15', 'svc	0'])))
    bad = findings(dump(('h', ['movw	r7, #0', 'movt	r7, #16', 'svc	0'])))
    assert len(bad) == 1 and 'unknown' in bad[0], bad
    bad = findings(dump(('h', ['mov.w	r7, #-2', 'svc	0'])))
    assert len(bad) == 1 and '4294967294' in bad[0], bad
    # an artifact without symbols has no sites: engage needs them, a payload may have none
    try:
        L.check('', elf(), 'engage')
        raise AssertionError('no sites must fail for engage')
    except ValueError as e:
        assert 'no syscall site' in str(e)
    assert 'none the 4.4 kernel lacks' in L.check('', elf(), 'payload.so', require_sites=False)
    print('linux44_check_test passed: sites, numbers, gates')


if __name__ == '__main__':
    main()
