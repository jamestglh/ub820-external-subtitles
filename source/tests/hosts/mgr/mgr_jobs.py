"""apl_mgr's key filter tests, run by tests/run_tests.py.

  keys_filter_test      H: hosts/mgr/keys.c over the real key channel (platform/bus/keys.c) in a private
                        UB_BUS_ROOT, address/undefined/alignment sanitizers
  keys_filter_arm       Q: the same, static ARM under qemu-arm -cpu cortex-a9
"""
from pathlib import Path

HOST_SAN = ('-std=gnu11 -Wall -Wextra -Werror -Wno-unused-function -DUB_HOST_TEST -pthread -O1 -g '
            '-fsanitize=address,undefined,alignment -fno-sanitize-recover=all -fno-omit-frame-pointer')
ARM_STATIC = ('-std=gnu11 -static -mthumb -march=armv7-a -mfpu=neon -mfloat-abi=hard -Os -Wall -Wextra -Werror '
              '-Wno-unused-function -fno-strict-aliasing -DUB_HOST_TEST -pthread')
SOURCES = ['tests/hosts/mgr/keys_filter_test.c', 'platform/bus/sys.c', 'platform/bus/keys.c', 'platform/log/line.c']


def jobs(R):
    root = Path(R.ROOT)
    src = [R.linux(root / p) for p in SOURCES]

    def result(name, out, rc, base):
        line = [l for l in out.splitlines() if l.startswith(base + ' ')]
        good = not rc and bool(line) and ' passed' in line[-1]
        print(line[-1].replace(base, name, 1) if good else f'{name} FAILED' + chr(10) + out[-6000:])
        return good

    def run(name, cc, flags, runner):
        bus_root = f"'-DUB_BUS_ROOT=\"{R.TMP}/{name}\"'"
        rc, out = R.sh(R.cc_link(cc, f'{flags} {R.INCLUDE} {bus_root}', src, f'{R.TMP}/{name}', flags))
        if rc:
            print(f'{name} BUILD FAILED' + chr(10) + out[-6000:])
            return False
        rc, out = R.sh(f'{R.FIXTURE_LOCK} {runner}{R.TMP}/{name}')
        return result(name, out, rc, 'keys_filter_test')

    return [('keys_filter_test', lambda: run('keys_filter_test', 'gcc', HOST_SAN, '')),
            ('keys_filter_arm', lambda: run('keys_filter_arm', 'arm-linux-gnueabihf-gcc', ARM_STATIC, 'qemu-arm -cpu cortex-a9 '))]
