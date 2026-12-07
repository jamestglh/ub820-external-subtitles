"""build.py's one-owner rule for stateful headers (state_owner_failures, header_state).

A header is stateful in a payload when one of its units defines a mutable variable with static storage declared
in it (DWARF of the unit compiled again with -g); each stateful header is read by exactly one unit of the payload
(the units' dependency files). Fixtures, compiled for ARM with the payload's flags as build.py compiles them:
  1. one header's state written by unit A and read by unit B under -Os (GCC elides the storage in both: the
     variable is named by both, located by neither): refused;
  2. a header's static __thread variable, at file scope and as a function's static local: refused, and the
     ARM32 TLS relocations (R_ARM_TLS_LDO32) in the debug sections do not stop the reader;
  3. a header's inline function with a static local, used by two units, and one unit only writing it while another
     only reads it (-Os would elide it in both; the evidence is compiled at -O0): refused;
  4. a second unit that includes the stateful header and uses nothing of it: refused;
  5. the same const table and a const table of pointers in two units, and a header with only functions: allowed;
  6. one owner per header: allowed.
Then the real engine payload's units (module.json), compiled with -g and their dependency files as build.py
compiles them: clean. Run by tests/run_tests.py (job state_owner_test)."""
import shlex
import sys
import tempfile
from pathlib import Path

SRC = next(p for p in Path(__file__).resolve().parents if (p / 'build.py').is_file())
sys.path.insert(0, str(SRC))
import build as B  # noqa: E402
import buildkit as K  # noqa: E402

FLAGS = ['-shared', '-fPIC', '-nostdlib', '-fno-stack-protector', *B.CFLAGS, *B.STATE_FLAGS]   # as build.py compiles the evidence
fails = []


def compile_units(tmp, name, files, units):
    """Write files (name -> text) into tmp/name, compile each unit with -g -MD; [(unit, object, depfile)]."""
    d = Path(tmp) / name
    d.mkdir()
    for f, text in files.items():
        (d / f).write_text(text, newline='\n')
    out = []
    for u in units:
        o, dep = d / (u + '.o'), d / (u + '.d')
        B.run(['bash', '-c', ' '.join(shlex.quote(a) for a in ['arm-linux-gnueabihf-gcc', '-std=gnu11', *FLAGS, *B.include_flags(),
                                                              '-I' + B.linux(d), '-MD', '-MF', B.linux(dep), '-c', B.linux(d / u),
                                                              '-o', B.linux(o)])], f'state-owner-{name}.log')
        out.append((u, o, dep))
    return d, out


def failures(d, units):
    """state_owner_failures over fixture units, their headers named from the fixture's own folder."""
    wroot = K.wsl(d)
    state, readers = {}, {}
    for _, obj, _ in units:
        for h, n in B.header_state(obj, wroot):
            state.setdefault(h, set()).add(n)
    for src, _, dep in units:
        for path in K.depfile_paths(Path(dep).read_text()):
            p = K.project_path(path, wroot)
            if p in state and src not in readers.setdefault(p, []):
                readers[p].append(src)
    return {h: r for h, r in readers.items() if len(r) > 1}, state


