"""build.py's one sequence-lock barrier gate (BARRIERS, seqlock_shape, barrier_failures).

1. The table has exactly one entry, platform/os/seqlock.h with ub_seq_write and ub_seq_read: every user
   (bdplay's clock, Draw box and observer, the key lease's CL0/CL1) publishes and reads through them.
2. seqlock_shape on hand-written Thumb-2 listings: the shapes the compiler emits pass, and each missing
   fence or sequence access, or a closing access to another word, fails.
3. The real header compiled for ARM as a payload is (-shared -fPIC -nostdlib, build.py's CFLAGS): both
   functions are functions there and pass barrier_failures; the same unit with its fences compiled out fails
   both (the negative control: the gate sees the fences of the real code, not a pattern that always holds).
The gate itself runs on every linked payload that reads seqlock.h (build.py). Run by tests/run_tests.py (job
seqlock_gate_test)."""
import shlex
import sys
import tempfile
from pathlib import Path

SRC = next(p for p in Path(__file__).resolve().parents if (p / 'build.py').is_file())
sys.path.insert(0, str(SRC))
import build as B  # noqa: E402

fails = []
if B.BARRIERS != {'platform/os/seqlock.h': {'ub_seq_write': 'shape', 'ub_seq_read': 'shape'}} or B.SEQLOCK != 'platform/os/seqlock.h':
    fails.append(f'BARRIERS is not the one sequence lock: {B.BARRIERS}')

W = ['push {r4, r5, lr}', 'ldr r3, [r0, #0]', 'orr.w r3, r3, #1', 'str r3, [r0, #0]', 'dmb ish',
     'ldr.w r4, [r1], #4', 'str.w r4, [r2], #4', 'cmp r1, r5', 'bne.n 3360', 'dmb ish', 'ldr r3, [r0, #0]',
     'orr.w r3, r3, #1', 'adds r3, #1', 'it eq', 'moveq r3, #2', 'str r3, [r0, #0]', 'pop {r4, r5, pc}']
R = ['push {r4, r5, r6, r7, lr}', 'ldr r4, [r0, #0]', 'dmb ish', 'cbz r4, 2e80', 'ldr.w lr, [r6], #4',
     'str.w lr, [ip, #4]!', 'bne.n 2e58', 'dmb ish', 'ldr r6, [r0, #0]', 'cmp r4, r6', 'pop {r4, r5, r6, r7, pc}']


def without(seq, i):
    return seq[:i] + seq[i + 1:]


def at(seq, i, ins):
    return seq[:i] + [ins] + seq[i + 1:]


cases = [('writer as emitted', 'ub_seq_write', W, True), ('reader as emitted', 'ub_seq_read', R, True),
         ('writer without the opening fence', 'ub_seq_write', without(W, 4), False),
         ('writer without the closing fence', 'ub_seq_write', without(W, 9), False),
         ('writer without the odd store', 'ub_seq_write', without(W, 3), False),
         ('writer without the even store', 'ub_seq_write', without(W, 15), False),
         ('writer closing on another word', 'ub_seq_write', at(W, 15, 'str r3, [r0, #4]'), False),
         ('reader without the acquire fence', 'ub_seq_read', without(R, 2), False),
         ('reader without the copy fence', 'ub_seq_read', without(R, 7), False),
         ('reader without the second sequence load', 'ub_seq_read', without(R, 8), False),
         ('reader re-reading another word', 'ub_seq_read', at(R, 8, 'ldr r6, [r0, #8]'), False),
         ('writer with store-only fences', 'ub_seq_write', at(at(W, 4, 'dmb ishst'), 9, 'dmb ishst'), False),
         ('reader with load-only fences', 'ub_seq_read', at(at(R, 2, 'dmb ishld'), 7, 'dmb ishld'), False),
         ('reader with a byte sequence load', 'ub_seq_read', at(at(R, 1, 'ldrb r4, [r0, #0]'), 8, 'ldrb r6, [r0, #0]'), False),
         ('writer with byte sequence stores', 'ub_seq_write', at(at(W, 3, 'strb r3, [r0, #0]'), 15, 'strb r3, [r0, #0]'), False),
         ('reader on the wrong argument', 'ub_seq_read', at(at(R, 1, 'ldr r4, [r1, #0]'), 8, 'ldr r6, [r1, #0]'), False),
         ('reader on a copy of the first argument', 'ub_seq_read', ['mov r5, r0'] + at(at(R, 1, 'ldr r4, [r5, #0]'), 8, 'ldr r6, [r5, #0]'), True)]
# a regression: the base of the sequence word rewritten between its two accesses
cases += [('writer whose base r0 is rewritten between', 'ub_seq_write', W[:8] + ['ldr r0, [r5, #0]'] + W[8:], False),
          ('reader whose base r0 is rewritten by a pair load between', 'ub_seq_read', R[:4] + ['ldrd r0, r1, [r6, #0]'] + R[4:], False)]
