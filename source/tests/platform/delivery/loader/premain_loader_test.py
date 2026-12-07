"""The pre-main loader (platform/delivery/loader/premain.c) in the REAL Class A programs of firmware 1.82
and 1.85, with their real library closure, under qemu-arm and the player's own ld-2.20/libc-2.20.

    python source/tests/platform/delivery/loader/premain_loader_test.py [<analysis dir with v182/ and v185/>]

Plans come from the helper's own builder (platform/delivery/plan_build.c via tests/fixtures/plan_tool.c) and the
real embedded payloads. Each program starts directly (qemu -L sysroot: /proc/self/exe is the program),
the loader (test build: PREMAIN_TEST_EXIT verifies every installed byte and exits before main) applies
the plan. Cases: every program of both firmware; a payload hook in a library (libnavi_api.so); negative plans (identity, loader ABI, hook not stock,
missing import, guard mismatch, corrupt table, no plan, several threads, shield provider identity, no
marker); EVW2 only for legacy plans; the /proc/self/mem primitive end to end; F1 a patch across a page
boundary with the kernel's partial mprotect modelled (the unit is undone, no page loses PROT_EXEC; a
restoration that cannot succeed ends in _exit(125) before main);
F5 inherited LD_PRELOAD (only our token leaves, the marker goes); qemu -strace: no clone() before the
constructor and no ptrace. Results: results.json and run.log in UB820_LOADER_TEST_OUTPUT (default:
<worktree>/analysis/premain-loader-test/). Firmware files are never modified; LOADER.MKV is not used.
"""
from pathlib import Path
import json, os, re, shlex, subprocess, sys

# source/: the nearest directory above with build.py (the test's own depth may change)
ROOT = next(p for p in Path(__file__).resolve().parents if (p / 'build.py').is_file())


def linux(p):
    s = str(Path(p).resolve()).replace('\\', '/')
    return '/mnt/' + s[0].lower() + s[2:] if os.name == 'nt' else s


def find_analysis():
    if len(sys.argv) > 1:
        return Path(sys.argv[1])
    for up in [ROOT.parent, *ROOT.parents]:
        if (up / 'analysis' / 'v182' / 'appfs' / 'dtvrec' / 'bin' / 'apl_bdv').is_file():
            return up / 'analysis'
    return None