CASES = [
    ('split', 'refused', {'flag.h': 'static int flag;\n',
                          'a.c': '#include "flag.h"\nvoid w(void) { flag = 1; }\n',
                          'b.c': '#include "flag.h"\nint r(void) { return flag; }\n'}, ['a.c', 'b.c'], 'flag.h'),
    ('tls', 'refused', {'tls.h': 'static __thread int tls_var;\n'
                                 'static inline int tls_next(void) { static __thread int t2; return ++t2 + tls_var; }\n',
                        'a.c': '#include "tls.h"\nint a(void) { return tls_next(); }\n',
                        'b.c': '#include "tls.h"\nvoid b(void) { tls_var = 3; }\n'}, ['a.c', 'b.c'], 'tls.h'),
    ('local', 'refused', {'count.h': 'static inline unsigned next(void) { static unsigned serial; return ++serial; }\n',
                          'a.c': '#include "count.h"\nunsigned a(void) { return next(); }\n',
                          'b.c': '#include "count.h"\nunsigned b(void) { return next() + 1; }\n'}, ['a.c', 'b.c'], 'count.h'),
    # a header function's static local that one unit only writes and another only reads
    ('local-split', 'refused', {'st.h': 'static inline int st(int set) { static int s; if (set) { s = set; return 0; } return s; }\n',
                                'a.c': '#include "st.h"\nvoid a(void) { (void)st(1); }\n',
                                'b.c': '#include "st.h"\nint b(void) { return st(0); }\n'}, ['a.c', 'b.c'], 'st.h'),
    ('unused', 'refused', {'obs.h': 'static int seen;\nstatic inline void see(void) { seen++; }\n',
                           'a.c': '#include "obs.h"\nvoid a(void) { see(); }\nint a2(void) { return seen; }\n',
                           'b.c': '#include "obs.h"\nint b(void) { return 7; }\n'}, ['a.c', 'b.c'], 'obs.h'),
    ('const', 'allowed', {'tab.h': 'static const int tab[4] = {1, 2, 3, 4};\n'
                                   'static int f1(void) { return 1; }\n'
                                   'static int (*const fns[1])(void) = {f1};\n'
                                   'static inline int pure(int x) { return x * 3; }\n',
                          'a.c': '#include "tab.h"\nint a(int i) { return tab[i & 3] + fns[0]() + pure(i); }\n',
                          'b.c': '#include "tab.h"\nint b(int i) { return tab[i & 3] + fns[0]() + pure(i); }\n'}, ['a.c', 'b.c'], None),
    ('owner', 'allowed', {'own.h': 'static int owned;\nstatic inline void bump(void) { owned++; }\n',
                          'pure.h': 'static inline int twice(int x) { return 2 * x; }\n',
                          'a.c': '#include "own.h"\n#include "pure.h"\nvoid a(void) { bump(); }\nint a2(void) { return owned; }\n',
                          'b.c': '#include "pure.h"\nint b(int x) { return twice(x); }\n'}, ['a.c', 'b.c'], None),
]
done = []
with tempfile.TemporaryDirectory(prefix='state-owner-', dir=B.BUILD if B.BUILD.is_dir() else None) as tmp:
    for name, want, files, units, header in CASES:
        try:
            d, built = compile_units(tmp, name, files, units)
            twice, state = failures(d, built)
        except Exception as e:   # a reader that stops (an unsupported relocation) fails the case too
            fails.append(f'{name}: {type(e).__name__}: {e}')
            continue
        if want == 'refused' and header not in twice:
            fails.append(f'{name}: {header} not refused (stateful: {sorted(state)}; readers twice: {twice})')
        if want == 'allowed' and twice:
            fails.append(f'{name}: refused {twice}')
        done.append(name)
    # the real engine payload, as build.py compiles it
    real = 'not run'
    try:
        srcs = B.payload_sources('external_subtitles', 'engine')
        d = Path(tmp) / 'engine'
        d.mkdir()
        units = []
        for i, (s, n) in enumerate(zip(srcs, K.depfile_names(srcs))):
            o, dep = d / f'{i}.o', d / n
            B.run(['bash', '-c', ' '.join(shlex.quote(a) for a in ['arm-linux-gnueabihf-gcc', *FLAGS, *B.include_flags(), '-MD', '-MF',
                                                                  B.linux(dep), '-c', B.linux(B.ROOT / s), '-o', B.linux(o)])],
                  'state-owner-engine.log')
            units.append((s, o, dep))
        got = B.state_owner_failures(units)
        stateful = sorted({h for _, o, _ in units for h, _ in B.header_state(o, K.wsl(B.ROOT))})
        if got:
            fails.append(f'the engine payload: {got}')
        if not stateful:
            fails.append('the engine payload: no stateful header found (the reader sees nothing)')
        real = f'the engine payload ({len(srcs)} units, {len(stateful)} stateful headers) clean'
    except Exception as e:
        fails.append(f'the engine payload: {type(e).__name__}: {e}')

print('state_owner_test ' + (f'passed ({", ".join(done)}; {real})' if not fails else 'FAILED: ' + '; '.join(fails)))
sys.exit(1 if fails else 0)