for what, name, ins, ok in cases:
    got = not B.seqlock_shape(name, ins)
    if got != ok:
        fails.append(f'{what}: {"passed" if got else "failed"} {B.seqlock_shape(name, ins)}')

# a writer specialised to one lock (its PC-relative base, as GCC emits bdplay's observer copy): resolved to one absolute
# address it passes; a pair load that rewrites the base register after its resolution makes the closing store another
# address, refused
SPEC_LISTING = [(0x9ee8, 'ldr r0, [pc, #56] @ (9f24 <ub_seq_write+0x3c>)'), (0x9eea, 'add r0, pc'),
                (0x9eec, 'ldr.w r3, [r0, #328] @ 0x148'), (0x9ef0, 'orr.w r3, r3, #1'), (0x9ef4, 'str.w r3, [r0, #328] @ 0x148'),
                (0x9ef8, 'movs r3, #0'), (0x9efa, 'dmb ish'), (0x9efe, 'ldr r0, [r2, r3]'), (0x9f00, 'str r0, [r1, r3]'),
                (0x9f02, 'adds r3, #4'), (0x9f04, 'cmp r3, #32'), (0x9f06, 'bne.n 9efe <ub_seq_write+0x16>'),
                (0x9f08, 'ldr r2, [pc, #28] @ (9f28 <ub_seq_write+0x40>)'), (0x9f0a, 'dmb ish'), (0x9f0e, 'add r2, pc'),
                (0x9f10, 'ldr.w r3, [r2, #328] @ 0x148'), (0x9f14, 'orr.w r3, r3, #1'), (0x9f18, 'adds r3, #1'), (0x9f1a, 'it eq'),
                (0x9f1c, 'moveq r3, #2'), (0x9f1e, 'str.w r3, [r2, #328] @ 0x148'), (0x9f22, 'bx lr'),
                (0x9f24, '.word 0x00027c62'), (0x9f28, '.word 0x00027c3e')]


def listing(rows):
    return '\n'.join(f'{a:8x}:\t0000      \t' + t.replace(' ', '\t', 1) for a, t in rows)


spec_ok = B.seqlock_shape('ub_seq_write', B.listing_instructions(listing(SPEC_LISTING)))
clobbered = [r if r[0] != 0x9f1e else (0x9f1e, 'ldrd r2, r4, [r1, #0]') for r in SPEC_LISTING] + [(0x9f20, 'str.w r3, [r2, #328] @ 0x148')]
clobbered.sort(key=lambda r: r[0])
spec_bad = B.seqlock_shape('ub_seq_write', B.listing_instructions(listing(clobbered)))
if spec_ok:
    fails.append(f'a specialised writer with one absolute sequence word fails: {spec_ok}')
if not spec_bad:
    fails.append('a specialised writer whose base is rewritten by a pair load before its closing store passes')

