#!/usr/bin/env python3
"""Merges and the generated files: never pick a side, rebuild them from the merged sources.

    python source/genmerge.py regen     after `git merge` stopped: rebuild source/generated/* from the index with
                                        the full build.py, stage them, and record the proof for this source/ tree
    python source/genmerge.py install   add the commit-msg hook (once per clone: .git/hooks serves every worktree)

source/generated/* are build outputs that are committed (build.py --helper builds engage from them). Three parts:

- source/.gitattributes gives every generated path merge=binary: when both sides changed one, git keeps our bytes,
  writes no conflict markers and leaves the path unmerged, so the merge stops. The same file names the maker of
  the generated files build.py does not write (attribute ub-made-by, the UI images): those are inputs here.
- regen builds what will be committed, not what the working tree holds: it exports the index's source/ (without
  the build-made generated files) to a scratch directory, runs the full build.py there (both firmware directories
  absolute; unset ones from the workspace's extracts, buildkit.firmware_analysis), requires every tracked
  build-made file made again, writes exactly those blobs into the index (and the working tree), refuses when
  anything else in the index moved meanwhile, writes the tree, checks that tree object, and writes its source/
  subtree id as the proof (the build read nothing else). A refusal before the publish leaves the index and the
  working tree as they were.
- the commit-msg hook (git merge's own commit and a stopped merge concluded with git commit both run it) lets a
  merge commit through only when the proof is the source/ tree being committed. It reads git's objects and the
  index being committed, never the working tree. It is on when the mechanism is present on any side
  (source/genmerge.py in the index, HEAD or a MERGE_HEAD, or merge=binary on the indexed generated files), so a
  merged branch cannot switch it off by editing attributes; older branches without it on any side are not gated.

Flow: git merge X  ->  resolve source conflicts, git add  ->  python source/genmerge.py regen  ->  git commit --no-edit
"""
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

SRC = Path(__file__).resolve().parent
TOP = SRC.parent
sys.path.insert(0, str(SRC))
import buildkit as K  # noqa: E402  (the one firmware lookup, shared with tests/run_tests.py)
GENERATED = 'source/generated'
PROOF = 'ub-genmerge-proof'          # in the worktree's own git dir (git rev-parse --git-path)
HOOK_TAG = 'ub-genmerge commit-msg hook'
HOOK = '''#!/bin/sh
# {tag} (installed by source/genmerge.py install). A merge commit where the
# mechanism is present (source/genmerge.py on any side: the index, HEAD or a MERGE_HEAD; or merge=binary on the
# indexed generated files) needs the proof of python source/genmerge.py regen for exactly the source/ tree being
# committed. Outside a merge, and in trees without the mechanism on any side: nothing. Everything is read from git's
# objects and the index being committed (GIT_INDEX_FILE), never from the working tree.
git rev-parse -q --verify MERGE_HEAD >/dev/null || exit 0
heads=$(cat "$(git rev-parse --git-path MERGE_HEAD)") || {{ echo "genmerge: cannot read MERGE_HEAD" >&2; exit 1; }}
on=
for rev in '' HEAD $heads; do
 git cat-file -e "$rev:source/genmerge.py" 2>/dev/null && on=1
done
attr=$(git check-attr --cached merge -- source/generated/payloads.c) || {{ echo "genmerge: cannot read the merge attribute" >&2; exit 1; }}
case "$attr" in *': merge: binary') on=1;; esac
[ -n "$on" ] || exit 0
src=$(git write-tree --prefix=source/) || exit 1
proof=$(cat "$(git rev-parse --git-path {proof})" 2>/dev/null)
[ -n "$src" ] && [ "$src" = "$proof" ] && exit 0
echo "genmerge: this merge commit would record source/generated/* not rebuilt for this exact source/ tree" >&2
echo "  python source/genmerge.py regen" >&2
echo "  git commit --no-edit" >&2
exit 1
'''


class Refused(Exception):
    pass


def git(*args, check=True, stdin=None):
    r = subprocess.run(['git', *args], cwd=TOP, input=stdin, capture_output=True, text=True,
                       encoding='utf-8', errors='surrogateescape')
    if check and r.returncode:
        raise Refused(f"git {' '.join(args)}: {(r.stderr or r.stdout).strip()}")
    return r.stdout


def zsplit(out):
    return [p for p in out.split('\0') if p]


