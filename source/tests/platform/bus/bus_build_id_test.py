"""The bus build id on a tree of its own: build.py's --helper guard stops when anything
under platform/bus/, a body header registered in platform/bus/ops.h or an effective flag changed,
and lets an engage-only change through; the id is the build digest's low 32 bits (never 0); the
stamp masking of parity.py's --expect build_id treats two images differing only by the stamp as
equal. Run by tests/run_tests.py (job bus_build_id_test)."""
import re
import shutil
import sys
import tempfile
from pathlib import Path

SRC = next(p for p in Path(__file__).resolve().parents if (p / 'build.py').is_file())
sys.path.insert(0, str(SRC))
import build as B  # noqa: E402

fails = []


def check(cond, what):
    if not cond:
        fails.append(what)


def guard_ok(flags, root):
    try:
        B.helper_guard(flags, root)
        return True
    except SystemExit as e:
        check(B.BUS_ID_STALE in str(e), f'the refusal names the fix: {e}')
        return False


with tempfile.TemporaryDirectory() as t:
    root = Path(t)
    shutil.copytree(SRC / 'platform/bus', root / 'platform/bus', ignore=shutil.ignore_patterns('__pycache__'))
    (root / 'platform/supervisor').mkdir(parents=True)
    shutil.copy(SRC / 'platform/supervisor/core.c', root / 'platform/supervisor/core.c')
    (root / 'features/x').mkdir(parents=True)
    (root / 'features/x/body.h').write_text('struct x_body { int a; };\n')
    (root / 'generated').mkdir()
    ops = root / 'platform/bus/ops.h'
    # this tree's own registry: the real one's body headers replaced by one of the test's
    text, n = re.subn(r'#define UB_BUS_BODY_HEADERS(?:[^\n]*\\\n)*[^\n]*\n',
                      '#define UB_BUS_BODY_HEADERS UB_BUS_BODY_HEADER("features/x/body.h")\n', ops.read_text())
    check(n == 1, 'one UB_BUS_BODY_HEADERS definition in ops.h')
    ops.write_text(text)
    check(B.bus_body_headers(root) == ['features/x/body.h'], f'registered body headers (comments ignored): {B.bus_body_headers(root)}')
    check('features/x/body.h' in B.bus_guard_paths(root) and 'platform/bus/wire.h' in B.bus_guard_paths(root), 'guard inputs')
    flags = ['UB820_EXPERIMENTS=', 'native_events_mgr_launch -DUB_NATIVE_MGR_LAUNCH']
    guard, _ = B.bus_digest(B.bus_guard_paths(root), flags, root)
    build, _ = B.bus_digest(set(B.bus_guard_paths(root)) | {'platform/supervisor/core.c'}, flags, root)
    (root / 'generated/bus_build_id.h').write_text(B.bus_build_id_text(B.bus_id_from(build), build, guard))
    check(B.read_bus_build_id(root) == (B.bus_id_from(build), build, guard), 'the header reads back')
    check(guard_ok(flags, root), 'an unchanged tree passes')

    def changed(rel, what):
        f = root / rel
        keep = f.read_bytes()
        f.write_bytes(keep + b'/* changed */\n')
        ok = guard_ok(flags, root)
        f.write_bytes(keep)
        return ok

    check(changed('platform/supervisor/core.c', 'engage-only'), 'an engage-only change keeps --helper working')
    check(not changed('platform/bus/wire.h', 'bus'), 'a change under platform/bus/ stops --helper')
    check(not changed('features/x/body.h', 'body'), 'a change of a registered body header stops --helper')
    check(not guard_ok(['UB820_EXPERIMENTS=pgs_b1', *flags[1:]], root), 'another experiment set stops --helper')
    check(not guard_ok(flags[:1], root), 'a payload define removed stops --helper')
    (root / 'generated/bus_build_id.h').unlink()
    check(not guard_ok(flags, root), 'no committed id stops --helper')

# the experiments' effective defines are flags of their own (experiment ctl_mutations compiles with
# UB_CTL_MUTATIONS): another define for the same experiment name changes the flags, a public build adds none
saved = (B.EXPERIMENTS_ON, B.EXPERIMENT_FLAGS)
try:
    B.EXPERIMENTS_ON, B.EXPERIMENT_FLAGS = [], []   # public whatever UB820_EXPERIMENTS the runner inherited
    public = B.bus_flags()
    B.EXPERIMENTS_ON, B.EXPERIMENT_FLAGS = ['ctl_mutations'], ['-DUB_CTL_MUTATIONS']
    private = B.bus_flags()
    B.EXPERIMENT_FLAGS = ['-DUB_SOMETHING_ELSE']
    remapped = B.bus_flags()
finally:
    B.EXPERIMENTS_ON, B.EXPERIMENT_FLAGS = saved
check(not [f for f in public if f.startswith('experiment ')] and 'UB820_EXPERIMENTS=' in public, f'a public build: no experiment flag: {public}')
check('experiment -DUB_CTL_MUTATIONS' in private and private != remapped, 'the effective define of an experiment is a digest flag')
check(B.EXPERIMENT_DEFINES.get('ctl_mutations') == 'UB_CTL_MUTATIONS', 'ctl_mutations compiles with UB_CTL_MUTATIONS')
check(B.bus_id_from('0' * 64) == 1 and B.bus_id_from('f' * 56 + '0000abcd') == 0xabcd, 'the id: low 32 bits, 1 for 0')
bus = {'build_id': '0x1a2b3c4d', 'inputs_sha256': 'a' * 64, 'guard_sha256': 'b' * 64}
other = {'build_id': '0x55667788', 'inputs_sha256': 'c' * 64, 'guard_sha256': 'd' * 64}
img = b'code' + (0x1a2b3c4d).to_bytes(4, 'little') + b'more' + b'a' * 64
img2 = b'code' + (0x55667788).to_bytes(4, 'little') + b'more' + b'c' * 64
check(B.unstamped_sha256(img, bus) == B.unstamped_sha256(img2, other), 'images differing only by the stamp mask equal')
check(B.unstamped_sha256(img, bus) != B.unstamped_sha256(img2.replace(b'more', b'MORE'), other), 'any other difference stays')

print('bus_build_id_test ' + ('passed (helper guard: bus, body header, flags, missing id refuse; engage-only passes; id rule; stamp masking)'
                              if not fails else 'FAILED: ' + '; '.join(fails)))
sys.exit(1 if fails else 0)