# the real header, compiled as a payload is
UNIT = r'''#include "platform/os/seqlock.h"
uint32_t gate_seq, gate_words[4];
void gate_publish(const uint32_t *w) { ub_seq_write(&gate_seq, gate_words, w, 4); }
int gate_read(uint32_t *w) { return ub_seq_read(&gate_seq, gate_words, w, 4, 0); }
'''
real = 'not run'
with tempfile.TemporaryDirectory(prefix='seqlock-gate-', dir=B.BUILD if B.BUILD.is_dir() else None) as tmp:
    unit = Path(tmp) / 'seqlock_unit.c'
    unit.write_text(UNIT, newline='\n')
    flags = ['-shared', '-fPIC', '-nostdlib', '-fno-stack-protector', *B.CFLAGS, *B.include_flags()]
    results = {}
    for label, extra in (('fenced', []), ('nofence', ['-D__atomic_thread_fence(x)=((void)0)'])):
        so = Path(tmp) / f'{label}.so'
        try:
            B.run(['bash', '-c', ' '.join(shlex.quote(a) for a in ['arm-linux-gnueabihf-gcc', '-std=gnu11', *flags, *extra,
                                                                    B.linux(unit), '-o', B.linux(so)])], f'seqlock-gate-{label}.log')
            results[label] = B.barrier_failures(f'seqlock-gate-{label}', so, B.SEQLOCK)
        except RuntimeError as e:
            fails.append(f'{label}: the unit did not build: {e}')
    if 'fenced' in results and results['fenced']:
        fails.append(f'the real seqlock.h fails its gate: {results["fenced"]}')
    if 'nofence' in results and len(results['nofence']) != 2:
        fails.append(f'negative control: seqlock.h without fences gave {results["nofence"]}, want both functions failing')
    real = 'the real header on ARM passes, without fences both functions fail'
    # two units of one payload, each with its own copy of the functions (bdplay's clock and observer units): the
    # gate finds every copy by the symbol table and checks each on its own address range (objdump's
    # --disassemble=name prints only the first); the second copy without fences fails, the first stays clean
    units = {'one': UNIT, 'two': UNIT.replace('gate_', 'other_')}
    objs = {}
    try:
        for k, (label, extra) in enumerate((('one', []), ('two', ['-D__atomic_thread_fence(x)=((void)0)']))):
            src, obj = Path(tmp) / f'unit_{label}.c', Path(tmp) / f'unit_{label}.o'
            src.write_text(units[label], newline='\n')
            B.run(['bash', '-c', ' '.join(shlex.quote(a) for a in ['arm-linux-gnueabihf-gcc', '-std=gnu11', *flags, *extra, '-c',
                                                                    B.linux(src), '-o', B.linux(obj)])], 'seqlock-gate-two.log')
            objs[label] = obj
        for order in (('one', 'two'), ('two', 'one')):
            so = Path(tmp) / ('two-units-' + '-'.join(order) + '.so')
            B.run(['bash', '-c', ' '.join(shlex.quote(a) for a in ['arm-linux-gnueabihf-gcc', *flags, *[B.linux(objs[o]) for o in order],
                                                                    '-o', B.linux(so)])], 'seqlock-gate-two.log')
            copies = B.function_copies(so, 'ub_seq_write')[0]
            got = B.barrier_failures('seqlock-gate-two', so, B.SEQLOCK)
            if len(copies) != 2:
                fails.append(f'two units ({order}): {len(copies)} copies of ub_seq_write found, want 2')
            if len(got) != 2 or not all('of 2' in g for g in got):
                fails.append(f'two units ({order}): the unfenced copy is not refused on its own: {got}')
        # a compiler clone of a checked function is refused (its shape is not the function's own)
        clone = Path(tmp) / 'clone.c'
        clone.write_text(UNIT + 'void clone_body(void) __asm__("ub_seq_write.isra.0");\nvoid clone_body(void) {}\n', newline='\n')
        so = Path(tmp) / 'clone.so'
        B.run(['bash', '-c', ' '.join(shlex.quote(a) for a in ['arm-linux-gnueabihf-gcc', '-std=gnu11', *flags, B.linux(clone),
                                                                '-o', B.linux(so)])], 'seqlock-gate-clone.log')
        got = B.barrier_failures('seqlock-gate-clone', so, B.SEQLOCK)
        if not any('clones' in g and 'ub_seq_write.isra.0' in g for g in got):
            fails.append(f'a clone ub_seq_write.isra.0 is not refused: {got}')
        real += '; two units: each copy checked by its own symbol, the unfenced one refused in either link order; a clone refused'
        # a unit whose one lock is the only argument any caller passes (bdplay's observer, host_rt.c): the compiler
        # specialises the body to that address (constant propagation, which noclone allows); the gate reads the
        # PC-relative base as one absolute address, passes it with its fences and refuses it without
        SPEC = ('#include <string.h>\n#include "platform/os/seqlock.h"\nstatic struct { uint32_t seq; uint32_t w[8]; } box;\n'
                'void spec_publish(const uint32_t *v) { uint32_t c[8]; memcpy(c, v, sizeof c); ub_seq_write(&box.seq, box.w, c, 8); }\n'
                'int spec_read(uint32_t *v) { return ub_seq_read(&box.seq, box.w, v, 8, 0); }\n')
        spec = Path(tmp) / 'spec.c'
        spec.write_text(SPEC, newline='\n')
        got = {}
        for label, extra in (('fenced', []), ('nofence', ['-D__atomic_thread_fence(x)=((void)0)'])):
            so = Path(tmp) / f'spec-{label}.so'
            B.run(['bash', '-c', ' '.join(shlex.quote(a) for a in ['arm-linux-gnueabihf-gcc', '-std=gnu11', *flags, *extra, B.linux(spec),
                                                                    '-o', B.linux(so)])], 'seqlock-gate-spec.log')
            got[label] = B.barrier_failures('seqlock-gate-spec', so, B.SEQLOCK)
            if label == 'fenced':
                a, n = B.function_copies(so, 'ub_seq_write')[0][0]
                body = B.listing_instructions(B.run(['arm-linux-gnueabihf-objdump', '-d', f'--start-address={a:#x}', f'--stop-address={a + n:#x}',
                                                     B.linux(so)], 'seqlock-gate-spec.log'))
                if not any('[abs0x' in x for x in body):
                    fails.append(f'the specialised fixture was not specialised by this compiler: {body}')
        if got['fenced'] or len(got['nofence']) != 2:
            fails.append(f'a specialised copy: fenced {got["fenced"]} (want none), unfenced {got["nofence"]} (want both)')
        real += '; a copy specialised to its one lock: the PC-relative word passes with its fences and is refused without'
    except RuntimeError as e:
        fails.append(f'two units: did not build: {e}')

print('seqlock_gate_test ' + (f'passed (one BARRIERS entry; {len(cases)} listings: both shapes, every missing fence and '
                              f'sequence access, a closing access to another word; {real})'
                              if not fails else 'FAILED: ' + '; '.join(fails)))
sys.exit(1 if fails else 0)
