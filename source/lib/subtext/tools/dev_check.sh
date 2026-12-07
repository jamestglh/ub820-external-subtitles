#!/bin/bash
# Quick developer loop for lib/subtext (WSL): host ASan/UBSan + alignment, C99 pedantic,
# ARM qemu unit test, ARM Classic parity test against the firmware FreeType. The API, the
# shared object, its link gates and the isolation test: tests/run_tests.py (subtext_check).
#   UB820_V182=<the 1.82 firmware extract>  UB820_CLASSIC_GOLDEN=<ub820_subcap_native.raw>
set -e
cd "$(dirname "$0")/../../.."          # source/
T=${TMPDIR:-/tmp}/subtext-dev; mkdir -p "$T"
# the library's sources and the unit tests' define: the same list as run_tests.py (subtext_build.py, SUBTEXT_SRC)
LIB=$(python3 -c "import sys; sys.path.insert(0, 'lib/subtext'); import subtext_build as SB; print(' '.join(s for s in SB.CORE_SOURCES if not s.endswith('st_api.c')))")
UT="-DUB_HOST_TEST"
W="-Wall -Wextra -Werror -I."          # the one include root: source/
for f in $LIB; do gcc -std=c99 -pedantic $W -c "$f" -o "$T/c99.o"; done; echo "c99 pedantic ok"
gcc -std=gnu11 $W -O1 -g -fsanitize=address,undefined,alignment -fno-sanitize-recover=all $UT tests/lib/subtext/subtext_test.c $LIB -o "$T/subtext_asan" && "$T/subtext_asan"
ARMF="-mthumb -march=armv7-a -mfpu=neon -mfloat-abi=hard -O2 $W -fstack-protector-strong"
arm-linux-gnueabihf-gcc -std=gnu11 -static $ARMF $UT -DST_FUZZ_ITERS=1000 tests/lib/subtext/subtext_test.c $LIB -o "$T/subtext_arm" && qemu-arm -cpu cortex-a9 "$T/subtext_arm"
V182=$(realpath "${UB820_V182:-../../../../analysis/v182}")
if [ -f "$V182/rootfs/usr_root/lib/libfreetype.so.6.3.22" ]; then
  mkdir -p "$T/fw"; cp "$V182/rootfs/usr_root/lib/libfreetype.so.6.3.22" "$T/fw/"; cp "$V182/rootfs/usr_root/lib/libz.so.1.2.8" "$T/fw/libz.so"; cp "$V182/romfs/local/fonts/f015003t.ttf" "$T/fw/"
  arm-linux-gnueabihf-gcc -std=gnu11 $ARMF tests/lib/subtext/subtext_classic_test.c $LIB -ldl -o "$T/subtext_classic_arm"
  qemu-arm -cpu cortex-a9 -L /usr/arm-linux-gnueabihf -E LD_LIBRARY_PATH="$T/fw" "$T/subtext_classic_arm" "$T/fw/libfreetype.so.6.3.22" "$T/fw/f015003t.ttf" ${UB820_CLASSIC_GOLDEN:+"$UB820_CLASSIC_GOLDEN"}
  arm-linux-gnueabihf-gcc -std=gnu11 $ARMF tests/lib/subtext/subtext_layout_test.c $LIB -ldl -o "$T/subtext_layout_arm"
  qemu-arm -cpu cortex-a9 -L /usr/arm-linux-gnueabihf -E LD_LIBRARY_PATH="$T/fw" "$T/subtext_layout_arm" "$T/fw/libfreetype.so.6.3.22" "$T/fw/f015003t.ttf" ${UB820_CLASSIC_CAPTURES:+"$UB820_CLASSIC_CAPTURES"}
else echo "classic: skipped (no firmware at $V182)"; fi
