#!/usr/bin/env python3
"""Vendor the fonts that come with UB820 Helper (Subtitle Configurator) from their pinned sources.

  python vendor_fonts.py             download every font and licence from sources.json, check every SHA-256,
                               write USB-CONTENTS/sub/helper-fonts/<font>.ttf + OFL-<name>.txt and
                               source/licenses/OFL-<name>.txt
  python vendor_fonts.py --check     verify the vendored files and that lib/subtext/include/ub_subtext_looks.h
                               (UB_ST_BUNDLED_FONT_LIST) names the same families, files and SHA-256

Only bytes whose SHA-256 is in sources.json are written. The fonts are unchanged upstream files.
Downloads use HTTPS from the pinned URLs (fixed commits / the release archive).
"""
import hashlib
import io
import json
import re
import sys
import tarfile
import urllib.request
from pathlib import Path

HERE = Path(__file__).resolve().parent
SOURCE = HERE.parents[1]
REPO = SOURCE.parent
META = json.loads((HERE / 'sources.json').read_text(encoding='utf-8'))
LICENSES = SOURCE / 'licenses'
LOOKS = SOURCE / 'lib' / 'subtext' / 'include' / 'ub_subtext_looks.h'
# the fonts' folder on the stick: the header's one name (UB_ST_BUNDLED_FONT_DIR), which the picker listings also hide
STICK = REPO / 'USB-CONTENTS' / re.search(r'#define UB_ST_BUNDLED_FONT_DIR "([a-z0-9_/-]+)"', LOOKS.read_text(encoding='utf-8')).group(1)
# the largest file the helper's stick tool copies (platform/store/ufs_abi.h: UB_UFS_FILE_MAX (1024u * 1024u))
_m = re.search(r'#define UB_UFS_FILE_MAX\s+\((\d+)u \* (\d+)u\)', (SOURCE / 'platform' / 'store' / 'ufs_abi.h').read_text(encoding='utf-8'))
STICK_TOOL_LIMIT = int(_m.group(1)) * int(_m.group(2))


def sha(b):
    return hashlib.sha256(b).hexdigest()


def fetch(url):
    req = urllib.request.Request(url, headers={'User-Agent': 'ub820-vendor'})
    with urllib.request.urlopen(req, timeout=120) as r:
        return r.read()


def checked(data, want, what):
    if sha(data) != want:
        sys.exit(f'{what}: SHA-256 {sha(data)} does not match sources.json {want}')
    return data


def from_archive(font, member):
    blob = checked(fetch(font['url']), font['archive_sha256'], font['archive'])
    with tarfile.open(fileobj=io.BytesIO(blob), mode='r:gz') as t:
        return t.extractfile(member).read()


def header_list():
    text = LOOKS.read_text(encoding='utf-8')
    return re.findall(r'X\("(bundled:[^"]+)", "([^"]+)", "[^"]+", "([0-9a-f]{64})"\)', text)


def check():
    bad = []
    for f in META['fonts']:
        for path, want in ((STICK / f['file'], f['sha256']), (STICK / f['license_file'], f['license_sha256']),
                           (LICENSES / f['license_file'], f['license_sha256'])):
            if not path.is_file() or sha(path.read_bytes()) != want:
                bad.append(str(path.relative_to(REPO)))
        font = STICK / f['file']
        size = font.stat().st_size if font.is_file() else f['bytes']
        if size != f['bytes'] or size > STICK_TOOL_LIMIT:   # UB_UFS_FILE_MAX: the helper copies a font with ufs v3
            bad.append(f"{f['file']}: {size} bytes (sources.json {f['bytes']}, stick tool limit {STICK_TOOL_LIMIT})")
    pinned = [(f['family'], f['file'], f['sha256']) for f in META['fonts']]
    if header_list() != pinned:
        bad.append(f'{LOOKS.relative_to(REPO)}: UB_ST_BUNDLED_FONT_LIST differs from sources.json')
    extra = sorted(p.name for p in STICK.iterdir() if p.name not in {'.gitattributes'} | {x for f in META['fonts'] for x in (f['file'], f['license_file'])}) if STICK.is_dir() else []
    if extra:
        bad.append(f'unexpected files in {STICK.relative_to(REPO)}: {extra}')
    print('helper fonts ' + ('verified: %d fonts' % len(pinned) if not bad else 'FAILED: ' + '; '.join(bad)))
    return not bad


def main():
    if sys.argv[1:] == ['--check']:
        sys.exit(0 if check() else 1)
    staged = []   # every font and licence fetched and checked before any file is written
    for f in META['fonts']:
        if 'archive' in f:
            font = checked(from_archive(f, f['archive_member']), f['sha256'], f['file'])
            lic = checked(from_archive(f, f['license_member']), f['license_sha256'], f['license_file'])
        else:
            font = checked(fetch(f['url']), f['sha256'], f['file'])
            lic = checked(fetch(f['license_url']), f['license_sha256'], f['license_file'])
        staged.append((f, font, lic))
    STICK.mkdir(parents=True, exist_ok=True)
    for f, font, lic in staged:
        (STICK / f['file']).write_bytes(font)
        (STICK / f['license_file']).write_bytes(lic)
        (LICENSES / f['license_file']).write_bytes(lic)
        print(f"{f['name']} {f['version']}: {len(font)} bytes, {f['license']}")
    sys.exit(0 if check() else 1)


if __name__ == '__main__':
    main()
