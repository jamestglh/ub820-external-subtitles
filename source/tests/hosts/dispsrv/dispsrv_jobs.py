"""apl_dispsrv's overlay manager and the GTK loop adapter, run by tests/run_tests.py.

  ui_loop_test          H: platform/ui/ui_loop.c on a level-triggered GDK 1.2 model (tests/hosts/dispsrv/gdk_model.h)
  ui_bus_test           H: platform/ui/ui_bus.c (a bus client as a loop source, the pull shape) with a fake client
  overlay_mgr_test      H: hosts/dispsrv/overlay_mgr.c over the real key channel and the real adapter
  overlay_mgr_arm       Q: the same, static ARM under qemu-arm -cpu cortex-a9
  menu_payload_sources  S: the menu tests build the payload "menu" (platform/ui/module.json): its own
                        sources through tests/hosts/dispsrv/menu_payload.h, then run_tests.py's UI_SLOT,
                        together the payload's list in its order
  menu_links_standalone S: each payload file that uses a Helper core link, compiled on its own as the
                        payload builds it: timing.c and encoding.c call the real cores (undefined there),
                        live_edit.c and sub_link.c define them (the unity test fixture cannot see a missing links.h)
"""
import re
from pathlib import Path

HOST_SAN = ('-std=gnu11 -Wall -Wextra -Werror -Wno-unused-function -DUB_HOST_TEST -pthread -O1 -g '
            '-fsanitize=address,undefined,alignment -fno-sanitize-recover=all -fno-omit-frame-pointer')
ARM_STATIC = ('-std=gnu11 -static -mthumb -march=armv7-a -mfpu=neon -mfloat-abi=hard -Os -Wall -Wextra -Werror '
              '-Wno-unused-function -fno-strict-aliasing -DUB_HOST_TEST -pthread')
TESTS = {
    'ui_loop_test': ['tests/hosts/dispsrv/ui_loop_test.c', 'platform/ui/ui_loop.c'],
    'ui_bus_test': ['tests/hosts/dispsrv/ui_bus_test.c', 'platform/ui/ui_bus.c', 'platform/ui/ui_loop.c'],
    'overlay_mgr_test': ['tests/hosts/dispsrv/overlay_mgr_test.c', 'platform/ui/ui_loop.c', 'platform/bus/sys.c',
                         'platform/bus/keys.c', 'platform/bus/dirs.c'],
}


def jobs(R):
    root = Path(R.ROOT)

    def run(name, base, cc, flags, runner):
        src = [R.linux(root / p) for p in TESTS[base]]
        bus_root = f"'-DUB_BUS_ROOT=\"{R.TMP}/{name}\"'"
        rc, out = R.sh(R.cc_link(cc, f'{flags} {R.INCLUDE} {bus_root}', src, f'{R.TMP}/{name}', flags))
        if rc:
            print(f'{name} BUILD FAILED' + chr(10) + out[-6000:])
            return False
        rc, out = R.sh(f'{R.FIXTURE_LOCK} {runner}{R.TMP}/{name}')
        line = [l for l in out.splitlines() if l.startswith(base + ' ')]
        good = not rc and bool(line) and ' passed' in line[-1]
        print(line[-1].replace(base, name, 1) if good else f'{name} FAILED' + chr(10) + out[-6000:])
        return good

    def menu_sources():
        text = (root / 'tests/hosts/dispsrv/menu_payload.h').read_text(encoding='utf-8')
        unity = re.findall(r'^#include "([^"]+\.c)"', text, re.M)
        payload = R.B.payload_sources('ui', 'menu')
        got = unity + list(R.UI_SLOT)
        if got != payload:
            print('menu_payload_sources FAILED' + chr(10) + f'  payload "menu": {payload}' + chr(10) + f'  the tests: {got}')
            return False
        print(f'menu_payload_sources passed ({len(unity)} through menu_payload.h, {len(R.UI_SLOT)} linked)')
        return True

    # (file, symbol, 'U' referenced / 'T' defined)
    LINKS = [('features/subtitles/ui/timing.c', 'ub_sync_link_core', 'U'), ('features/subtitles/ui/encoding.c', 'ub_enc_link_core', 'U'),
             ('features/subtitles/ui/live_edit.c', 'ub_sync_link_core', 'T'), ('features/subtitles/ui/sub_link.c', 'ub_enc_link_core', 'T')]

    def links_standalone():
        bad = []
        for f in sorted({f for f, _, _ in LINKS}):
            obj = f'{R.TMP}/links_{Path(f).stem}.o'
            rc, out = R.sh(f"gcc -std=gnu11 -w {R.INCLUDE} -c '{R.linux(root / f)}' -o '{obj}' && nm '{obj}'")
            if rc:
                bad.append(f'{f}: does not compile on its own{chr(10)}{out[-2000:]}')
                continue
            for g, sym, kind in LINKS:
                if g == f and not re.search(kind + r'\s+' + sym + r'(\s|$)', out, re.M):
                    bad.append(f'{f}: {sym} not {"referenced" if kind == "U" else "defined"} (the UNLINKED fallback?)')
        print('menu_links_standalone ' + ('passed (timing.c, encoding.c call the cores; live_edit.c, sub_link.c define them)' if not bad
                                          else 'FAILED' + chr(10) + chr(10).join(bad)))
        return not bad

    return [('menu_payload_sources', menu_sources), ('menu_links_standalone', links_standalone),
            ('ui_loop_test', lambda: run('ui_loop_test', 'ui_loop_test', 'gcc', HOST_SAN, '')),
            ('ui_bus_test', lambda: run('ui_bus_test', 'ui_bus_test', 'gcc', HOST_SAN, '')),
            ('overlay_mgr_test', lambda: run('overlay_mgr_test', 'overlay_mgr_test', 'gcc', HOST_SAN, '')),
            ('overlay_mgr_arm', lambda: run('overlay_mgr_arm', 'overlay_mgr_test', 'arm-linux-gnueabihf-gcc', ARM_STATIC,
                                            'qemu-arm -cpu cortex-a9 '))]
