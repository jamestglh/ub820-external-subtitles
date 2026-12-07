"""The rules of boundaries.py on hand-written text, and the ratchet in both directions."""
import re
import sys
import tempfile
from pathlib import Path

# source/: the nearest directory above with build.py (the test's own depth may change)
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents if (p / 'build.py').is_file())))
import boundaries as B  # noqa: E402

fails = []


def check(cond, what):
    if not cond:
        fails.append(what)


# comments are split from code; strings stay in the code
code, masked, notes = B.split_c('int a; /* round R3 28.11 */ char *s="/* not a comment */"; // later\nx("/tmp/ub820_x");\n')
check('/* not a comment */' in code and '"/tmp/ub820_x"' in code, 'strings stay in the code')
check('round' in notes and 'later' in notes and 'round' not in code, 'comments leave the code')
check('ub820' not in masked and 'x("' in masked, 'masked code blanks the strings')
code, masked, _ = B.split_c('return/**/socket(1);\nputs("XOpenDisplay(");\n#inc\\\nlude "a\\\n.h"\n')
check(re.search(B.MECHANISMS['socket'][0], masked) and not re.search(B.MECHANISMS['x11'][0], masked), 'comment is a space; strings not code')
check(B.includes(code) == [('quoted', 'a.h')], 'continued lines are spliced: %r' % B.includes(code))
check(B.includes('#include <features/x/y.c>\n') == [('angle', 'features/x/y.c')], 'angle includes are seen')

# every way GCC accepts to write a host -> host include is found, on a tree of its own
FORMS = {
    'plain': '#include "hosts/b/y.h"\n',
    'digraph': '%:include "hosts/b/y.h"\n',
    'comment over lines before the operand': '#include /* one\n two */ "hosts/b/y.h"\n',
    'comment before include': '# /* x */ include "hosts/b/y.h"\n',
    'include_next': '#include_next "hosts/b/y.h"\n',
    'fragment': '#include "hosts/a/frag.inc"\n',
}
for name, line in FORMS.items():
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        (root / 'hosts/a').mkdir(parents=True)
        (root / 'hosts/b').mkdir(parents=True)
        (root / 'hosts/b/y.h').write_text('int y;\n')
        (root / 'hosts/a/x.c').write_text(line)
        (root / 'hosts/a/frag.inc').write_text('#include "hosts/b/y.h"\n')
        got = B.source_findings({'layers': {'enabled': True}}, root)
        edge = [k for k in got if k[0] == 'layer' and k[2] == 'hosts/a -> hosts/b/y.h']
        check(edge, f'a host -> host edge written as {name} is found: {sorted(got)}')
# a macro operand is followed through its one definition (the file, a file it reaches, a vendored
# header under "vendor_include") and checked as what it names; any other macro is refused, not skipped
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    for d in ('hosts/a', 'hosts/b', 'third_party/v/include/v', 'lib/l'):
        (root / d).mkdir(parents=True)
    (root / 'hosts/b/y.h').write_text('int y;\n')
    (root / 'hosts/a/m.h').write_text('#define TWICE "hosts/b/y.h"\n')
    (root / 'hosts/a/x.c').write_text('#include "hosts/a/m.h"\n#define H "hosts/b/y.h"\n#define TWICE "hosts/a/m.h"\n'
                                      '#include H\n#include UNDEFINED_H\n#include TWICE\n#include H(1)\n')
    (root / 'third_party/v/include/top.h').write_text('#include <v/config.h>\n')
    (root / 'third_party/v/include/v/config.h').write_text('#define V_API_H <v/api.h>\n#define V_OLD_H V_API_H\n'
                                                           '/* #define V_GONE_H <v/gone.h> */\n#define V_FN_H(x) <v/x.h>\n')
    (root / 'lib/l/u.c').write_text('#include <top.h>\n#include V_API_H\n#include V_OLD_H\n#include V_GONE_H\n#include V_FN_H\n')
    got = B.source_findings({'layers': {'enabled': True}, 'vendor_include': ['third_party/v/include']}, root)
    check(('layer', 'hosts/a/x.c', 'hosts/a -> hosts/b/y.h') in got, f'a macro operand defined in the file is followed: {sorted(got)}')
    bad = sorted(k[2] for k in got if k[0] == 'include')
    check(bad == ['unsupported operand H(1)', 'unsupported operand TWICE', 'unsupported operand UNDEFINED_H',
                  'unsupported operand V_FN_H', 'unsupported operand V_GONE_H'],
          f'vendored macros (also through another macro) are followed; undefined, twice defined, commented out and function-like ones are refused: {bad}')
    got = B.source_findings({'layers': {'enabled': True}}, root)
    check(('include', 'lib/l/u.c', 'unsupported operand V_API_H') in got, 'without its vendor root a vendored macro is not followed')
    check(B.registry({'vendor_include': ['third_party/v/include', 'third_party/none']}, root) == ['vendor_include third_party/none: no such directory'],
          'every vendor include root exists')
