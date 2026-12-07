#!/bin/sh
# Links the v3 store tool for the player as build.py's build_tool() links it (same flags,
# against the stock 1.82 libc 2.20 and libufs.so), plus platform/store/{volume,ident}.c and
# tools/ufs/ufs3_{disk,os}.c with -DUB_UFS_TOOL and the project include root, then checks what the binary needs from the player:
# only GLIBC_2.4 symbol versions, the imports listed below (UFS_Stat, and no folder
# handle call: UFS_OpenDir, UFS_ReadDir, UFS_CloseDir are absent), and linux44_check (no syscall the
# player's kernel 4.4 lacks).
# Usage (WSL): sh ufs3_arm_link.sh <source dir> <1.82 extract dir> <out dir>
set -eu
SRC=$1; V182=$2; OUT=$3
mkdir -p "$OUT"
LIBC="$V182/rootfs/lib/libc-2.20-2014.11.so"
LIBUFS="$V182/appfs/dtvrec/lib/libufs.so"
arm-linux-gnueabihf-gcc -std=gnu11 -mthumb -march=armv7-a -mfpu=neon -mfloat-abi=hard -Os -Wall -Wextra -Werror \
 -fno-stack-protector -fno-builtin -ffreestanding -nostdlib -nostartfiles -DUB_UFS_TOOL -I "$SRC" \
 -Wl,--dynamic-linker=/lib/ld-linux-armhf.so.3 -Wl,--disable-new-dtags \
 -Wl,-rpath=/usr/X11R6/lib:/usr/dtvrec/lib:/lib:/usr/lib:/usr/local/lib \
 -Wl,--hash-style=sysv -Wl,--build-id=none -Wl,--allow-shlib-undefined -Wl,-z,norelro \
 "$SRC/tools/ufs/ufs3.c" "$SRC/tools/ufs/ufs3_disk.c" "$SRC/tools/ufs/ufs3_os.c" "$SRC/platform/store/volume.c" "$SRC/platform/store/ident.c" \
 "$LIBC" "$LIBUFS" -lgcc -o "$OUT/ufs3"
cp "$OUT/ufs3" "$OUT/ufs3.full"
arm-linux-gnueabihf-strip "$OUT/ufs3"
V=$(arm-linux-gnueabihf-readelf -V "$OUT/ufs3" | grep -o 'Name: GLIBC_[0-9.]*' | sort -u | tr '\n' ' ')
[ "$V" = "Name: GLIBC_2.4 " ] || { echo "FAIL: symbol versions: $V"; exit 1; }
arm-linux-gnueabihf-readelf --dyn-syms -W "$OUT/ufs3" | awk '$7=="UND" && $8!="" {sub(/@.*/,"",$8); print $8}' | sort -u > "$OUT/ufs3.imports"
cat > "$OUT/ufs3.expected" <<'EOF'
UFS_Close
UFS_GetMediaInfo
UFS_Init
UFS_MkDir
UFS_Open
UFS_Read
UFS_Rename
UFS_Stat
UFS_Unlink
UFS_Write
__errno_location
close
flock
open
open64
pread64
read
readlink
rename
signal
syscall
unlink
write
EOF
diff "$OUT/ufs3.expected" "$OUT/ufs3.imports" || { echo "FAIL: imports differ from the expected set"; exit 1; }
arm-linux-gnueabihf-objdump -d "$OUT/ufs3.full" > "$OUT/ufs3.dis"
python3 "$SRC/linux44_check.py" "$OUT/ufs3.dis" "$OUT/ufs3.full" ufs3 > "$OUT/ufs3.linux44" 2>&1 || { cat "$OUT/ufs3.linux44"; echo "FAIL: linux44_check"; exit 1; }
echo "ufs3 ARM link: $(wc -c < "$OUT/ufs3") bytes, GLIBC_2.4 only, imports as expected, linux44_check passed"
