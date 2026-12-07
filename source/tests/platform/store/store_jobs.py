"""The one stick store and the ufs v3 tool, run by tests/run_tests.py.

Every command runs in the job's own bubblewrap sandbox (a private /tmp): the store and the tool use
the fixed paths /tmp/.ub820/store/..., the tests their worlds under /tmp (store_core_test's sysfs
/tmp/w with a FIFO for /dev/sdX, the fake stick /tmp/fake). Without the sandbox they run under the
suite's fixture lock.

  store_volume_test   H: platform/store/volume.c (partition tables, the FAT32 walk, extents), address,
                      undefined and alignment sanitizers
  store_ufs3_test     H: the real ufs v3 tool (-DUB_UFS_TOOL) against a fake libufs: identity, tie,
                      write and read sequences, every call boundary, records, descriptors
  store_grammar_test  H: platform/store/ufs_grammar.h against every trace the tool emits and every
                      single-record mutation of them
  engage_loop_test    H: engage's loop (platform/supervisor/engage_bus.c) with the real store on the
                      scripted tool, the real bus server and a client, the SYSTEM and CONFIG owners
  store_core_test     H: platform/store/store.c through its pull API with the scripted tool
                      store_fake_ufs (built next to it: the test reads it beside its own binary);
                      O1 takes the stick destinations from the headers that define them, hostkey.h's
                      through the compiler's macro dump (that header compiles only inside its module)
  store_volume_arm    Q: store_volume_test static for ARMv7 Thumb under qemu-arm -cpu cortex-a9
  store_ufs3_arm      Q: store_ufs3_test the same (the player's struct layouts, the kernel stat64
                      call, 32-bit longs; the grammar header runs inside it for every record)
  storage_set_test    H: platform/store/storage_set.c, the storage set of the running player:
                      every transition of the whole-row match, the kernel notes parser, the generated
                      storage_sets.h well-formed
  storage_set_arm     Q: storage_set_test static for ARMv7 Thumb under qemu-arm -cpu cortex-a9
  storage_set_extracts H: storage_set_test with the 1.82 and 1.85 extracts (UB820_V182 and its sibling
                      v185): each firmware's 7 files at their player paths hash to its generated row, and
                      both are set 1 (a gate test)
  submem_cover_test   H: K14 on the REAL bus (server.c, client.c over AF_UNIX, one session slot) and
                      the real store: a deferred COMMIT frozen, its producer process killed (GONE), the session
                      kept until the store settles the ref, the value on the stick, the slot free again
  ufs3_arm_link       L: tests/platform/store/ufs3_arm_link.sh, the tool linked for the player as
                      build.py links it (against the 1.82 libc 2.20 and libufs.so): GLIBC_2.4
                      only, the pinned imports, linux44_check; needs UB820_V182 (a gate test)
  ufs3_exit_scan      S: tests/platform/store/ufs3_exit_scan.py --self-test, the tool's exit funnel on
                      its source with its negative controls
"""
import shlex
import subprocess
import sys
from pathlib import Path

# the host build with ASan, UBSan and alignment checks; the ARM build static for the player's 32-bit ABI
HOST_SAN = ('-std=gnu11 -Wall -Wextra -Werror -Wno-unused-function -O1 -g -fsanitize=address,undefined,alignment '
            '-fno-sanitize-recover=all -fno-omit-frame-pointer -DUB_HOST_TEST')
ARM_STATIC = ('-std=gnu11 -Wall -Wextra -Werror -Wno-unused-function -O1 -g -static -mthumb -march=armv7-a -mfpu=neon '
              '-mfloat-abi=hard -DUB_HOST_TEST')
TOOL = ['tools/ufs/ufs3.c', 'tools/ufs/ufs3_disk.c', 'tools/ufs/ufs3_os.c', 'platform/store/volume.c', 'platform/store/ident.c']
TESTS = {
    'store_volume_test': (['tests/platform/store/store_volume_test.c', 'platform/store/volume.c'], ''),
    'store_ufs3_test': (['tests/platform/store/store_ufs3_test.c', *TOOL], '-DUB_UFS_TOOL'),
    'store_grammar_test': (['tests/platform/store/store_grammar_test.c', *TOOL], '-DUB_UFS_TOOL'),
    'store_core_test': (['tests/platform/store/store_core_test.c', 'platform/store/store.c', 'platform/store/ident.c',
                         'platform/bus/json.c', 'platform/bus/sys.c'], ''),
    # engage's loop with the real store, bus, SYSTEM and CONFIG owners
    'engage_loop_test': (['tests/platform/supervisor/engage_loop_test.c', 'platform/supervisor/engage_bus.c',
                          'platform/supervisor/system.c', 'platform/supervisor/config.c', 'platform/store/storage_set.c', 'platform/store/engage_cfg.c', 'platform/store/store.c',
                          'platform/store/ident.c', 'platform/bus/server.c', 'platform/bus/client.c', 'platform/bus/link.c',
                          'platform/bus/json.c', 'platform/bus/sys.c', 'platform/bus/dirs.c', 'platform/bus/blob.c',
                          'platform/bus/blob_reap.c', 'platform/os/sys.c', 'platform/log/log.c', 'platform/log/line.c'], ''),
    'storage_set_test': (['tests/platform/store/storage_set_test.c', 'platform/store/storage_set.c'], ''),
    # K14: the real bus server and client (the bus tests' SERVICE sources) with the real store;
    # UB_BUS_ROOT is added per binary below, as bus_jobs.py does
    'submem_cover_test': (['tests/platform/store/submem_cover_test.c', 'platform/store/store.c', 'platform/store/ident.c',
                           'platform/bus/sys.c', 'platform/bus/link.c', 'platform/bus/json.c', 'platform/bus/server.c',
                           'platform/bus/client.c', 'platform/bus/report.c', 'platform/bus/blob.c', 'platform/bus/blob_reap.c'],
                          '-pthread'),
}
FAKE_UFS = ['tests/platform/store/store_fake_ufs.c']