check(len(B.ARCHAEOLOGY.findall(notes)) == 2, 'round and date counted: %r' % B.ARCHAEOLOGY.findall(notes))
check(not B.ARCHAEOLOGY.findall('firmware 1.82 and 1.85, glibc 2.20, kernel 4.4, GLIBC_2.11, release 0.4'),
      'versions are not dates or rounds')
check(len(B.ARCHAEOLOGY.findall('see analysis/x and CP4')) == 2, 'paths and checkpoints')
check(not B.ARCHAEOLOGY.findall('CP1251, CP1255; FreeType 2.3.11; fw2311'), 'code pages and dotted versions are not history')
check(len(B.ARCHAEOLOGY.findall('on 28.11.2026 and (owner, 30.11)')) == 2, 'dates with and without the year')
# Rn is a name where the code names a step Rn (an identifier ending in _Rn in the file or a project
# file it includes); every other Rn is a review round
check(B.archaeology('R1 then R2; then R3', {'1'}) == 2 and B.archaeology('R1 then R2') == 2, 'Rn: only named steps are names')
# research and process notes: default disassembler names, review and gate ids, amendments,
# appendices, model and design revisions, ISO dates
check(B.archaeology('FUN_0001894c, GATE-ABC-DEF R15, REV-B3, Amendment 2, Appendix F, MODEL-r2, '
                    'DESIGN-r3, 2026-12-05') == 8,
      'research notes counted: %r' % B.RESEARCH.findall('FUN_0001894c GATE-ABC-DEF REV-B3'))
check(B.archaeology('stock 0x1894c, UTF-8, ISO-8859-2, CP1252, step 2, a pilot tone, FUN_ is a prefix') == 0,
      'plain addresses, encodings and words are not history')
# a document named in a comment: the public ones only
check(B.archaeology('see notes.md 6.5 and drafts/plan.md') == 2, 'private documents are history')
check(B.archaeology('see README.md, lib/pgs/README.md and CONTRIBUTING.md') == 0,
      'the public README and CONTRIBUTING are not')
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    (root / 'platform/s').mkdir(parents=True)
    (root / 'platform/s/abi.h').write_text('enum { C_RENAME_R1 = 1, C_RENAME_R2 }; /* R1 then R2, not R3 */\n')
    (root / 'platform/s/use.h').write_text('#include "platform/s/abi.h"\n/* after R2 failed; round R4 */\n')
    (root / 'platform/s/other.h').write_text('/* R1 and R2 */\n')
    got = B.source_findings({}, root)
    check(got.get(('archaeology', 'platform/s/abi.h', '')) == 1 and got.get(('archaeology', 'platform/s/use.h', '')) == 1
          and got.get(('archaeology', 'platform/s/other.h', '')) == 2, f'step names in the file and its includes: {sorted(got.items())}')