def git_path(name):
    return TOP / git('rev-parse', '--git-path', name).strip()


def check_top():
    """This file belongs to the worktree git operates on (never another checkout's tree)."""
    top = git('rev-parse', '--show-toplevel').strip()
    if os.path.normcase(str(Path(top).resolve())) != os.path.normcase(str(TOP.resolve())):
        raise Refused(f'{__file__} is not in the worktree {top}')


def index_entries(*pathspec):
    """[(mode, blob, stage, path)] of the index (GIT_INDEX_FILE), every stage."""
    out = []
    for e in zsplit(git('ls-files', '-s', '-z', '--', *pathspec)):
        meta, path = e.split('\t', 1)
        mode, blob, stage = meta.split()
        out.append((mode, blob, int(stage), path))
    return out


def generated_files():
    """{path: maker} for every indexed path under source/generated (any stage); maker None = build.py. The
    attributes come from the index. Every one must be merge=binary: a path git would merge as text is a broken
    source/.gitattributes."""
    paths = sorted({p for _, _, _, p in index_entries(GENERATED)})
    if not paths:
        raise Refused(f'no tracked file under {GENERATED}')
    out = zsplit(git('check-attr', '--cached', '-z', '--stdin', 'merge', 'ub-made-by',
                     stdin='\0'.join(paths) + '\0'))
    attrs = {}
    for i in range(0, len(out) - 2, 3):
        attrs.setdefault(out[i], {})[out[i + 1]] = out[i + 2]
    files, bad = {}, []
    for p in paths:
        a = attrs.get(p, {})
        if a.get('merge') != 'binary':
            bad.append(p)
        maker = a.get('ub-made-by', 'unspecified')
        files[p] = None if maker in ('unspecified', 'unset') else maker
    if bad:
        raise Refused('not merge=binary under source/.gitattributes: ' + ', '.join(bad))
    return files


FIRMWARE = (('UB820_FIRMWARE_DIR', 'v182'), ('UB820_FIRMWARE_DIR_185', 'v185'))


def firmware_env():
    """The build's environment: both firmware directories absolute (the build runs in the export, where a
    relative path means nothing); unset ones from the workspace's extracts (buildkit.firmware_analysis)."""
    env = dict(os.environ)
    a = K.firmware_analysis(SRC)
    for var, v in FIRMWARE:
        if not env.get(var) and a:
            env[var] = str(a / v / 'appfs' / 'dtvrec' / 'bin')
        if not env.get(var) or not Path(env[var]).is_absolute() or not Path(env[var]).is_dir():
            raise Refused(f'{var} must name an existing absolute directory (the {v} appfs/dtvrec/bin), '
                          f'got {env.get(var)!r}, and no workspace folder with both firmware extracts was found above source/')
    return env


