"""Vendor the FreeType subset used by lib/subtext from the verified release archive.

  python vendor.py <freetype-2.13.3.tar.xz>          extract the subset into ./freetype-2.13.3
  python vendor.py <freetype-2.13.3.tar.xz> --check  verify the tree against the archive

Only the archive whose SHA-256 is in sources.json is accepted. The subset is the
public headers, the modules compiled into libubsubtext and the licence texts.
MANIFEST.sha256 lists every vendored file with its hash.
"""
import hashlib, json, sys, tarfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
META = json.loads((HERE / 'sources.json').read_text())
KEEP_DIRS = ('include/', 'src/base/', 'src/sfnt/', 'src/truetype/', 'src/cff/', 'src/psaux/',
             'src/pshinter/', 'src/psnames/', 'src/smooth/', 'src/autofit/')
KEEP_FILES = ('LICENSE.TXT', 'README', 'docs/FTL.TXT', 'docs/CHANGES')


def wanted(rel):
    return rel.startswith(KEEP_DIRS) or rel in KEEP_FILES


def members(archive):
    data = Path(archive).read_bytes()
    if hashlib.sha256(data).hexdigest() != META['sha256']:
        sys.exit('archive SHA-256 does not match sources.json')
    with tarfile.open(archive, 'r:xz') as t:
        for m in t.getmembers():
            if not m.isfile():
                continue
            top, _, rel = m.name.partition('/')
            if top != META['top'] or not wanted(rel) or '..' in Path(rel).parts:
                continue
            yield rel, t.extractfile(m).read()


def main():
    archive = sys.argv[1]
    dest = HERE / META['top']
    files = dict(members(archive))
    if '--check' in sys.argv:
        bad = [r for r, b in files.items() if not (dest / r).is_file() or (dest / r).read_bytes() != b]
        extra = [p.relative_to(dest).as_posix() for p in dest.rglob('*') if p.is_file()]
        extra = [r for r in extra if r not in files]
        print('vendored tree matches the archive' if not bad and not extra else f'MISMATCH {bad[:5]} extra {extra[:5]}')
        sys.exit(1 if bad or extra else 0)
    for rel, b in files.items():
        p = dest / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(b)
    lines = ['%s  %s' % (hashlib.sha256(b).hexdigest(), r) for r, b in sorted(files.items())]
    (HERE / 'MANIFEST.sha256').write_text('\n'.join(lines) + '\n', newline='\n')
    print(len(files), 'files vendored')


if __name__ == '__main__':
    main()