# includes: from the root, bare in the same directory, never ../
# (made-up paths, so that no move of the real tree rewrites them)
present = {'base/top.h', 'part/sub/a.c', 'part/sub/b.c', 'generated/payloads.h'}
check(B.resolve('part/sub/a.c', 'b.c', present) == 'part/sub/b.c', 'same directory')
check(B.resolve('part/sub/a.c', 'base/top.h', present) == 'base/top.h', 'from the root')
check(B.resolve('part/sub/a.c', '../../base/top.h', present) == 'base/top.h', '../ still resolves (and is flagged)')
check(B.resolve('tests/x.c', 'payloads.h', present) == 'generated/payloads.h', 'generated/ is searched')
check(B.resolve('tests/x.c', 'nothing.h', present) is None, 'unresolved')
check(B.resolve('part/sub/a.c', 'b.c', present, angle=True) is None, 'an angle include skips the includer directory')
check(B.resolve('part/sub/a.c', 'base/top.h', present, angle=True) == 'base/top.h', 'an angle include from the root')

# layers
L = B.LAYER_OK
check(L['features'](B.layer('features/subtitles/module.c'), B.layer('platform/os/sys.h')), 'feature -> platform')
check(not L['features'](B.layer('features/subtitles/module.c'), B.layer('features/power/module.c')), 'feature -> other feature')
check(not L['hosts'](B.layer('hosts/bdplay/backend.c'), B.layer('hosts/dispsrv/menu.c')), 'host -> other host')
check(L['hosts'](B.layer('hosts/bdplay/backend.c'), B.layer('features/subtitles/engines/text_mode.h')), 'host -> feature')
check(not L['platform'](B.layer('platform/os/sys.c'), B.layer('features/log/diag.h')), 'platform -> feature')
check(L['lib'](B.layer('lib/pgs/pgs.c'), B.layer('lib/pgs/pgs.h')) and not L['lib'](B.layer('lib/pgs/pgs.c'), B.layer('lib/subtext/include/x.h')),
      'lib only to itself')

# the ratchet: new, raised and stale entries all fail; equal holds
cfg = {'ratchet': [{'rule': 'mechanism', 'file': 'a.c', 'detail': 'socket', 'count': 2, 'owner': 'A', 'exit': 'F2:A'},
                   {'rule': 'archaeology', 'file': 'b.c', 'count': 3, 'owner': 'i', 'exit': 'P1.6'}]}
new, stale = B.compare({('mechanism', 'a.c', 'socket'): 2, ('archaeology', 'b.c', ''): 3}, cfg)
check(not new and not stale, 'equal counts hold')
new, stale = B.compare({('mechanism', 'a.c', 'socket'): 3, ('archaeology', 'b.c', ''): 3, ('include_c', 'c.c', 'x.c'): 1}, cfg)
check(len(new) == 2 and not stale, 'a raised count and an unlisted finding are new')
new, stale = B.compare({('mechanism', 'a.c', 'socket'): 1}, cfg)
check(not new and len(stale) == 2, 'a fallen count and a vanished finding are stale')

# threads: the primitive's own definition starts none; every other start is found
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    for d in ('platform/os', 'features/f'):
        (root / d).mkdir(parents=True)
    (root / 'platform/os/payload_thread.h').write_text('static inline int ub_payload_thread_start(void){return pthread_create(0,0,0,0);}\n')
    (root / 'features/f/w.c').write_text('void s(void){ub_payload_thread_start(&t,w,0);pthread_create(0,0,0,0);}\n')
    got = {k: n for k, n in B.source_findings({}, root).items() if k[0] == 'mechanism'}
    check(got == {('mechanism', 'features/f/w.c', 'thread'): 2}, f'threads: {got}')

# the bind pattern: the socket function, never a member call of an operation table
rx = re.compile(B.MECHANISMS['bind'][0])
check(rx.search('if (bind(fd, a, n))') and not rx.search('s->ops->bind(s->ctx, gen)') and not rx.search('ops.bind(c)'),
      'bind: the call is found, member calls are not')