def jobs(R):
    root = Path(R.ROOT)

    def link_cmd(out, cc, flags, sources, extra):
        src = [R.linux(root / p) for p in sources]
        return R.cc_link(cc, f'{flags} {extra} {R.INCLUDE}', src, out, f'{flags} {extra}')

    def run(name, base, arm, args=''):
        sources, extra = TESTS[base]
        cc, flags, runner = ('arm-linux-gnueabihf-gcc', ARM_STATIC, 'qemu-arm -cpu cortex-a9 ') if arm else ('gcc', HOST_SAN, '')
        if base == 'store_core_test':
            # O1: hostkey.h's destination macros, as the preprocessor defines them
            ssh = R.linux(root / 'features' / 'ssh')
            dump = (f'gcc -std=gnu11 -dM -E {R.INCLUDE} -I{shlex.quote(ssh)} -include {shlex.quote(R.linux(root / "platform/store/ufs_abi.h"))} '
                    f'{shlex.quote(ssh + "/hostkey.h")} | grep -E "^#define STICK_HOSTKEY(_BAD)? " > {R.TMP}/o1_hostkey.h')
            extra = f'{extra} -include {R.TMP}/o1_hostkey.h'
        # a test that reads store_fake_ufs beside its own binary gets a directory of its own: two such
        # jobs run at once, and one relinking a shared copy while the other read it tore the reader's tool
        if base == 'submem_cover_test':
            extra = f"{extra} '-DUB_BUS_ROOT=\"{R.TMP}/{name}.bus\"'"
        fake = base in ('store_core_test', 'engage_loop_test', 'submem_cover_test')
        exe = f'{R.TMP}/{name}.d/{name}' if fake else f'{R.TMP}/{name}'
        cmd = (f'mkdir -p {R.TMP}/{name}.d && ' if fake else '') + link_cmd(exe, cc, flags, sources, extra)
        if base == 'store_core_test':
            cmd = dump + ' && ' + cmd
        if fake:
            cmd += ' && ' + link_cmd(f'{R.TMP}/{name}.d/store_fake_ufs', 'gcc', HOST_SAN, FAKE_UFS, '')
        rc, out = R.sh(cmd)
        if rc:
            print(f'{name} BUILD FAILED' + chr(10) + out[-6000:])
            return False
        # from the run directory: the tests leave nothing in source/
        rc, out = R.sh(f'cd {R.TMP} && {R.FIXTURE_LOCK} {runner}{exe}{args}')
        line = [l for l in out.splitlines() if l.startswith(base + ' ')]
        good = not rc and bool(line) and ' passed' in line[-1]
        print(line[-1].replace(base, name, 1) if good else f'{name} FAILED' + chr(10) + out[-6000:])
        return good

    def arm_link():
        import os
        v182 = os.environ.get('UB820_V182')
        if not (v182 and (Path(v182) / 'appfs' / 'dtvrec' / 'lib' / 'libufs.so').is_file()):
            if R.QUICK:
                print('ufs3_arm_link skipped (--quick, no firmware tree)')
            else:
                R.gate_skip('ufs3_arm_link', 'set UB820_V182 to analysis/v182')
            return True
        rc, out = R.sh(f'sh tests/platform/store/ufs3_arm_link.sh . {shlex.quote(R.linux(v182))} {R.TMP}/ufs3_link')
        line = [l for l in out.splitlines() if l.startswith('ufs3 ARM link: ')]
        good = not rc and bool(line)
        print(line[-1].replace('ufs3 ARM link: ', 'ufs3_arm_link passed: ', 1) if good else 'ufs3_arm_link FAILED' + chr(10) + out[-6000:])
        return good

    def extracts():
        import os
        v182 = os.environ.get('UB820_V182')
        v185 = v182 and Path(v182).parent / 'v185'
        if not (v182 and (Path(v182) / 'appfs' / 'dtvrec' / 'lib' / 'libufs.so').is_file()
                and (v185 / 'appfs' / 'dtvrec' / 'lib' / 'libufs.so').is_file()):
            if R.QUICK:
                print('storage_set_extracts skipped (--quick, no firmware trees)')
            else:
                R.gate_skip('storage_set_extracts', 'set UB820_V182 to analysis/v182 (with v185 beside it)')
            return True
        return run('storage_set_extracts', 'storage_set_test', False,
                   f' {shlex.quote(R.linux(v182))} {shlex.quote(R.linux(str(v185)))}')

    def exit_scan():
        r = subprocess.run([sys.executable, str(root / 'tests/platform/store/ufs3_exit_scan.py'), '--self-test', str(root)],
                           capture_output=True, text=True)
        print((r.stdout + r.stderr).strip() or 'ufs3_exit_scan FAILED (no output)')
        return not r.returncode

    return [*[(n, lambda n=n: run(n, n, False)) for n in TESTS],
            ('store_volume_arm', lambda: run('store_volume_arm', 'store_volume_test', True)),
            ('store_ufs3_arm', lambda: run('store_ufs3_arm', 'store_ufs3_test', True)),
            ('storage_set_arm', lambda: run('storage_set_arm', 'storage_set_test', True)),
            ('storage_set_extracts', extracts),
            ('ufs3_arm_link', arm_link), ('ufs3_exit_scan', exit_scan)]
