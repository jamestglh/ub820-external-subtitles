"""generated/build_info.h is what build.py writes from source/VERSION (engage's identity line in the RAM
log): a committed copy that no longer matches VERSION fails here, not on the player.
Also: build.py refuses a VERSION that is not a short version word."""
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT))
import build as B  # noqa: E402


def main():
    bad = []
    want = B.build_info_text(B.helper_version())
    have = (ROOT / 'generated' / 'build_info.h').read_text(encoding='utf-8')
    if have != want:
        bad.append('generated/build_info.h does not match source/VERSION: run build.py')
    if '#define UB_BUILD_ID UB_BUS_BUILD_ID' not in have or '#include "generated/bus_build_id.h"' not in have:
        bad.append('generated/build_info.h: UB_BUILD_ID is not the bus build id')
    with tempfile.TemporaryDirectory() as d:
        for text, ok in (('0.4-dev\n', True), ('0.4.1+r2', True), ('', False), ('0.4 dev', False), ('"x"', False),
                         ('v' * 33, False)):
            (Path(d) / 'VERSION').write_text(text, encoding='utf-8')
            try:
                B.helper_version(Path(d))
                got = True
            except SystemExit:
                got = False
            if got != ok:
                bad.append(f'VERSION {text!r}: accepted {got}, want {ok}')
    print('build_info_test ' + ('passed (VERSION ' + B.helper_version() + ')' if not bad else 'FAILED: ' + '; '.join(bad)))
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