# import pins: an experiment's own pin only for the image it changes, the default for every other
cfg = {'undefined_imports': {'p_src': ['a'], 'launch': ['b']}, 'experiment_imports': {'b1': {'p_src': ['a', 'c']}}}
check(B.pin_for('p_src', {}, cfg) == ['a'] and B.pin_for('launch', {}, cfg) == ['b'], 'default pins')
check(B.pin_for('p_src', {'b1': 'x'}, cfg) == ['a', 'c'], "the experiment's own pin for its image")
check(B.pin_for('launch', {'b1': 'x'}, cfg) == ['b'], 'the default pin for every other image under the experiment')
check(B.pin_for('other', {'b1': 'x'}, cfg) is None, 'an unpinned image stays unpinned')

# dependency evidence: an empty rule is no evidence; prerequisites are normalised before they are classified
import buildkit as K  # noqa: E402
for empty in ('foo.o:\n', 'foo.o: \\\n\n', ''):
    try:
        K.depfile_paths(empty)
        check(False, f'an empty rule is refused: {empty!r}')
    except ValueError:
        pass
check(K.depfile_paths('a\\ b.o: /r/s/x\\ y.h \\\r\n /r/s/z.h\n') == ['/r/s/x y.h', '/r/s/z.h'], 'escapes and continuations')
check(K.depfile_names(['hosts/a/x.c', 'lib/pgs/pgs.c']) == ['0-x.d', '1-pgs.d'], 'the roster of a two-source compile')
check(B.classify_prereq('/usr/../outside/p.h', '/r/source') == ('outside', '/outside/p.h'), '/usr/.. is not the toolchain')
check(B.classify_prereq('/r/source/lib/../tests/x.h', '/r/source') == ('project', 'tests/x.h'), 'a tests/ prerequisite is seen as one')
check(B.classify_prereq('/usr/include/stdio.h', '/r/source')[0] == 'toolchain', 'toolchain headers')

# the bus: its core reaches only itself, platform/os/ and generated/; production code includes it
# only from a listed client; every legacy file is registered and every registered one exists
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    for d in ('platform/bus/legacy', 'platform/bus/clock', 'platform/os', 'features/f', 'hosts/h', 'tests/x', 'generated'):
        (root / d).mkdir(parents=True)
    for f in ('platform/bus/legacy/old.h', 'platform/bus/clock/c.h', 'platform/os/sys.h', 'generated/bus_build_id.h', 'features/f/body.h'):
        (root / f).write_text('int x;\n')
    (root / 'platform/bus/wire.h').write_text('int w;\n')
    (root / 'platform/bus/bus.c').write_text('#include "platform/bus/wire.h"\n#include "platform/os/sys.h"\n#include "bus_build_id.h"\n'
                                             '#include "platform/bus/legacy/old.h"\n#include "platform/bus/clock/c.h"\n#include "features/f/body.h"\n')
    (root / 'platform/bus/legacy/new.h').write_text('#include "platform/bus/wire.h"\n')
    (root / 'features/f/module.c').write_text('#include "platform/bus/wire.h"\n')
    (root / 'hosts/h/main.c').write_text('#include "platform/bus/bus.c"\n')
    (root / 'tests/x/t.c').write_text('#include "platform/bus/wire.h"\n')
    cfg = {'layers': {'enabled': True}, 'frozen': {'bus': {'headers': ['platform/bus/'], 'except': ['platform/bus/legacy/', 'platform/bus/clock/'], 'clients': []},
                                                     'ov': {'headers': ['features/f/api.h'], 'clients': []}}}
    (root / 'features/f/api.h').write_text('#include "platform/bus/wire.h"\n')
    (root / 'hosts/h/use.c').write_text('#include "features/f/api.h"\n')
    got = B.source_findings(cfg, root)
    edges = sorted(k[2] for k in got if k[0] == 'layer' and k[1] == 'platform/bus/bus.c')
    check(edges == ['platform/bus -> features/f/body.h', 'platform/bus -> platform/bus/clock/c.h', 'platform/bus -> platform/bus/legacy/old.h'],
          f'the bus core reaches only itself, platform/os/ and generated/: {edges}')
    users = sorted((k[1], k[2]) for k in got if k[0] == 'frozen')
    check(users == [('features/f/api.h', 'platform/bus/wire.h'), ('features/f/module.c', 'platform/bus/wire.h'),
                    ('hosts/h/main.c', 'platform/bus/bus.c'), ('hosts/h/use.c', 'features/f/api.h'),
                    ('platform/bus/legacy/new.h', 'platform/bus/wire.h')],
          f'no unlisted client of any frozen contract, legacy included, a header of another contract too; tests may: {users}')
    cfg['frozen']['bus']['clients'] = ['features/f/', 'hosts/h/main.c']
    cfg['frozen']['ov']['clients'] = ['hosts/h/use.c']
    users = sorted(k[1] for k in B.source_findings(cfg, root) if k[0] == 'frozen')
    check(users == ['platform/bus/legacy/new.h'], f'listed clients (a directory, a file) may: {users}')
    cfg['bus'] = {'legacy': {'platform/bus/legacy/old.h': {}, 'platform/bus/legacy/gone.h': {}}}
    cfg['frozen']['ov']['headers'].append('features/f/missing.h')
    reg = B.registry(cfg, root)
    check(len(reg) == 3 and 'legacy/new.h: not registered' in reg[0] and 'legacy/gone.h: registered but gone' in reg[1]
          and 'missing.h does not exist' in reg[2], f'registry: a new legacy file, a gone entry, a missing frozen header fail: {reg}')