def main():
    ana = find_analysis()
    if not ana:
        print('premain_loader_test skipped (no analysis/v182 and v185 firmware extracts found)')
        return 0
    out = Path(os.environ.get('UB820_LOADER_TEST_OUTPUT', ROOT.parent / 'analysis' / 'premain-loader-test'))
    out.mkdir(parents=True, exist_ok=True)
    W = '/tmp/ub820-premain-qemu'
    A, S = linux(ana), linux(ROOT)
    script = r'''
set -u
W=%(W)s
# paths without spaces for the unquoted uses below
ln -sfn %(A)s /tmp/ub820-pm-analysis; ln -sfn %(S)s /tmp/ub820-pm-source; A=/tmp/ub820-pm-analysis; S=/tmp/ub820-pm-source
rm -rf $W; mkdir -p $W/pm/r $W/out $W/nw
CF="-std=gnu11 -mthumb -march=armv7-a -mfpu=neon -mfloat-abi=hard -Os -Wall -Wextra -Werror"
L="$A/v182/rootfs/lib"
arm-linux-gnueabihf-gcc $CF -shared -fPIC -nostdlib -fno-stack-protector -DUB_PREMAIN_TEST -DUB_PREMAIN_DIR="\"$W/pm\"" -DUB_PREMAIN_LOG="\"$W/sub.log\"" -DUB_NATIVE_WAIT_DIR="\"$W/nw\"" \
  -Wl,--hash-style=sysv -Wl,-z,defs -I$S -I$S/generated -o $W/pm/libub_premain.so $S/platform/delivery/loader/premain.c "$L/libdl-2.20-2014.11.so" "$L/libc-2.20-2014.11.so" -lgcc || exit 11
echo "loader versions: $(arm-linux-gnueabihf-readelf -V $W/pm/libub_premain.so | grep -o 'GLIBC_[0-9.]*' | sort -u | tr '\n' ' ')"
echo "loader exports: $(arm-linux-gnueabihf-readelf --dyn-syms -W $W/pm/libub_premain.so | awk '$7!="UND" && $5=="GLOBAL" {print $8}' | tr '\n' ' ')"
printf 'void other_ctor(void){}\n' > $W/other.c; arm-linux-gnueabihf-gcc $CF -shared -fPIC -o $W/other.so $W/other.c || exit 12
gcc -std=gnu11 -O1 -Wall -Wextra -Werror -Wno-unused-function -Wno-misleading-indentation -DUB_HOST_TEST -I$S -I$S/generated -o $W/plan_tool $S/tests/fixtures/plan_tool.c \
  $S/platform/delivery/plan_build.c $S/platform/delivery/injector.c $S/platform/os/sys.c $S/platform/log/log.c $S/platform/log/line.c $S/generated/payloads.c "-DUB_LOG_FILE=\"$W/tool.log\"" || exit 13
for v in v182 v185; do
 R="$A/$v"; F=$W/farm-$v; X=$W/sysroot-$v; mkdir -p $F $X/lib
 ln -s "$R/rootfs/lib/ld-2.20-2014.11.so" $X/lib/ld-linux-armhf.so.3
 for d in "$R/appfs/dtvrec/lib" "$R/rootfs/lib" "$R/rootfs/usr_root/lib" "$R/rootfs/usr_root/X11R6/lib"; do
  for f in "$d"/*; do
   [ -f "$f" ] || continue; head -c4 "$f" | grep -q ELF || continue
   b=$(basename "$f"); [ -e "$F/$b" ] || ln -s "$f" "$F/$b"
   so=$(arm-linux-gnueabihf-readelf -d "$f" 2>/dev/null | sed -n 's/.*Library soname: \[\(.*\)\]/\1/p')
   [ -n "$so" ] && [ ! -e "$F/$so" ] && ln -s "$f" "$F/$so"
   case "$b" in libz.so.*) [ -e "$F/libz.so" ] || ln -s "$f" "$F/libz.so";; esac
  done
 done
done
run(){ # run <case> <fw> <program> <plan dir> [env...]
 c=$1; v=$2; p=$3; d=$4; shift 4
 R="$A/$v"; F=$W/farm-$v; X=$W/sysroot-$v
 rm -f $W/pm/*.plan $W/pm/r/* $W/nw/*; [ -n "$d" ] && cp $d/*.plan $W/pm/ 2>/dev/null
 o=$(timeout 60 qemu-arm -L $X -E LD_LIBRARY_PATH=$F -E LD_PRELOAD=$W/pm/libub_premain.so -E UB820_PREMAIN=v1 -E PREMAIN_TEST_EXIT=1 -E PREMAIN_QEMU=1 "$@" "$R/appfs/dtvrec/bin/$p" 2>&1; echo "EXIT=$?")
 x=$(echo "$o" | sed -n 's/^EXIT=//p'); o=$(echo "$o" | grep PREMAIN | tail -1)
 # EVW2 = a live-stop authorization (legacy plans only); the receipt's write primitive
 echo "CASE $c $v $p :: $o exit=$x evw2=$(cat $W/nw/*.ready 2>/dev/null | grep -c '^EVW2 ') receipt_write=$(sed -n 's/.* write=\([a-z]*\).*/\1/p' $W/pm/r/* 2>/dev/null | head -1)"
}
plan(){ # plan <dir> <fw> <program> <flags> options...
 d=$1; v=$2; p=$3; fl=$4; shift 4; mkdir -p $d
 vi=0; [ $v = v185 ] && vi=1
 R="$A/$v"
 $W/plan_tool $d/$p.plan "$R/appfs/dtvrec/bin/$p" $p $vi $fl "libev=$(readlink -f $W/farm-$v/libev.so)" "libufs=$(readlink -f $W/farm-$v/libufs.so)" "$@" >/dev/null || echo "PLAN FAILED $d $p"
}
for v in v182 v185; do
 plan $W/out/$v-bdv $v apl_bdv 0 unit=precision region=2 uop=unlock
 run real $v apl_bdv $W/out/$v-bdv
 plan $W/out/$v-bdplay $v apl_meda_bdplay 0 unit=engine
 run real $v apl_meda_bdplay $W/out/$v-bdplay
 plan $W/out/$v-setting $v apl_setting 0 unit=settings
 run real $v apl_setting $W/out/$v-setting
 plan $W/out/$v-dvdv $v apl_meda_dvdv 0 "navi=$(readlink -f $W/farm-$v/libnavi_api.so)" dvd=free,3 uop=unlock
 run real $v apl_meda_dvdv $W/out/$v-dvdv
 # a pre-main payload whose hook lies in a library (libnavi_api.so PSDEC_MOC_SendMoniAttr), beside region_dvd there
 plan $W/out/$v-navihook $v apl_meda_dvdv 0 "navi=$(readlink -f $W/farm-$v/libnavi_api.so)" navihook=2a36f698 dvd=free,3
 run library-hook $v apl_meda_dvdv $W/out/$v-navihook
 # every unit of apl_meda_dvdv's libnavi_api.so at once: region (gate and source), the PAL DVD payload's two hooks, disc controls
 plan $W/out/$v-combined $v apl_meda_dvdv 0 "navi=$(readlink -f $W/farm-$v/libnavi_api.so)" dvd=free,3 palnavi uop=unlock
 run combined-dvd $v apl_meda_dvdv $W/out/$v-combined
done
v=v182
cp $W/out/$v-bdv/apl_bdv.plan $W/out/$v-bdv/apl_meda_bdplay.plan; mkdir -p $W/out/id; cp $W/out/$v-bdv/apl_bdv.plan $W/out/id/apl_meda_bdplay.plan
run identity $v apl_meda_bdplay $W/out/id
plan $W/out/abi $v apl_bdv 0 unit=precision region=2 abi; run loader-abi $v apl_bdv $W/out/abi
plan $W/out/notstock $v apl_bdv 0 notstock unit=precision region=2; run hook-not-stock $v apl_bdv $W/out/notstock
plan $W/out/import $v apl_bdv 0 import unit=precision region=2; run missing-import $v apl_bdv $W/out/import
# a replacement symbol outside the payload image: that unit refused before any byte changes
plan $W/out/badsym $v apl_bdv 0 badsym unit=precision region=2; run bad-replacement $v apl_bdv $W/out/badsym
# DVD auto: gate unit + source unit guarded by the decided disc's IFO (here a stand-in file), both outcomes
N="navi=$(readlink -f $W/farm-$v/libnavi_api.so)"
plan $W/out/dvdauto $v apl_meda_dvdv 0 "$N" dvd=free,stock dvdauto=stock,3 guard=$A/v182/rootfs/etc/fstab; run dvd-auto-same-disc $v apl_meda_dvdv $W/out/dvdauto
plan $W/out/dvdother $v apl_meda_dvdv 0 "$N" dvd=free,stock dvdauto=stock,3 guardbad=$A/v182/rootfs/etc/fstab; run dvd-auto-other-disc $v apl_meda_dvdv $W/out/dvdother
plan $W/out/guard $v apl_bdv 0 unit=precision region=2 guardbad=$A/v182/rootfs/etc/fstab; run guard-mismatch $v apl_bdv $W/out/guard
plan $W/out/guardok $v apl_bdv 0 unit=precision region=2 guard=$A/v182/rootfs/etc/fstab; run guard-holds $v apl_bdv $W/out/guardok
# the same identity, other content (a disc reusing inode and size): the unit is skipped
plan $W/out/guardcontent $v apl_bdv 0 unit=precision region=2 guardcontent=$A/v182/rootfs/etc/fstab; run guard-content $v apl_bdv $W/out/guardcontent
plan $W/out/corrupt $v apl_bdv 0 unit=precision misalign; run corrupt $v apl_bdv $W/out/corrupt
run no-plan $v apl_bdv ""
# C4: the libev identity in the plan is not the library that provides EV_wait_message: no shield
mkdir -p $W/out/badlibev
$W/plan_tool $W/out/badlibev/apl_bdv.plan "$A/$v/appfs/dtvrec/bin/apl_bdv" apl_bdv 0 0 "libev=$(readlink -f $W/farm-$v/libufs.so)" "libufs=$(readlink -f $W/farm-$v/libufs.so)" unit=precision region=2 >/dev/null
run provider-identity $v apl_bdv $W/out/badlibev
# C4: the /proc/self/mem primitive end to end (plan flag WRITE_MEM)
plan $W/out/mem $v apl_bdv 1 unit=precision region=2; run write-mem $v apl_bdv $W/out/mem
# C4: no marker (not started by our launcher): the constructor returns at once, no receipt
rm -f $W/pm/*.plan $W/pm/r/*; cp $W/out/$v-bdv/apl_bdv.plan $W/pm/
o=$(timeout 8 qemu-arm -L $W/sysroot-$v -E LD_LIBRARY_PATH=$W/farm-$v -E LD_PRELOAD=$W/pm/libub_premain.so -E PREMAIN_TEST_EXIT=1 -E PREMAIN_QEMU=1 "$A/$v/appfs/dtvrec/bin/apl_bdv" 2>&1 | grep -c PREMAIN); echo "CASE no-marker $v apl_bdv :: premain_lines=$o receipts=$(ls $W/pm/r | wc -l)"
o=$(timeout 60 qemu-arm -L $W/sysroot-$v -E LD_LIBRARY_PATH=$W/farm-$v -E LD_PRELOAD=$W/pm/libub_premain.so -E UB820_PREMAIN=v1 -E PREMAIN_TEST_EXIT=1 "$A/$v/appfs/dtvrec/bin/apl_bdv" 2>&1 | grep PREMAIN | tail -1); echo "CASE threads $v apl_bdv :: $o"
# F1: a patch across a page boundary of apl_bdv text, the kernel's partial mprotect on the first try
plan $W/out/span $v apl_bdv 0 unit=precision span=0x63000
run span-clean $v apl_bdv $W/out/span
run span-partial-mprotect $v apl_bdv $W/out/span -E UB820_PREMAIN_FAULT=mprotect-partial:1
run span-restore-fails-once $v apl_bdv $W/out/span -E UB820_PREMAIN_FAULT=mprotect-fail:8
# C4: the restoration itself cannot succeed: _exit(125) before main, logged
: > $W/sub.log; run span-restore-never $v apl_bdv $W/out/span -E UB820_PREMAIN_FAULT=mprotect-fail-from:8
echo "CASE span-restore-never-log $v apl_bdv :: $(cat $W/sub.log 2>/dev/null)"
# F5: inherited preloads
cp $W/other.so $W/pm/other.so
o=$(timeout 60 qemu-arm -L $W/sysroot-$v -E LD_LIBRARY_PATH=$W/farm-$v:$W/pm -E "LD_PRELOAD=$W/pm/libub_premain.so other.so" -E UB820_PREMAIN=v1 -E PREMAIN_TEST_EXIT=1 -E PREMAIN_QEMU=1 "$A/$v/appfs/dtvrec/bin/apl_bdv" 2>&1 | grep PREMAIN | tail -1); echo "CASE inherited-preload $v apl_bdv :: $o"
# strace: guest threads before the constructor, ptrace anywhere
for v in v182 v185; do for p in apl_bdv apl_meda_bdplay apl_meda_dvdv apl_setting; do
 d=$W/out/$v-$(echo $p | sed 's/apl_meda_//;s/apl_//'); [ -d $d ] || d=$W/out/$v-bdv
 rm -f $W/pm/*.plan; cp $d/*.plan $W/pm/
 timeout 60 qemu-arm -strace -L $W/sysroot-$v -E LD_LIBRARY_PATH=$W/farm-$v -E LD_PRELOAD=$W/pm/libub_premain.so -E UB820_PREMAIN=v1 -E PREMAIN_TEST_EXIT=1 -E PREMAIN_QEMU=1 "$A/$v/appfs/dtvrec/bin/$p" > $W/strace.log 2>&1
 m=$(grep -n '/proc/self/task' $W/strace.log | head -1 | cut -d: -f1); [ -n "$m" ] || m=0
 echo "STRACE $v $p marker=$m clone_before=$(head -n $m $W/strace.log | grep -c 'clone(') clone_total=$(grep -c 'clone(' $W/strace.log) ptrace=$(grep -cE '(^| )(ptrace|process_vm_writev|process_vm_readv)\(' $W/strace.log)"
done; done
''' % dict(W=W, A=shlex.quote(A), S=shlex.quote(S))
    (out / 'run.sh').write_text(script, newline='\n')
    keep = [A, S, linux(out)]
    r = subprocess.run(['wsl.exe', '-d', 'Ubuntu', '--', *private_tmp(keep), 'bash', linux(out / 'run.sh')] if os.name == 'nt' else [*private_tmp(keep), 'bash', str(out / 'run.sh')],
                       capture_output=True, text=True, encoding='utf-8', errors='replace', timeout=3000)
    log = r.stdout + r.stderr
    (out / 'run.log').write_text(log)
    cases = {}
    for m in re.finditer(r'^CASE (\S+) (\S+) (\S+) :: (.*)$', log, re.M):
        cases.setdefault(m.group(1), []).append(dict(fw=m.group(2), program=m.group(3), line=m.group(4)))
    stra = [dict(zip(('fw', 'program'), m.groups()[:2]), **{k: int(v) for k, v in re.findall(r'(\w+)=(\d+)', m.group(3))})
            for m in re.finditer(r'^STRACE (\S+) (\S+) (.*)$', log, re.M)]
    def has(name, *needles, n=1):
        got = cases.get(name, [])
        return len(got) >= n and all(all(x in c['line'] for x in needles) for c in got)
    checks = {
        'real programs, both firmware: every unit installed, verify PASS, shield ready':
            has('real', 'verify=PASS(0)', 'shield=0', n=8) and not any(':' + s + ':' in c['line'] for c in cases.get('real', []) for s in ('import', 'gateway', 'site-not-stock', 'commit')),
        'apl_bdv: precision_source + region_bd_source + uop_bd installed together (1.82, 1.85)':
            sum(all(u in c['line'] for u in ('unit=external_subtitles_precision_source:installed', 'unit=region_bd_source:installed', 'unit=uop_bd:installed')) for c in cases.get('real', [])) == 2,
        'identity: another program refused': has('identity', 'refused=identity'),
        'loader ABI refused': has('loader-abi', 'refused=loader-abi'),
        'hook not stock: that unit skipped, region still installed':
            has('hook-not-stock', 'unit=external_subtitles_precision_source:site-not-stock', 'unit=region_bd_source:installed', 'verify=PASS'),
        'missing import: unit skipped, process starts': has('missing-import', 'missing=pthread_creatX', ':import:', 'unit=region_bd_source:installed'),
        'replacement outside the image: that unit refused, region still installed':
            has('bad-replacement', 'unit=external_subtitles_precision_source:replacement', 'unit=region_bd_source:installed', 'verify=PASS(0)'),
        'DVD auto, same disc: gate and source units installed, verified':
            has('dvd-auto-same-disc', 'unit=region_dvd:installed', 'unit=region_dvd_auto:installed', 'verify=PASS(0)'),
        'DVD auto, another disc: the gate stays, the source unit skipped':
            has('dvd-auto-other-disc', 'unit=region_dvd:installed', 'unit=region_dvd_auto:guard', 'verify=PASS(0)'),
        'guard mismatch: region unit skipped': has('guard-mismatch', 'unit=region_bd_source:guard', 'unit=external_subtitles_precision_source:installed'),
        'guard holds: region unit installed (identity and content)': has('guard-holds', 'unit=region_bd_source:installed'),
        'guard content differs (same identity): region unit skipped': has('guard-content', 'unit=region_bd_source:guard-content', 'unit=external_subtitles_precision_source:installed'),
        'corrupt plan refused': has('corrupt', 'refused=plan-invalid'),
        'no plan: stock': has('no-plan', 'refused=no-plan'),
        'several threads: stock': has('threads', 'refused=threads'),
        'F1 clean: page-crossing patch installed': has('span-clean', 'unit=span_patch:installed', 'verify=PASS(0)'),
        'F1 partial mprotect: unit undone, no page lost PROT_EXEC, other units stay':
            has('span-partial-mprotect', 'unit=span_patch:commit', 'unit=external_subtitles_precision_source:installed', 'verify=PASS(0)'),
        'F1 restore failure once: unit undone, verified': has('span-restore-fails-once', 'unit=span_patch:commit', 'verify=PASS(0)'),
        'no EVW2 stop receipt anywhere (removed after M4)': has('real', 'evw2=0', n=8),
        'apl_meda_dvdv: region_dvd and uop_dvd installed together in libnavi_api.so (1.82, 1.85)':
            sum('unit=region_dvd:installed' in c['line'] and 'unit=uop_dvd:installed' in c['line'] for c in cases.get('real', []) if c['program'] == 'apl_meda_dvdv') == 2,
        'apl_meda_dvdv: a payload hook in libnavi_api.so installed and verified beside region_dvd (1.82, 1.85)':
            has('library-hook', 'unit=native_events_launch:installed', 'unit=region_dvd:installed', 'verify=PASS(0)', n=2),
        'apl_meda_dvdv: region_dvd, the PAL DVD payload and uop_dvd installed together in libnavi_api.so, verified (1.82, 1.85)':
            has('combined-dvd', 'unit=dvd_pal_navi:installed', 'unit=region_dvd:installed', 'unit=uop_dvd:installed', 'verify=PASS(0)', n=2),
        'apl_meda_bdplay (one engine): the engine payload installed, no ESL style or outline unit, no live-stop authorization (1.82, 1.85)':
            sum(all(u in c['line'] for u in ('unit=external_subtitles_engine:installed', 'evw2=0')) and 'external_subtitles_style' not in c['line'] and 'external_subtitles_outline' not in c['line']
                for c in cases.get('real', []) if c['program'] == 'apl_meda_bdplay') == 2,
        'apl_setting: settings installed, no live-stop authorization (1.82, 1.85)':
            sum('unit=ui_settings:installed' in c['line'] and 'evw2=0' in c['line'] for c in cases.get('real', []) if c['program'] == 'apl_setting') == 2,
        'receipts name the write primitive: mprotect by default': has('real', 'receipt_write=mprotect', n=8),
        'WRITE_MEM end to end: both units installed through /proc/self/mem, verified':
            has('write-mem', 'unit=external_subtitles_precision_source:installed', 'unit=region_bd_source:installed', 'verify=PASS(0)', 'receipt_write=mem'),
        'shield provider identity: libev role not matching the provider, shield refused (-5)':
            has('provider-identity', 'shield=-5', 'unit=region_bd_source:installed', 'evw2=0'),
        'no marker: stock, no loader output, no receipt': has('no-marker', 'premain_lines=0', 'receipts=0'),
        'restoration impossible: _exit(125) before main, logged':
            has('span-restore-never', 'exit=125') and has('span-restore-never-log', 'restoration not verifiable'),
        'F5 inherited preload: only our token removed, marker gone':
            has('inherited-preload', 'LD_PRELOAD=[other.so]', 'marker=gone'),
        'F5 our token alone: LD_PRELOAD unset': has('real', 'LD_PRELOAD=[(unset)]', 'marker=gone', n=8),
        'strace: no clone() before the constructor, no ptrace (8 runs)':
            len(stra) == 8 and all(s['marker'] > 0 and s['clone_before'] == 0 and s['ptrace'] == 0 for s in stra),
    }
    report = dict(checks=checks, cases=cases, strace=stra, analysis=str(ana))
    (out / 'results.json').write_text(json.dumps(report, indent=2) + '\n')
    for k, v in checks.items():
        print(('PASS ' if v else 'FAIL ') + k)
    ok = all(checks.values())
    print('premain_loader_test ' + ('passed' if ok else 'FAILED') + f' ({sum(checks.values())}/{len(checks)} checks; {out})')
    if not ok:
        print(log[-4000:])
    return 0 if ok else 1


def private_tmp(keep):
    """bwrap arguments giving the script its own /tmp: its work paths there are fixed, and a run
    in another tree at the same time would share them. keep: the paths the script needs (tree,
    firmware, output), bound back when they lie under /tmp. None without bubblewrap."""
    if any(p.rstrip('/') == '/tmp' for p in keep):
        return []   # a needed path is /tmp itself: no private /tmp possible
    back = [x for p in keep if p.startswith('/tmp/') for x in ('--bind', p, p)]
    args = ['bwrap', '--dev-bind', '/', '/', '--tmpfs', '/tmp', *back, '--die-with-parent', '--']
    probe = (['wsl.exe', '-d', 'Ubuntu', '-e'] if os.name == 'nt' else []) + args + ['true']
    try:
        return args if subprocess.run(probe, capture_output=True).returncode == 0 else []
    except OSError:
        return []


if __name__ == '__main__':
    sys.exit(main())