def regen():
    check_top()
    if os.environ.get('UB820_EXPERIMENTS', '').strip():
        raise Refused('UB820_EXPERIMENTS is set: experiment payloads are no release input; unset it')
    env = firmware_env()
    files = generated_files()
    built = sorted(p for p, maker in files.items() if maker is None)
    entries = index_entries()
    open_paths = sorted({p for _, _, s, p in entries if s})
    other = [p for p in open_paths if p not in files]
    if other:
        raise Refused('resolve and git add these first (sources are merged by you, generated files by regen):\n  '
                      + '\n  '.join(other))
    made = [p for p in open_paths if files[p]]
    if made:
        raise Refused('both sides changed these hand-made files (not build.py outputs): run the maker, git add, '
                      'then regen again:\n  ' + '\n  '.join(f'{p}: source/{files[p]}' for p in made))
    # the rest of the index must not move while regen works (another git process, an editor's auto-stage)
    before = {e for e in entries if e[3] not in files or files[e[3]]}
    modes = {p: m for m, _, _, p in entries}
    with tempfile.TemporaryDirectory(prefix='genmerge-') as scratch:
        d = Path(scratch)
        export = [p for _, _, s, p in entries if s == 0 and p.startswith('source/') and p not in built]
        git('checkout-index', '-z', '--stdin', f'--prefix={d.as_posix()}/', stdin='\0'.join(export) + '\0')
        (d / GENERATED).mkdir(parents=True, exist_ok=True)
        r = subprocess.run([sys.executable, str(d / 'source/build.py')], cwd=d, env=env)
        if r.returncode:
            raise Refused(f'the full build failed (exit {r.returncode}): nothing staged')
        missed = [p for p in built if not (d / p).is_file()]
        if missed:
            raise Refused('the full build did not make these (a leftover: git rm it; a hand-made file: name its '
                          'maker with ub-made-by in source/.gitattributes); nothing staged:\n  ' + '\n  '.join(missed))
        outputs = sorted(q for q in (f.relative_to(d).as_posix() for f in (d / GENERATED).rglob('*') if f.is_file())
                         if not files.get(q))           # build-made, tracked or new; never a hand-made image
        blobs = {p: git('hash-object', '-w', f'--path={p}', str(d / p)).strip() for p in outputs}
        if {e for e in index_entries() if e[3] not in blobs} != {e for e in before if e[3] not in blobs}:
            raise Refused('the index changed while regen was building: nothing staged; run regen again')
        # publish: exactly the built blobs as stage 0 (replaces our/their stages), then the same bytes on disk
        git('update-index', '-z', '--index-info',
            stdin=''.join(f'{modes.get(p, "100644")} {blobs[p]}\t{p}\0' for p in outputs))
        for p in outputs:
            (TOP / p).parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(d / p, TOP / p)
    git('update-index', '-q', '--refresh', check=False)
    # the proof covers the object that was checked: write the tree first, then check that tree, so the proved object is the checked one
    if any(s for _, _, s, _ in index_entries()):
        raise Refused('still unmerged after staging: no proof written')
    tree = git('write-tree').strip()
    listing = {}
    for e in zsplit(git('ls-tree', '-r', '-z', '--full-tree', tree)):
        meta, path = e.split('\t', 1)
        mode, _, blob = meta.split()
        listing[path] = (mode, blob)
    if any(listing.get(p, (None, None))[1] != blobs[p] for p in outputs):
        raise Refused('the tree does not hold the built generated files: no proof written')
    if {(m, b, p) for p, (m, b) in listing.items() if p not in blobs} != {(m, b, p) for m, b, _, p in before
                                                                         if p not in blobs}:
        raise Refused('the index changed while regen was publishing: no proof written; run regen again')
    # the build read only the export of source/, so the proof is the source/ subtree: an edit outside source/
    # after regen needs no new build
    source = git('rev-parse', tree + ':source').strip()
    proof = git_path(PROOF)
    tmp = proof.with_name(PROOF + '.tmp')
    tmp.write_text(source + '\n', encoding='ascii', newline='\n')
    os.replace(tmp, proof)
    differ = zsplit(git('diff', '--cached', '--name-only', '-z', 'HEAD', '--', GENERATED, check=False))
    unstaged = zsplit(git('diff', '--name-only', '-z', '--', 'source', check=False))
    if unstaged:
        print('genmerge: built from the index; these working-tree changes are not in it (not staged):\n  '
              + '\n  '.join(unstaged))
    merging = git('rev-parse', '-q', '--verify', 'MERGE_HEAD', check=False).strip() != ''
    print(f'genmerge: {len(outputs)} generated files rebuilt and staged ({len(differ)} differ from HEAD); proof for '
          f'source/ tree {source[:12]}. Now: ' + ('git commit --no-edit' if merging else 'git commit'))
    return 0


def install():
    check_top()
    hooks = git_path('hooks')
    hooks.mkdir(parents=True, exist_ok=True)
    f = hooks / 'commit-msg'
    text = HOOK.format(tag=HOOK_TAG, proof=PROOF)
    if f.exists():
        old = f.read_text(encoding='utf-8', errors='replace')
        if HOOK_TAG not in old:
            raise Refused(f'{f} exists and is not ours: left untouched; chain it by hand')
        if old == text:
            print(f'genmerge: {f} already installed')
            return 0
    f.write_text(text, encoding='utf-8', newline='\n')
    f.chmod(0o755)
    print(f'genmerge: installed {f}')
    return 0


def main(argv):
    cmds = {'regen': regen, 'install': install}
    if len(argv) != 1 or argv[0] not in cmds:
        print(__doc__.split('\n\n')[1], file=sys.stderr)
        return 2
    try:
        return cmds[argv[0]]()
    except Refused as e:
        print(f'genmerge {argv[0]}: REFUSED: {e}', file=sys.stderr)
        return 1


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