# The ratchet only shrinks: boundaries.json may hold at most
# "ratchet_ceiling" entries, the count the last ratchet review accepted. In the workspace the review's
# ledger (a private review ledger, outside the published tree) must also record every entry
# with at least its count: a new or raised entry needs its decision there first.
# include_owner (X2): a file in the rule's scope whose include closure reaches the header,
# directly or through a header, is found; the owner is not; a file outside the scope is not; the rule's header and
# owner must exist (a rule over a renamed header would hold vacuously)
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    for d in ('platform/bus', 'hosts/bdplay', 'features/subtitles/engines', 'features/x'):
        (root / d).mkdir(parents=True)
    (root / 'platform/bus/bus.h').write_text('int b;\n')
    (root / 'hosts/bdplay/controller.c').write_text('#include "platform/bus/bus.h"\n')
    (root / 'hosts/bdplay/wrap.h').write_text('#include <platform/bus/bus.h>\n')
    (root / 'hosts/bdplay/hooks.c').write_text('#include "hosts/bdplay/wrap.h"\n')
    (root / 'hosts/bdplay/io.c').write_text('int i;\n')
    (root / 'features/subtitles/engines/e.h').write_text('#include "features/x/y.h"\n')
    (root / 'features/x/y.h').write_text('#include "platform/bus/bus.h"\n')
    (root / 'features/x/z.c').write_text('#include "platform/bus/bus.h"\n')
    (root / 'hosts/bdplay/macro.c').write_text('#define BUS_HEADER "platform/bus/bus.h"\n#include BUS_HEADER\n')
    rule = {'header': 'platform/bus/bus.h', 'scope': ['hosts/bdplay/', 'features/subtitles/engines/'],
            'only': ['hosts/bdplay/controller.c'], 'owner': 'C', 'why': 'test'}
    got = B.source_findings({'include_owner': [rule]}, root)
    found = sorted(k[1] for k in got if k[0] == 'include_owner')
    check(found == ['features/subtitles/engines/e.h', 'hosts/bdplay/hooks.c', 'hosts/bdplay/macro.c', 'hosts/bdplay/wrap.h'],
          f'include_owner: the closure is followed, the owner and files outside the scope are not findings: {found}')
    check(not [k for k in B.source_findings({}, root) if k[0] == 'include_owner'], 'include_owner: no rule, no finding')
    gone = dict(rule, header='platform/bus/gone.h')
    check(B.registry({'include_owner': [gone]}, root) == ['include_owner platform/bus/gone.h: platform/bus/gone.h does not exist'],
          'include_owner: a rule whose header is gone fails the registry')
    # X4: a directory rule: nothing under platform/bus/ reached from TEXT's engines, through any chain,
    # except a listed header; the exempt header's own includes still count; a gone exempt header fails the registry
    (root / 'platform/bus/legacy').mkdir()
    (root / 'platform/bus/wire.h').write_text('int w;\n')
    (root / 'platform/bus/legacy/old.h').write_text('int o;\n')
    (root / 'features/x/w.h').write_text('#include "platform/bus/wire.h"\n')
    (root / 'features/subtitles/engines/text.h').write_text('#include "features/x/w.h"\n')
    (root / 'features/subtitles/engines/legacy.h').write_text('#include "platform/bus/legacy/old.h"\n')
    (root / 'features/subtitles/engines/clean.c').write_text('#include "features/x/z.c"\n')
    (root / 'features/x/z.c').write_text('int z;\n')
    x4 = {'header': 'platform/bus/', 'scope': ['features/subtitles/engines/'], 'only': [],
          'except': ['platform/bus/legacy/old.h'], 'owner': 'C', 'why': 'test'}
    got = B.source_findings({'include_owner': [x4]}, root)
    found = sorted(k[1] for k in got if k[0] == 'include_owner')
    check(found == ['features/subtitles/engines/e.h', 'features/subtitles/engines/text.h'],
          f'include_owner X4: any file under the directory through a chain, the exempt header not: {found}')
    x4_no_exempt = dict(x4, **{'except': []})
    found = sorted(k[1] for k in B.source_findings({'include_owner': [x4_no_exempt]}, root) if k[0] == 'include_owner')
    check('features/subtitles/engines/legacy.h' in found, f'include_owner X4: without the exemption the legacy header is found: {found}')
    check('include_owner platform/bus/: platform/bus/legacy/gone.h does not exist' in
          B.registry({'include_owner': [dict(x4, **{'except': ['platform/bus/legacy/gone.h']})]}, root), 'include_owner X4: a gone exempt header fails')

cfg = B.load_config()
ratchet = cfg.get('ratchet', [])
ceiling = cfg.get('ratchet_ceiling')
check(isinstance(ceiling, int) and len(ratchet) <= ceiling,
      f'the ratchet holds {len(ratchet)} entries, more than its reviewed ceiling {ceiling}: record the review, then raise the ceiling')
ledger_file = next((p / 'analysis' / 'foundation-20261201' / 'p2' / 'RATCHET-REVIEW.md' for p in B.ROOT.parents
                    if (p / 'analysis' / 'foundation-20261201' / 'p2' / 'RATCHET-REVIEW.md').is_file()), None)
ledger_note = 'ledger not in this checkout: ceiling only'
if ledger_file is not None:
    block = re.search(r'^```ratchet-ledger\n(.*?)^```', ledger_file.read_text(encoding='utf-8'), re.M | re.S)
    ledger = {}
    for line in (block.group(1).splitlines() if block else []):
        cells = [c.strip() for c in line.split('|')]
        if line.strip() and not line.startswith('#') and len(cells) >= 5 and cells[3].isdigit():
            ledger[(cells[0], cells[1], '' if cells[2] == '-' else cells[2])] = int(cells[3])
    check(bool(ledger), f'{ledger_file}: no ratchet-ledger block')
    missing = [f"{e['rule']} {e['file']} [{e.get('detail', '')}] {e['count']}" for e in ratchet
               if ledger.get((e['rule'], e['file'], e.get('detail', '')), 0) < e['count']]
    check(not missing, 'ratchet entries without a review record (or above the recorded count): ' + '; '.join(missing))
    ledger_note = f'every entry recorded in the review ledger ({len(ledger)} records)'

print('boundaries_test ' + ('passed (rules, include forms, fragments and macro operands, step names, the thread primitive, layers, frozen '
                            f'contracts and their clients, include owners, ratchet both ways; {len(ratchet)} entries within the reviewed ceiling {ceiling}, {ledger_note})'
                            if not fails else 'FAILED: ' + '; '.join(fails)))
sys.exit(1 if fails else 0)
