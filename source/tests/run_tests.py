"""Host tests (x86, in WSL Ubuntu): python tests/run_tests.py [--quick] [--only REGEX] [--list]

The firmware extracts are part of the gate: UB820_FIRMWARE_DIR=<analysis>/v182/appfs/dtvrec/bin
(with v185 next to v182) runs premain_loader_test (the pre-main loader in the real programs of
both firmware) and lang_test (the real apl_lang.dat); UB820_V182=<analysis>/v182 the subtext
firmware parts. Unset, they are found in the workspace's analysis/ (v182 and v185 extracts) when
it is there. A full run (no --quick, no --only) that had to skip a gate test for a missing
firmware tree or tool is not a pass: it ends "INCOMPLETE: skipped gate tests: ..." and exit 3.

Every test and check is a job; jobs run at the same time (UB820_TEST_JOBS, default: the
CPU count), the longest first (build/test-times.json keeps the last durations), and their
output is printed in the fixed order below, as a serial run prints it. Each WSL command runs
in its own bubblewrap sandbox: a private /tmp (the player's fixed paths there belong to
one test at a time), network, IPC and PID namespaces, and the run directory bound at the
fixed path /tmp/ub820-run, so compiles are the same command in every run and ccache
(compilers through /usr/lib/ccache, paths relative to source/) serves repeated and
cross-worktree builds. Without bwrap the run is serial with the shared /tmp lock, as before.
The commands read a copy of source/ in the run directory (/tmp/ub820-run/src), made at the
start from this tree's cache on WSL's file system (/tmp/ub820-src, brought up to date by
rsync): /mnt/c is a 9p share where every header read is slow. Python parts read source/.

  --quick         the agents' inner loop: every job, smaller fuzz and replay counts, no
                  premain_loader_test (firmware replay); not a gate for commits or device builds
  --only REGEX    only the jobs whose name matches (--list prints the names)
  --mutate SPEC   the mutation runner (one for every proof): each mutant of the JSON spec in its own
                  scratch copy of source/ and its own run, in parallel, running only the job (a
                  group of JOB_GROUPS: its members side by side, ending at the first failure; and,
                  where the test supports UB820_TEST_CASE, the cases) it targets, under a hang
                  timeout derived from the unmutated run; report caught / caught (hang) / SURVIVED /
                  NOT BUILT. --mutants REGEX selects mutants, --mutate-jobs N the parallel runs,
                  --keep keeps the scratch copies. Spec format: see mutate_main below.

Environment of a mutant's run (set by the runner, usable by hand): UB820_TEST_TIMEOUT (seconds:
every WSL command is cut at the run's deadline, counted once the run directory and the copy of
source/ are made; the run ends "UB820 TIMEOUT"), UB820_TEST_CASE
(exported into every command: a test that includes tests/ub_test_case.h runs only the named cases;
UB820_TEST_CASE_TIMES=1 also prints each case's duration), UB820_TEST_TIMES=0
(do not record durations in build/test-times.json), UB820_TEST_SRC (a WSL folder holding the
mutant's source/, copied instead of this tree's), UB820_TEST_FAILFAST=1 (with --only: the first
failed job ends the run, the others are stopped).
"""
from pathlib import Path
import os,posixpath,re,struct,subprocess,sys,shlex,threading,time,json,io,traceback
import concurrent.futures
ROOT=Path(__file__).resolve().parent.parent
sys.path.insert(0,str(ROOT))
import buildkit as K
import build as B   # engage's sources and module list: one place (build.py)
# UB820_TEST_TMP selects a parent in WSL and keeps that run's output.
PARENT=os.environ.get('UB820_TEST_TMP')
TMP=None
# the run directory as WSL outside the sandbox sees it (TMP is where commands see it)
RUN_DIR=None
SANDBOX_TMP='/tmp/ub820-run'
SANDBOX=[]
QUICK=False   # --quick (set in main)
# a mutant's run: the deadline of every WSL command (UB820_TEST_TIMEOUT), and whether one hit it
DEADLINE=None
TIMED_OUT=threading.Event()
# a mutant's run (UB820_TEST_FAILFAST=1, with --only): the first job that fails ends the run; the
# others' commands are stopped (STOPPED) and their output is replaced by one line naming that job
FAILFAST=False
STOPPED=threading.Event()
# jobs that a mutant spec may name together (one name for checks split into jobs that run side by
# side): the mutation runner selects every member, and a failfast run ends at the first failure.
# A member never prints "<name> BUILD FAILED" (a stopped member's output is not seen).
JOB_GROUPS={'subtext':('subtext_lib','subtext_fw','subtitle_text'),
            'mutation_selftest_pair':('sha256_test','sys_dir_test')}   # tests/mutation/selftest.json's group
# Gate tests a full run skipped (a missing firmware tree or tool): the verdict is INCOMPLETE.
GATE_SKIPS=[];GATE_SKIPS_LOCK=threading.Lock()
def gate_skip(name,why):
 """A gate test cannot run here: said in its output, and the full run's verdict is INCOMPLETE."""
 with GATE_SKIPS_LOCK:GATE_SKIPS.append(name)
 print(f'{name} skipped ({why})')
def verdict(ok,quick,only,skipped):
 """The run's last line and exit code: a selection or --quick is never the gate; a full run
 passes only when every job passed and no gate test was skipped."""
 if quick or only:
  scope=('QUICK' if quick else '')+(' SELECTED' if only else '')
  return (scope.strip()+' PASSED' if ok else 'FAILURES')+' (not the full suite: the gate before commits and device builds is run_tests.py without --quick or --only)',0 if ok else 1
 if not ok:return 'FAILURES',1
 if skipped:return 'INCOMPLETE: skipped gate tests: '+', '.join(sorted(set(skipped)))+' (set UB820_FIRMWARE_DIR / UB820_V182: see the notes at the top of tests/run_tests.py)',3
 return 'ALL PASSED',0
def firmware_defaults():
 """UB820_FIRMWARE_DIR and UB820_V182 from the workspace's analysis/ (v182 and v185 extracts)
 when unset: the nearest analysis/ above source/ that has both."""
 a=K.firmware_analysis(ROOT)
 if a:
  os.environ.setdefault('UB820_FIRMWARE_DIR',str(a/'v182'/'appfs'/'dtvrec'/'bin'))
  os.environ.setdefault('UB820_V182',str(a/'v182'))

JOBS=max(1,int(os.environ.get('UB820_TEST_JOBS') or os.cpu_count() or 1))
def count(full,quick):
 """An iteration count: the full suite's, or the smaller one of --quick."""
 return quick if QUICK else full
# Some application fixtures exercise the player's fixed paths in /tmp. Keep
# execution exclusive across runners, while their builds can run concurrently.
# (In the sandbox every command has its own /tmp and needs no lock; the whole run
# holds it shared against runners without the sandbox: shared_fixture_lock.)
FIXTURE_LOCK='flock --exclusive --close /tmp/ub820-fixtures.lock'

# Where the commands read source/: SRC, a copy on WSL's own file system inside the run directory
# (source_snapshot), or None (the Windows drive through /mnt/c). The drive is a 9p share: there a
# compiler reads each header about 40 times slower, and ccache reads every header of a hit too.
SRC=None
SRC_HOST=None   # the same copy as a command outside the sandbox sees it
def linux(p):
 """The WSL path of a Windows path; a path in source/ is SRC's copy of it once the run has one."""
 p=Path(p).resolve()
 if SRC and (p==ROOT or ROOT in p.parents):return SRC+('/'+p.relative_to(ROOT).as_posix() if p!=ROOT else '')
 return K.wsl(p)
# one include root (build.py include_flags): every project #include is written from source/
# the engine payload's sources besides bdplay's units (module.json): a test that includes
# tests/hosts/bdplay/bdplay_units.h (the units in one translation unit) links them
ENGINE_UNITS=[l.split('"')[1] for l in (ROOT/'tests/hosts/bdplay/bdplay_units.h').read_text().splitlines() if l.startswith('#include "')]
# (named, not derived: bdplay_payload_sources checks that the units and these are the payload's sources)
ENGINE_REST=['hosts/bdplay/present/present.c','lib/pgs/pgs.c','platform/store/ident.c','platform/log/line.c','platform/bus/client.c','platform/bus/server.c','platform/bus/json.c','platform/bus/link.c','platform/bus/sys.c','platform/bus/blob.c']
# every source of the engine payload, each its own translation unit (bdplay_seams_test)
ENGINE_ALL=B.payload_sources('external_subtitles','engine')
def include_flags():
 return f'-I{shlex.quote(linux(ROOT))} -I{shlex.quote(linux(ROOT/"generated"))}'
INCLUDE=include_flags()   # set again when the run has its copy of source/ (use_source_copy)
def sh(cmd,sandbox=True):
 # -e: the command goes to bash as it is (wsl.exe -- would expand $ in a shell first);
 # from source/ (the run's copy at the same path in every run and tree: /tmp/ub820-run/src in the
 # sandbox), so ccache's base directory makes paths relative and keys match across runs and trees
 # (objects built with -g keep the directory in their key: their debug info names it)
 here=SRC_HOST if SRC and not (sandbox and SANDBOX) else linux(ROOT)   # outside the sandbox the copy has its real path
 pre=f'cd {shlex.quote(here)} && export CCACHE_BASEDIR={shlex.quote(here)} {K.JOBS_ENV}={max(2,JOBS//4)}{case_export()}; {K.ccache_prefix()}'
 if len(pre+cmd)>LONG_COMMAND:return sh_file(pre+cmd,sandbox)
 if STOPPED.is_set():return 125,'UB820 STOPPED'
 cut=deadline_cut()
 if cut is None:return 124,'UB820 TIMEOUT before the command started'
 r=subprocess.run([*K.toolchain('-e'),*(SANDBOX if sandbox else []),*cut,'bash','-lc',pre+cmd],capture_output=True,text=True,encoding='utf-8',errors='replace')
 return timed(r.returncode,cut),r.stdout+r.stderr
def case_export():
 """The test-case variables of this run for every WSL command (ub_test_case.h): UB820_TEST_CASE (a
 mutant's run names its cases) and UB820_TEST_CASE_TIMES (each case's duration); '' without them."""
 return ''.join(f' {k}={shlex.quote(os.environ[k])}' for k in ('UB820_TEST_CASE','UB820_TEST_CASE_TIMES') if os.environ.get(k))
def deadline_cut():
 """The timeout(1) prefix of a command in a run with a deadline ([] without one); None when the
 deadline has passed (the run is marked timed out). timeout signals the command's whole process
 group, and the sandbox's PID namespace ends with it."""
 if DEADLINE is None:return []
 left=int(DEADLINE-time.time())
 if left<1:TIMED_OUT.set();return None
 return ['timeout','-k','3',str(left)]
def timed(rc,cut):
 """rc, marking the run timed out when timeout(1) cut the command (124, or 137 after its KILL); a
 command the failfast stop killed is not a timeout."""
 if cut and rc in (124,137) and not STOPPED.is_set():TIMED_OUT.set()
 return rc
# where a command's script file goes: Windows' temp folder (WSL reads it through /mnt/c); on Linux
# not /tmp, which the sandbox replaces with its own (bwrap --tmpfs /tmp)
SCRIPT_DIR=None if os.name=='nt' else '/var/tmp'
# Windows limits a command line to 32767 characters; a compile batch with long paths (the
# objects of config_test or sys_check) goes to bash from a file instead, unchanged
LONG_COMMAND=12000
def sh_file(cmd,sandbox):
 import tempfile
 if STOPPED.is_set():return 125,'UB820 STOPPED'
 cut=deadline_cut()
 if cut is None:return 124,'UB820 TIMEOUT before the command started'
 fd,path=tempfile.mkstemp(suffix='.sh',prefix='ub820-',dir=SCRIPT_DIR)
 try:
  with os.fdopen(fd,'w',encoding='utf-8',newline='\n') as f:f.write(cmd+chr(10))
  r=subprocess.run([*K.toolchain('-e'),*(SANDBOX if sandbox else []),*cut,'bash','-l',linux(path)],capture_output=True,text=True,encoding='utf-8',errors='replace')
  return timed(r.returncode,cut),r.stdout+r.stderr
 finally:os.unlink(path)
def sh_script(script):
 """A script too long for one Windows command line, run from a temporary file."""
 import tempfile
 fd,path=tempfile.mkstemp(suffix='.sh',prefix='ub820-',dir=SCRIPT_DIR)
 try:
  with os.fdopen(fd,'w',encoding='utf-8',newline='\n') as f:f.write('set -e'+chr(10)+script+chr(10))
  return sh('bash '+shlex.quote(linux(path)))
 finally:os.unlink(path)
def build(name,sources,defines):
 sources=list(dict.fromkeys(sources))   # a shared list (ENGAGE_STUB, UI_SLOT) may name a file the test lists too
 flags='-std=gnu11 -Wall -Wextra -Werror -Wno-unused-function -DUB_HOST_TEST -pthread -fsanitize=alignment -fno-sanitize-recover=alignment'
 if name in ('subtitle_startup_test','submem_owner_test','initial_on_test','style_owner_test','green_two_hop_test','ssh_runtime_test','settings_tile_test','settings_bus_test','cpu_backend_test','hook_transfer_test','elf_alignment_test'):flags+=' -ffunction-sections -fdata-sections -Wl,--gc-sections'
 if name in ('settings_tile_test','settings_bus_test','premain_test'):flags+=' -no-pie'
 if name=='store_abi_check':flags+=' -Wconversion -Wno-sign-conversion'   # as the store contract checks its codecs
 if name=='launch_flags_test':flags+=' -Wl,--wrap=ub_bus_done'   # every DONE checked against launch.cfg when it is given
 # stock ESL_Open reads 0x400 bytes of every path the controller hands it
 if name in ('pgs_asan_test','subtitle_pgs_asan_test','plan_test','image_test','premain_helper_test','text_sched_test','bus_header_golden_test','bus_header_validator_test','key_route_check','schema_check','presenter_check','lifecycle_check','store_abi_check','system_wire_check','style_wire_check','bdplay_wire_check','subtitle_wire_check','helper_model_test','presenter_test','davex_rt_test','bdplay_seams_test','lifecycle_test','io_test','ufs_gate_test','policy_test','engage_bus_test','events_test','log_lines_test','log_snapshot_test','live_edit_test','pal_moc_test','pal_gate_test','dvd_pal_test','dvd_pal_private_test','uop_test'):flags+=' -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer'
 inc=INCLUDE
 defs=' '.join(f"'-D{k}=\"{v}\"'" if isinstance(v,str) else f"-D{k}={v}" for k,v in defines.items())
 return sh(cc_link('gcc',f'{flags} {inc} {defs}',[linux(ROOT/s) for s in sources],f'{TMP}/{name}',flags))

# the compile-and-link commands below, as two cached halves (buildkit.cc_link)
cc_link=K.cc_link

def decode_lang(dat,pages):
 D=open(dat,'rb').read();n=struct.unpack_from('<I',D,0)[0]//4;offs=struct.unpack_from('<%dI'%n,D,0)
 b=open(pages,'rb').read();old,new=b[:0x2000],b[0x2000:]
 assert old==D[0x408000:0x40a000]
 P=bytearray(D);P[0x408000:0x40a000]=new;P=bytes(P)
 def ent(buf,i):
  p=offs[i]+4*i;h=struct.unpack_from('<24H',buf,p)
  return [buf[p+2*k+x:buf.index(b'\0',p+2*k+x)] for k,x in enumerate(h)]
 changed=sum(1 for i in range(0x2000) if old[i]!=new[i])
 others=sum(1 for i in range(n) if not 0x12b5<=i<=0x12c0 and ent(P,i)!=ent(D,i))
 english=all(ent(P,i)[k]==ent(D,i)[16] for i in range(0x12b5,0x12c1) for k in range(16))
 return changed==192 and others==0 and english,f'{changed} bytes changed, {others} other entries changed, English in columns 0-15: {english}'

# Syscalls the player's Linux 4.4 lacks (platform/os/linux44.h, linux44_check.py): their names in
# qemu-arm's -strace, or "Unknown syscall N" for those qemu has no name for (rseq is 398).
import linux44_check as L44
# the bus's own jobs (platform/bus/, its harnesses H, Q, T and F): tests/platform/bus/bus_jobs.py
sys.path.insert(0,str(ROOT/'tests'/'platform'/'bus'))
import bus_jobs
# the menu payload's sources the menu tests link as objects; its own come through tests/hosts/dispsrv/menu_payload.h
# engage's loop without a store, with the real SYSTEM owner and what it links (tests that link the real modules)
ENGAGE_STUB=['tests/platform/supervisor/engage_stub.c','platform/supervisor/system.c','platform/bus/server.c','platform/bus/link.c','platform/bus/json.c','platform/bus/blob.c','platform/bus/sys.c']
# the settings payload's other sources (platform/ui/module.json, payload "settings"), linked to the tests that include settings.c
SETTINGS_REST=['platform/ui/ui_loop.c','platform/ui/ui_bus.c','platform/ui/helper_model.c','platform/ui/helper_link.c','platform/bus/client.c','platform/bus/link.c','platform/bus/sys.c','platform/log/line.c']
UI_SLOT=['hosts/dispsrv/overlay_mgr.c','platform/ui/ui_loop.c','platform/bus/sys.c','platform/bus/keys.c','platform/bus/client.c','platform/bus/link.c',
         'platform/bus/blob.c','platform/ui/ui_bus.c','platform/ui/helper_model.c','platform/ui/helper_link.c','platform/log/line.c']
# the overlay and key jobs (hosts/mgr, hosts/dispsrv, platform/ui): tests/hosts/{mgr,dispsrv}/*_jobs.py
sys.path.insert(0,str(ROOT/'tests'/'hosts'/'mgr'))
import mgr_jobs
sys.path.insert(0,str(ROOT/'tests'/'hosts'/'dispsrv'))
import dispsrv_jobs
# the store's jobs (platform/store/, tools/ufs/ v3): tests/platform/store/store_jobs.py
sys.path.insert(0,str(ROOT/'tests'/'platform'/'store'))
import store_jobs
FORBIDDEN=re.compile(r'\b('+'|'.join(sorted(set(L44.NAMES.values()),key=len,reverse=True))+r')\(|Unknown syscall (\d+)')
NUMBERS={name:nr for nr,name in L44.NAMES.items()}
def forbidden(trace):
 """The numbers of the calls Linux 4.4 lacks in a qemu-arm -strace trace (named or not)."""
 seen={NUMBERS[m.group(1)] if m.group(1) else int(m.group(2)) for m in FORBIDDEN.finditer(trace)}
 return sorted(n for n in seen if L44.unknown(n))
# the helper's compile and link flags (build.py build_helper) for static glibc programs with
# platform/os/linux44.c: the same sections reach the link as in engage
ARM_STATIC='-std=gnu11 -static -mthumb -march=armv7-a -mfpu=neon -mfloat-abi=hard -Os -Wall -Wextra -Werror -Wno-unused-function -fno-strict-aliasing -D_FILE_OFFSET_BITS=64 -D_TIME_BITS=64 -ffunction-sections -fdata-sections -Wl,--gc-sections'
LINUX44_LDFLAGS=' '.join(K.LINUX44_LDFLAGS)
def linked_check(binary,label):
 """linux44_check.py on a static ARM test program (with its symbols): (rc, summary or findings)."""
 return sh(f'arm-linux-gnueabihf-objdump -d --no-show-raw-insn {binary} > {binary}.dis && python3 linux44_check.py {binary}.dis {binary} {label}')
def sys_check():
 """The ARM helper code under qemu-arm -strace: no syscall Linux 4.4 lacks, and none linked."""
 srcs=[ROOT/'tests/platform/os/sys_check.c',*B.helper_sources()]
 flags=ARM_STATIC+' -DUB_HOST_TEST'
 inc=INCLUDE
 defs=f"'-DUB_CONFIG_DIR=\"{TMP}/syscfg\"' '-DUB_LOG_FILE=\"{TMP}/sys.log\"'"
 rc,out=sh(f'mkdir -p {TMP}/syscfg && '+cc_link('arm-linux-gnueabihf-gcc',f'{flags} {inc} {defs}',[linux(s) for s in srcs],f'{TMP}/sys_check',flags+' '+LINUX44_LDFLAGS))
 if rc:print('sys_check BUILD FAILED'+chr(10)+out);return False
 # the helper sends stderr, and with it the trace, to its log
 rc,out=sh(f'cd {TMP} && rm -f sys.log && {FIXTURE_LOCK} qemu-arm -E GLIBC_TUNABLES=glibc.pthread.rseq=1 -strace ./sys_check 2>&1; s=$?; cat sys.log; exit $s')
 bad=forbidden(out)
 result=[m.group(0) for m in re.finditer(r'sys_check (passed|FAILED).*',out)]
 lrc,linked=linked_check(f'{TMP}/sys_check','sys_check')
 good=not rc and not bad and bool(result) and 'passed' in result[-1] and not lrc
 print('sys_check',('passed: ' if good else 'FAILED: ')+(result[-1] if result else 'no result')+(f'; forbidden syscalls: {bad}' if bad else '; no syscall missing from Linux 4.4')+'; linked: '+linked.strip().splitlines()[0])
 if not good:print(chr(10).join(l for l in out.splitlines() if 'FAIL' in l or FORBIDDEN.search(l))[:3000]+chr(10)+linked[:3000])
 return good

def linux44_guard():
 """platform/os/linux44.c and its check: linux44_check_test (the rules on hand-written text);
 tests/platform/os/linux44_probe.c linked without linux44.c must show glibc's statx, rseq and
 clock_gettime64 sites to the check and in qemu-arm's trace (the negative control), and
 with it none, with stat/fstat/lstat/fstatat/fopen/opendir/clock_gettime results equal
 to the 4.4 kernel calls themselves; and tests/platform/os/linux44_fixed_clock.c, linked with
 linux44.c and -Wl,--wrap=syscall, gets exactly a fixed realtime clock from clock_gettime and
 time()."""
 r=subprocess.run([sys.executable,str(ROOT/'tests/platform/os/linux44_check_test.py')],capture_output=True,text=True)
 print((r.stdout+r.stderr).strip())
 if r.returncode:return False
 inc=INCLUDE
 probe=linux(ROOT/'tests/platform/os/linux44_probe.c')
 rc,out=sh(f'mkdir -p {TMP}/l44 && '+cc_link('arm-linux-gnueabihf-gcc',f'{ARM_STATIC} {inc}',[probe],f'{TMP}/l44/bare',ARM_STATIC,objdir=f'{TMP}/l44/bare.obj')
              +' && '+cc_link('arm-linux-gnueabihf-gcc',f'{ARM_STATIC} {inc}',[probe,linux(ROOT/'platform/os/linux44.c')],f'{TMP}/l44/probe',ARM_STATIC+' '+LINUX44_LDFLAGS,objdir=f'{TMP}/l44/probe.obj')
              +' && '+cc_link('arm-linux-gnueabihf-gcc',f'{ARM_STATIC} {inc}',[linux(ROOT/'tests/platform/os/linux44_fixed_clock.c'),linux(ROOT/'platform/os/linux44.c')],
                              f'{TMP}/l44/fixed',ARM_STATIC+' '+LINUX44_LDFLAGS+' -Wl,--wrap=syscall',objdir=f'{TMP}/l44/fixed.obj'))
 if rc:print('linux44_guard BUILD FAILED'+chr(10)+out);return False
 good=True
 # negative control: glibc 2.39 alone
 lrc,linked=linked_check(f'{TMP}/l44/bare','bare')
 want=('syscall 397 (statx)','syscall 398 (rseq)','syscall 403 (clock_gettime64)')
 if not lrc or not all(w in linked for w in want):print('linux44_guard FAILED: the check missed glibc\'s own sites'+chr(10)+linked[:2000]);good=False
 # both runs ask for rseq explicitly: the wrapper's setting must win over the environment's
 rc,out=sh(f'cd {TMP}/l44 && qemu-arm -E GLIBC_TUNABLES=glibc.pthread.rseq=1 -strace ./bare {TMP}/l44 2>&1')
 if not {397,398,403}<=set(forbidden(out)):print('linux44_guard FAILED: the trace without linux44.c lacks statx, rseq or clock_gettime64: '+str(forbidden(out)));good=False
 # with platform/os/linux44.c
 lrc,linked=linked_check(f'{TMP}/l44/probe','probe')
 if lrc:print('linux44_guard FAILED'+chr(10)+linked[:3000]);good=False
 rc,out=sh(f'cd {TMP}/l44 && qemu-arm -E GLIBC_TUNABLES=glibc.pthread.rseq=1 -strace ./probe {TMP}/l44 2>&1')
 result=[m.group(0) for m in re.finditer(r'linux44_probe (passed|FAILED).*',out)]
 if rc or forbidden(out) or not result or 'passed' not in result[-1]:
  print('linux44_guard FAILED: '+(result[-1] if result else 'no result')+'; forbidden syscalls: '+str(forbidden(out))+chr(10)+chr(10).join(l for l in out.splitlines() if 'FAIL' in l)[:2000]);good=False
 # the realtime conversion on a fixed clock (the live comparison is the monotonic clock's only)
 rc,out=sh(f'cd {TMP}/l44 && qemu-arm ./fixed 2>&1')
 fixed=[m.group(0) for m in re.finditer(r'linux44_fixed_clock (passed|FAILED).*',out)]
 if rc or not fixed or 'passed' not in fixed[-1]:print('linux44_guard FAILED: '+(fixed[-1] if fixed else 'no fixed-clock result')+chr(10)+out[-2000:]);good=False
 if good:print('linux44_guard passed: without platform/os/linux44.c the check and the trace show statx, rseq, clock_gettime64; with it (and GLIBC_TUNABLES=glibc.pthread.rseq=1 asked for) neither, '+result[-1]+'; '+fixed[-1]+'; '+linked.strip().splitlines()[0])
 return good

def elf_arm_check():
 """Run the generated-image parser with the helper's ARM compiler settings."""
 sources=['tests/platform/delivery/elf_alignment_test.c','generated/payloads.c']
 flags='-std=gnu11 -static -mthumb -march=armv7-a -mfpu=neon -mfloat-abi=hard -Os -Wall -Wextra -Werror -Wno-unused-function -fno-strict-aliasing -DUB_HOST_TEST -ffunction-sections -fdata-sections -Wl,--gc-sections'
 inc=INCLUDE
 rc,out=sh(cc_link('arm-linux-gnueabihf-gcc',f'{flags} {inc}',[linux(ROOT/s) for s in sources],f'{TMP}/elf_alignment_arm',flags))
 if not rc:rc,out=sh(f'qemu-arm -cpu cortex-a9 {TMP}/elf_alignment_arm')
 print('elf_alignment_arm '+('FAILED' if rc else 'passed'))
 if rc:print(out)
 return rc==0

# The frozen contract headers (boundaries.json "frozen"), each contract's checks in one job
# <contract>_headers: every header compiles on its own for ARM; the contract's check programs
# (also host units with the sanitizers in the suite) run static for ARMv7 Thumb under qemu-arm (the
# ARM parser test); its PIC file compiles as payload code (-ffreestanding -nostdlib -fPIC, the
# payloads' flags) and needs nothing beyond memcpy/memset/memmove and no division helper. The
# headers' static asserts hold in every one of these compiles.
#   headers: the frozen headers; arm: (check program, other sources, extra flags); pic: (file, flags)
SUBTEXT_STYLE=['lib/subtext/src/st_style.c','lib/subtext/src/st_cfg.c','lib/subtext/src/st_heap.c']
CONTRACT_HEADERS={
 'bus':{'headers':['platform/bus/wire.h','platform/bus/bus.h','platform/bus/keys.h','platform/bus/blob.h'],
        'arm':[('tests/platform/bus/bus_header_golden_test.c',[],''),('tests/platform/bus/bus_header_validator_test.c',[],'')],
        'pic':('tests/platform/bus/bus_headers_pic.c','')},
 'overlay':{'headers':['platform/ui/overlay.h','platform/ui/ui_loop.h','hosts/mgr/key_route.h','features/power/power_report.h',
                       'lib/subtext/include/ub_subtext_schema.h'],
            'arm':[('tests/contracts/overlay/key_route_check.c',[],''),('tests/contracts/overlay/schema_check.c',SUBTEXT_STYLE,'')],
            'pic':('tests/contracts/overlay/headers_pic.c','-fno-builtin')},
 'presenter':{'headers':['features/subtitles/model/sub_present.h','hosts/bdplay/present/present.h'],
              'arm':[('tests/contracts/presenter/presenter_check.c',[],'')],
              'pic':('tests/contracts/presenter/presenter_check.c','-DUB_FREESTANDING')},
 'lifecycle':{'headers':['hosts/bdplay/lifecycle.h','features/subtitles/model/subtitle_ops.h'],
              'arm':[('tests/contracts/lifecycle/lifecycle_check.c',[],'')],
              'pic':('tests/contracts/lifecycle/lifecycle_check.c','-DUB_FREESTANDING')},
 'store':{'headers':['platform/store/ufs_abi.h','platform/store/ufs_grammar.h','platform/store/store_wire.h','platform/store/store.h','platform/store/ident.h','platform/store/write_gate.h','platform/store/storage_sets.h'],
          'arm':[('tests/contracts/store/store_abi_check.c',[],'-Wconversion -Wno-sign-conversion')],
          'pic':('tests/contracts/store/store_headers_pic.c','-Wconversion -Wno-sign-conversion')},
 'system':{'headers':['platform/supervisor/system_wire.h','features/subtitles/model/style_wire.h','platform/ui/helper_model.h','features/subtitles/model/bdplay_wire.h'],
           'arm':[('tests/contracts/system/system_wire_check.c',[],''),('tests/contracts/system/style_wire_check.c',[],''),('tests/contracts/system/bdplay_wire_check.c',[],''),('tests/contracts/system/subtitle_wire_check.c',[],''),
                  ('tests/contracts/system/helper_model_test.c',['platform/ui/helper_model.c'],'')],
           'pic':('tests/contracts/system/system_headers_pic.c','')},
}

def contract_headers_check(name):
 c=CONTRACT_HEADERS[name];job=name+'_headers'
 armf='-std=gnu11 -mthumb -march=armv7-a -mfpu=neon -mfloat-abi=hard -Os -Wall -Wextra -Werror'
 good=True
 for h in c['headers']:
  rc,out=sh(f'arm-linux-gnueabihf-gcc {armf} {INCLUDE} -fsyntax-only -include {h} -x c /dev/null')
  if rc:print(f'{job} FAILED: {h} does not compile on its own'+chr(10)+out);good=False
 for src,more,extra in c['arm']:
  test=posixpath.basename(src)[:-2]
  rc,out=sh(cc_link('arm-linux-gnueabihf-gcc',f'{armf} -static -Wno-unused-function -fno-strict-aliasing {extra} {INCLUDE}',[linux(ROOT/x) for x in (src,*more)],f'{TMP}/{test}_arm')+f' && qemu-arm -cpu cortex-a9 {TMP}/{test}_arm')
  line=[l for l in out.splitlines() if l.startswith(test+' ')]
  if rc or not line or ' passed' not in line[-1]:print(f'{job} FAILED: {test} on ARM'+chr(10)+out[-2000:]);good=False
 pic,flags=c['pic'];o=f'{TMP}/{name}_headers_pic.o'
 rc,out=sh(f'arm-linux-gnueabihf-gcc {armf} -ffreestanding -nostdlib -fPIC -fno-stack-protector {flags} {INCLUDE} -c {shlex.quote(linux(ROOT/pic))} -o {o} && arm-linux-gnueabihf-nm -u {o}')
 imports=sorted(set(w for w in out.split() if w!='U')) if not rc else None
 if imports is None or set(imports)-{'memcpy','memset','memmove'}:print(f'{job} FAILED: freestanding PIC compile'+chr(10)+out[-2000:]);good=False
 rc,out=sh(f'arm-linux-gnueabihf-objdump -d {o}')
 if rc or re.search(r'__aeabi_[iu]?l?div|__aeabi_[iu]?l?mod|\b[su]div\b',out):print(f'{job} FAILED: the PIC object needs division'+chr(10)+out[-1000:]);good=False
 if good:print(f'{job} passed: {len(c["headers"])} headers each on its own, {len(c["arm"])} checks on ARM under qemu, payload-style PIC with imports '+(' '.join(imports) or 'none'))
 return good

# The presenter's threaded tests. presenter_test and davex_rt_test (fake sources) in three builds: the
# host unit with ASan, UBSan and the alignment sanitizer (the tests list), <base>_tsan_test under
# ThreadSanitizer and <base>_arm static for ARMv7 Thumb under qemu-arm (the atomics and fences on the
# player's architecture). The real sources with the presenter (PR15, TEXT's producer;
# PR16, PGS's decode thread) add their ThreadSanitizer build here, the whole test with its threaded
# cases at 1000 cycles (200 with --quick); their ASan builds are subtitle_text_test (job subtitle_text) and
# subtitle_pgs_asan_test, PGS's ARM build subtitle_pgs_arm (in pgs). setarch -R: TSan's shadow layout
# needs the address space without the host's randomisation. -Wno-tsan: ThreadSanitizer does not model a
# standalone fence (platform/os/seqlock.h); every seqlock word is an atomic access, so it still sees each one.
# Each entry: the sources (the test first), the builds, and for a real source the define of its cycle
# count with the line that proves the count ran, and whether it links libubsubtext with FreeType.
THREADED={'presenter_test':(['tests/hosts/bdplay/presenter_test.c'],('tsan','arm'),None),
          'bdplay_seams_test':(['tests/hosts/bdplay/bdplay_seams_test.c',*ENGINE_ALL],('arm',),None),
          'lifecycle_test':(['tests/hosts/bdplay/lifecycle_test.c',*ENGINE_REST],('tsan','arm'),None),
          'io_test':(['tests/hosts/bdplay/io_test.c',*ENGINE_REST],('tsan','arm'),None),
          'ufs_gate_test':(['tests/hosts/bdplay/ufs_gate_test.c','platform/log/line.c'],('tsan','arm'),None),
          'hint_test':(['tests/hosts/bdplay/hint_test.c',*ENGINE_REST,'platform/bus/dirs.c'],('tsan',),None),
          'seqlock_test':(['tests/platform/os/seqlock_test.c'],('tsan','arm'),None),
          'davex_rt_test':(['tests/hosts/bdplay/davex_rt_test.c'],('tsan','arm'),None),
          'subtitle_pgs_test':(['tests/hosts/bdplay/subtitle_pgs_test.c',*ENGINE_REST],('tsan',),('PR16_CYCLES','pgs timing pr16 threads: %u starts',False)),
          'subtitle_text_test':(['tests/hosts/bdplay/subtitle_text_test.c',*ENGINE_REST],('tsan',),('PR15_CYCLES','subtitle_text_test pr15: %u starts',True))}
# the player's fonts the TEXT tests draw with (analysis/v182/romfs/local/fonts)
FIRMWARE_FONTS=('f015003t.ttf','f015006t.ttf','n019th3g.ttf','l021014m.ttf','Iwata-ChuuButo-Gothic.otf','ZYXiHei_GB18030_c.ttf')

def threaded_check(test,mode):
 base=test[:-len('_test')];name=f'{base}_tsan_test' if mode=='tsan' else f'{base}_arm'
 sources,_,real=THREADED[test]
 if mode=='tsan':
  flags='-std=gnu11 -Wall -Wextra -Werror -Wno-unused-function -Wno-tsan -DUB_HOST_TEST -pthread -O1 -g -fsanitize=thread'
  cc,run='gcc',f'cd {TMP} && {FIXTURE_LOCK} env TSAN_OPTIONS=halt_on_error=1:exitcode=66 setarch "$(uname -m)" -R {TMP}/{name}'
 else:
  flags='-std=gnu11 -static -mthumb -march=armv7-a -mfpu=neon -mfloat-abi=hard -Os -Wall -Wextra -Werror -Wno-unused-function -fno-strict-aliasing -DUB_HOST_TEST -pthread'
  cc,run='arm-linux-gnueabihf-gcc',f'qemu-arm -cpu cortex-a9 {TMP}/{name}'
 cycles=count(1000,200)
 srcs,libs,prep,cflags=[linux(ROOT/s) for s in sources],'','',flags
 if test=='hint_test':cflags+=f" '-DUB_BUS_ROOT=\"{TMP}/{name}-bus\"'"   # its fake engage's bus directory
 if real:
  cflags+=f' -D{real[0]}={cycles}'
  if real[2]:   # libubsubtext and FreeType 2.13.3 statically, built for TSan, and the player's fonts
   v182=Path(os.environ.get('UB820_V182',ROOT.parents[3]/'analysis'/'v182'));fonts=v182/'romfs'/'local'/'fonts'
   if not all((fonts/f).is_file() for f in FIRMWARE_FONTS):gate_skip(name,'no firmware 1.82 fonts; set UB820_V182');return True
   lroot=linux(ROOT);fw=f'{TMP}/{name}-fw'
   script,objs=SB.host_objects_script(lroot,f'{TMP}/{name}-ft','-O1 -g -fsanitize=thread',par=K.parallel)
   cflags+=' '+SB.ft_flags(lroot);srcs+=[linux(ROOT/s) for s in SB.CORE_SOURCES];libs=' '.join(objs)
   prep=f'{script} && mkdir -p {fw} && cp '+' '.join(shlex.quote(linux(fonts/f)) for f in FIRMWARE_FONTS)+f' {fw}/ && '
   run+=f' {fw}'
 rc,out=sh_script(prep+cc_link(cc,f'{cflags} {INCLUDE}',srcs,f'{TMP}/{name}',flags,libs=libs))
 if not rc:rc,out=sh(run)
 line=[l for l in out.splitlines() if l.startswith(test+' ')]
 ran=not real or real[1]%cycles in out
 if rc or not line or ' passed' not in line[-1] or not ran:print(f'{name} FAILED'+('' if ran else f' (no line "{real[1]%cycles}")')+chr(10)+out[-3000:]);return False
 how='ThreadSanitizer, no report' if mode=='tsan' else 'under qemu-arm'
 print(f'{name} passed ({how}): '+line[-1][len(test+' passed: '):].split(';')[0]+(f'; {real[0][:4]} {cycles} cycles with real threads' if real else ''))
 return True

def plan_arm_check():
 """The launch plan parser and builder on ARMv7 Thumb under qemu-arm (the ARM
 parser test): the same mutation corpus as the sanitized host plan_test."""
 sources=['tests/platform/delivery/plan_test.c','platform/delivery/plan_build.c','platform/delivery/injector.c','platform/os/sys.c','platform/log/log.c','platform/log/line.c','generated/payloads.c']
 flags='-std=gnu11 -static -mthumb -march=armv7-a -mfpu=neon -mfloat-abi=hard -Os -Wall -Wextra -Werror -Wno-unused-function -fno-strict-aliasing -DUB_HOST_TEST -ffunction-sections -fdata-sections -Wl,--gc-sections'
 inc=INCLUDE
 defs=f"'-DUB_LOG_FILE=\"{TMP}/plan_arm.log\"'"
 rc,out=sh(cc_link('arm-linux-gnueabihf-gcc',f'{flags} {inc} {defs}',[linux(ROOT/s) for s in sources],f'{TMP}/plan_arm',flags))
 if not rc:rc,out=sh(f'qemu-arm -cpu cortex-a9 {TMP}/plan_arm {count(20000,2000)}')
 line=[l for l in out.splitlines() if l.startswith('plan_test')]
 print('plan_arm '+('FAILED' if rc else 'passed')+(': '+line[0][len('plan_test: '):] if line and not rc else ''))
 if rc:print(out[-3000:])
 return rc==0

def device_maps():
 """apl_mgr and apl_dispsrv maps captured on the player, when the
 research tree is next to this checkout; image_test uses a synthetic map else."""
 for up in [ROOT.parent,*ROOT.parents]:
  d=up/'analysis'/'eintr-hardening-20261119'/'live-audit'/'20261119_210753_340460Z'
  if (d/'2496-apl_mgr-maps.txt').is_file():return ' '+shlex.quote(linux(d/'2496-apl_mgr-maps.txt'))+' '+shlex.quote(linux(d/'2554-apl_dispsrv-maps.txt'))
 return ''

def pgs_samples():
 """Real-disc .sup samples kept outside the repository (UB820_PGS_SAMPLES,
 paths separated by ';'), as the environment prefix of the tests that use
 them. Absent files are skipped by the tests themselves."""
 v=os.environ.get('UB820_PGS_SAMPLES','')
 paths=[linux(p) for p in v.split(';') if p.strip()]
 env=('UB820_PGS_SAMPLES='+shlex.quote(':'.join(paths))+' ') if paths else ''
 # player logs (/tmp/ub820_pgs.log copies) whose commit timings are replayed
 logs=[linux(p) for p in os.environ.get('UB820_PGS_DEVICE_LOGS','').split(';') if p.strip()]
 return env+(('UB820_PGS_DEVICE_LOGS='+shlex.quote(':'.join(logs))+' ') if logs else '')

def vpts_logs():
 """Player runs for the VPTS offset guard, kept outside the repository
 (UB820_VPTS_DEVICE_LOGS: '<ubvsync log>,<stage-1 PGS log>' pairs separated
 by ';'), as the environment prefix of vpts_map_test."""
 runs=[]
 for pair in os.environ.get('UB820_VPTS_DEVICE_LOGS','').split(';'):
  parts=[p.strip() for p in pair.split(',')]
  if len(parts)==2 and all(parts):runs.append(linux(parts[0])+','+linux(parts[1]))
 return ('UB820_VPTS_DEVICE_LOGS='+shlex.quote(':'.join(runs))+' ') if runs else ''

sys.path.insert(0,str(ROOT/'lib'/'subtext'))
import subtext_build as SB
# the unit tests link the library without its API table (st_api.c needs FreeType)
SUBTEXT_SRC=[s for s in SB.CORE_SOURCES if not s.endswith('st_api.c')]
SUBTEXT_ARMF='-mthumb -march=armv7-a -mfpu=neon -mfloat-abi=hard -O2 -Wall -Wextra -Werror -fstack-protector-strong'
# libubsubtext's checks are three jobs that run side by side (JOB_GROUPS 'subtext' names them together):
# subtext_lib (the library alone), subtext_fw (with the player's FreeType and fonts) and subtitle_text
# (TEXT mode through the controller). Each has its own files in the run directory.
def subtext_lib():
 """libubsubtext: the vendored FreeType against its manifest, strict C99 (host and ARM -O2), unit
 tests on the host with alignment and with ASan/UBSan and under qemu-arm."""
 import hashlib
 lroot=linux(ROOT)
 # the library's sources as cc_link takes them (each object compiled once, then cached)
 libsrc=[linux(ROOT/s) for s in SUBTEXT_SRC]
 # vendored FreeType: every file still matches MANIFEST.sha256 (no archive needed)
 ftdir=ROOT/'third_party'/'freetype';bad=[];listed=set()
 for line in (ftdir/'MANIFEST.sha256').read_text().splitlines():
  digest,_,rel=line.partition('  ');listed.add(rel);f=ftdir/'freetype-2.13.3'/rel
  if not f.is_file() or hashlib.sha256(f.read_bytes()).hexdigest()!=digest:bad.append(rel)
 extra=[p for p in (ftdir/'freetype-2.13.3').rglob('*') if p.is_file() and p.relative_to(ftdir/'freetype-2.13.3').as_posix() not in listed]
 print('freetype_manifest '+('passed: %d files'%len(listed) if not bad and not extra else 'FAILED %s extra %s'%(bad[:5],extra[:5])))
 ok=not bad and not extra
 w='-Wall -Wextra -Werror'
 ftf=SB.ft_flags(lroot)
 allsrc=' '.join(shlex.quote(linux(ROOT/s)) for s in SB.ALL_SOURCES)
 rc,out=sh_script(K.parallel(f'gcc -std=c99 -pedantic {w} {ftf} {SB.include_root(lroot)} -c {shlex.quote(linux(ROOT/s))} -o {TMP}/subtext_c99-{posixpath.basename(s)}.o' for s in SB.ALL_SOURCES))
 print('subtext_c99 '+('passed' if not rc else 'FAILED'+chr(10)+out));ok&=not rc
 # every source for ARM too, at the production -O2 with strict-aliasing warnings
 armc='-mthumb -march=armv7-a -mfpu=neon -mfloat-abi=hard -O2 -Wstrict-aliasing=2'
 rc,out=sh_script(K.parallel(f'arm-linux-gnueabihf-gcc -std=c99 -pedantic {w} {armc} {ftf} {SB.include_root(lroot)} -c {shlex.quote(linux(ROOT/s))} -o {TMP}/subtext_c99_arm-{posixpath.basename(s)}.o' for s in SB.ALL_SOURCES))
 print('subtext_c99_arm '+('passed' if not rc else 'FAILED'+chr(10)+out));ok&=not rc
 for name,flags in (('subtext_test','-fsanitize=alignment -fno-sanitize-recover=alignment'),
                    ('subtext_asan_test','-O1 -g -fsanitize=address,undefined,alignment -fno-sanitize-recover=all -fno-omit-frame-pointer')):
  rc,out=sh(cc_link('gcc',f'-std=gnu11 {INCLUDE} {w} {flags} -DUB_HOST_TEST',[linux(ROOT/'tests/lib/subtext/subtext_test.c'),*libsrc],f'{TMP}/{name}')+f' && {TMP}/{name}')
  line=[l.replace('subtext_test',name,1) for l in out.splitlines() if l.startswith('subtext_test ')]
  print(line[-1] if line and not rc else name+' FAILED'+chr(10)+out);ok&=not rc
 armf=SUBTEXT_ARMF
 rc,out=sh(cc_link('arm-linux-gnueabihf-gcc',f'-std=gnu11 {INCLUDE} -static {armf} -DUB_HOST_TEST -DST_FUZZ_ITERS={count(1000,200)}',[linux(ROOT/'tests/lib/subtext/subtext_test.c'),*libsrc],f'{TMP}/subtext_arm')+f' && qemu-arm -cpu cortex-a9 {TMP}/subtext_arm')
 line=[l.replace('subtext_test','subtext_arm',1) for l in out.splitlines() if l.startswith('subtext_test ')]
 print(line[-1] if line and not rc else 'subtext_arm FAILED'+chr(10)+out);ok&=not rc
 return ok

# the host build of the API, FreeType included (subtext_fw's API and styled tests, subtitle_text_test)
SUBTEXT_SAN='-O1 -g -fsanitize=address,undefined,alignment,pointer-overflow -fno-sanitize-recover=all -fno-omit-frame-pointer'
def subtext_firmware(job,skipped):
 """The firmware 1.82 files the TEXT tests read, copied to <TMP>/<job>-fw (on the Linux side: the
 player's FreeType 2.3.11 maps its fonts, which fails on the Windows drive under qemu): (v182, the
 folder); None when there is no tree (the gate tests named in skipped are skipped); False when the
 copy failed (said)."""
 v182=Path(os.environ.get('UB820_V182',ROOT.parents[3]/'analysis'/'v182'))
 ft=v182/'rootfs'/'usr_root'/'lib'/'libfreetype.so.6.3.22'
 if not ft.exists():gate_skip(skipped,'no firmware 1.82 tree; set UB820_V182');return None
 fw=f'{TMP}/{job}-fw';fonts=v182/'romfs'/'local'/'fonts'
 rc,out=sh(f'mkdir -p {fw} && cp {shlex.quote(linux(ft))} {fw}/ && cp {shlex.quote(linux(v182/"rootfs"/"usr_root"/"lib"/"libz.so.1.2.8"))} {fw}/libz.so && '
           'cp '+' '.join(shlex.quote(linux(fonts/f)) for f in FIRMWARE_FONTS)+f' {fw}/')
 if rc:print('subtext firmware files FAILED'+chr(10)+out);return False
 return v182,fw

def subtext_fw():
 """libubsubtext with the firmware 1.82 tree (UB820_V182 = analysis/v182; default: the main
 checkout's): the API test on the host (static, FreeType included, ASan/UBSan), the shared object
 with its link gates, the Classic parity tests against the player's own FreeType 2.3.11, and the
 API/isolation test through the .so next to the player's FreeType loaded RTLD_GLOBAL, with a
 negative control; the styled path (ABI 1.1) on the host and through the .so on ARM, whose frames
 must be identical. Golden captures stay outside the repository (UB820_CLASSIC_GOLDEN,
 UB820_CLASSIC_CAPTURES)."""
 got=subtext_firmware('subtext','subtext_classic_arm, subtext_so, subtext_api, subtext_styled')
 if not got:return got is None
 v182,fw=got
 ok=True;w='-Wall -Wextra -Werror';lroot=linux(ROOT);ftf=SB.ft_flags(lroot)
 libsrc=[linux(ROOT/s) for s in SUBTEXT_SRC];coresrc=[linux(ROOT/s) for s in SB.CORE_SOURCES]
 ttf,otf=f'{fw}/f015003t.ttf',f'{fw}/Iwata-ChuuButo-Gothic.otf'
 armf=SUBTEXT_ARMF
 # the API on the host: static, FreeType included, ASan/UBSan/alignment
 san=SUBTEXT_SAN
 script,objs=SB.host_objects_script(lroot,f'{TMP}/subtext-hostft',san,par=K.parallel)
 rc,out=sh_script(f'{script} && '+cc_link('gcc',f'-std=gnu11 {INCLUDE} {w} {san} {ftf}',[linux(ROOT/'tests/lib/subtext/subtext_api_test.c'),*coresrc],f'{TMP}/subtext_api_host',libs=' '.join(objs))+f' && {TMP}/subtext_api_host {ttf} {otf}')
 lines=[l for l in out.splitlines() if l.startswith(('subtext_api',))]
 print(chr(10).join(lines) if lines and not rc else 'subtext_api_test FAILED'+chr(10)+out);ok&=not rc
 # the styled path (ABI 1.1) on the host, same build
 rc,out=sh_script(cc_link('gcc',f'-std=gnu11 {INCLUDE} {w} {san} {ftf}',[linux(ROOT/'tests/lib/subtext/subtext_styled_test.c'),*coresrc],f'{TMP}/subtext_styled_host',libs=' '.join(objs))+f' && {TMP}/subtext_styled_host {ttf} {otf}')
 lines=[l for l in out.splitlines() if l.startswith('subtext_styled')]
 print(chr(10).join(l.replace('subtext_styled','subtext_styled_host',1) for l in lines) if lines and not rc else 'subtext_styled_test FAILED'+chr(10)+out);ok&=not rc
 styled_host=[l.split()[-1] for l in lines if l.startswith('subtext_styled frame fnv1a')]
 gold=os.environ.get('UB820_CLASSIC_GOLDEN','');g=shlex.quote(linux(gold)) if gold and Path(gold).exists() else ''
 qemu=f'qemu-arm -cpu cortex-a9 -L /usr/arm-linux-gnueabihf -E LD_LIBRARY_PATH={fw}'
 rc,out=sh(cc_link('arm-linux-gnueabihf-gcc',f'-std=gnu11 {INCLUDE} {armf}',[linux(ROOT/'tests/lib/subtext/subtext_classic_test.c'),*libsrc],f'{TMP}/subtext_classic_arm',libs='-ldl')+f' && {qemu} {TMP}/subtext_classic_arm {fw}/libfreetype.so.6.3.22 {ttf} {g}')
 lines=[l for l in out.splitlines() if l.startswith(('classic golden','classic timing','subtext_classic_test'))]
 print(chr(10).join(l.replace('subtext_classic_test','subtext_classic_arm',1) for l in lines) if lines and not rc else 'subtext_classic_arm FAILED'+chr(10)+out)
 ok&=not rc
 # Classic layout against the native capture set (UB820_CLASSIC_CAPTURES, outside the repository)
 caps=os.environ.get('UB820_CLASSIC_CAPTURES','');cdir=shlex.quote(linux(caps)) if caps and Path(caps).exists() else ''
 rc,out=sh(cc_link('arm-linux-gnueabihf-gcc',f'-std=gnu11 {INCLUDE} {armf}',[linux(ROOT/'tests/lib/subtext/subtext_layout_test.c'),*libsrc],f'{TMP}/subtext_layout_arm',libs='-ldl')+f' && {qemu} {TMP}/subtext_layout_arm {fw}/libfreetype.so.6.3.22 {ttf} {cdir}')
 lines=[l for l in out.splitlines() if l.startswith(('classic layout','subtext_layout_test'))]
 print(chr(10).join(l.replace('subtext_layout_test','subtext_layout_arm',1) for l in lines) if lines and not rc else 'subtext_layout_arm FAILED'+chr(10)+out)
 ok&=not rc
 # the shared object as shipped, its link gates, then the same build without isolation
 libc=linux(v182/'rootfs'/'lib')
 so=f'{TMP}/subtext-so';ctl=f'{TMP}/subtext-so-control'
 rc,out=sh_script(SB.arm_so_script(lroot,so,libc,par=K.parallel)+' && '+SB.arm_so_script(lroot,ctl,libc,isolated=False,par=K.parallel))
 if rc:print('subtext_so FAILED'+chr(10)+out[-4000:]);return False
 reports=[sh(f'arm-linux-gnueabihf-readelf {o} {so}/libubsubtext.so')[1] for o in ('-dW','--dyn-syms -W','-V','-lW')]
 target=set(re.findall(r'Name: (GLIBC_[0-9.]+)',sh(f'arm-linux-gnueabihf-readelf -V {shlex.quote(linux(v182/"rootfs"/"lib"/"libc-2.20-2014.11.so"))}')[1]))
 gates=SB.check_elf(*reports,target)
 size=int(sh(f'stat -c %s {so}/libubsubtext.so')[1].strip() or 0)
 glibc=sorted(set(re.findall(r'Name: (GLIBC_[0-9.]+)',reports[2])),key=lambda v:[int(x) for x in v[6:].split('.')])
 print(('subtext_so passed: %d bytes, 1 export, NEEDED %s, %s, SYMBOLIC BIND_NOW'%(size,' '.join(re.findall(r'Shared library: \[([^\]]+)\]',reports[0])),' '.join(glibc)))
       if not gates else 'subtext_so FAILED: '+'; '.join(gates))
 ok&=not gates
 # the Classic budget guard fails the run only on request (qemu time depends on the host CPU)
 guard=' -E UB820_BUDGET_GUARD=1' if os.environ.get('UB820_BUDGET_GUARD')=='1' else ''
 rc,out=sh(cc_link('arm-linux-gnueabihf-gcc',f'-std=gnu11 {INCLUDE} {armf} -DSUBTEXT_SO',[linux(ROOT/'tests/lib/subtext/subtext_api_test.c')],f'{TMP}/subtext_api_arm',libs='-ldl')+' && '
           f'{qemu}{guard} {TMP}/subtext_api_arm {ttf} {otf} {so}/libubsubtext.so {fw}/libfreetype.so.6.3.22 {g or "-"}')
 lines=[l for l in out.splitlines() if l.startswith(('subtext_api','classic through','classic budget'))]
 print(chr(10).join(l.replace('subtext_api_test','subtext_api_arm',1) for l in lines) if lines and not rc else 'subtext_api_arm FAILED'+chr(10)+out)
 ok&=not rc
 # the styled path through the shipped .so on ARM: the same pixels as on the host
 rc,out=sh(cc_link('arm-linux-gnueabihf-gcc',f'-std=gnu11 {INCLUDE} {armf} -DSUBTEXT_SO',[linux(ROOT/'tests/lib/subtext/subtext_styled_test.c')],f'{TMP}/subtext_styled_arm',libs='-ldl')+' && '
           f'{qemu}{guard} {TMP}/subtext_styled_arm {ttf} {otf} {so}/libubsubtext.so {fw}/libfreetype.so.6.3.22')
 lines=[l for l in out.splitlines() if l.startswith(('subtext_styled','styled budget'))]
 styled_arm=[l.split()[-1] for l in lines if l.startswith('subtext_styled frame fnv1a')]
 same=bool(styled_arm) and styled_arm==styled_host
 print(chr(10).join(l.replace('subtext_styled','subtext_styled_arm',1) for l in lines) if lines and not rc else 'subtext_styled_arm FAILED'+chr(10)+out)
 print('subtext_styled_parity '+('passed: host and ARM frames identical (fnv1a %s)'%styled_arm[0] if same else 'FAILED: host %s, ARM %s'%(styled_host,styled_arm)))
 ok&=not rc and same
 rc,out=sh(f'{qemu} {TMP}/subtext_api_arm {ttf} {otf} {ctl}/libubsubtext.so {fw}/libfreetype.so.6.3.22 - control')
 bound='FreeType 2.3.11' in out
 print('subtext_isolation passed: the shipped build keeps its FreeType 2.13.3; the control build without isolation binds to the player\'s 2.3.11'
       if bound else 'subtext_isolation FAILED: the negative control did not bind to the player\'s FreeType'+chr(10)+out)
 ok&=bound
 return ok

def subtitle_text():
 """TEXT mode through the controller (backend.c + text_mode.h) with the engine and libubsubtext
 (FreeType included) linked statically, on the host with ASan/UBSan/alignment, drawing with the
 player's fonts (its ThreadSanitizer build: subtitle_text_tsan_test)."""
 got=subtext_firmware('subtitle_text','subtitle_text_test')
 if not got:return got is None
 _,fw=got
 w='-Wall -Wextra -Werror';lroot=linux(ROOT);ftf=SB.ft_flags(lroot);san=SUBTEXT_SAN
 coresrc=[linux(ROOT/s) for s in SB.CORE_SOURCES]
 script,objs=SB.host_objects_script(lroot,f'{TMP}/subtitle_text-hostft',san,par=K.parallel)
 inc=INCLUDE
 rc,out=sh_script(f'{script} && '+cc_link('gcc',f'-std=gnu11 {w} -Wno-unused-function -pthread -DUB_HOST_TEST {san} {ftf} {inc}',[linux(ROOT/'tests/hosts/bdplay/subtitle_text_test.c'),*[linux(ROOT/s) for s in ENGINE_REST],*coresrc],f'{TMP}/subtitle_text_test',libs=' '.join(objs))+f' && cd {TMP} && {FIXTURE_LOCK} ./subtitle_text_test {fw}')
 lines=[l for l in out.splitlines() if l.startswith('subtitle_text_test')]
 print(lines[-1] if lines and not rc else 'subtitle_text_test FAILED'+chr(10)+out[-6000:])
 return not rc

def text_arm_check():
 """TEXT mode's pure parts (text_sched.h, sub_clock.h against stage 1's
 estimator) built with the payload's ARM flags (Thumb, -Os) and run under qemu-arm."""
 armf='-mthumb -march=armv7-a -mfpu=neon -mfloat-abi=hard -Os -Wall -Wextra -Werror -Wno-unused-function -fno-strict-aliasing'
 inc=INCLUDE
 good=True
 for name,src in (('text_sched_test','tests/features/subtitles/engines/text_sched_test.c'),('sub_clock_test','tests/hosts/bdplay/sub_clock_test.c'),('sub_sync_test','tests/features/subtitles/model/sub_sync_test.c')):
  srcs=[linux(ROOT/src)]
  rc,out=sh(cc_link('arm-linux-gnueabihf-gcc',f'-std=gnu11 -static -pthread {armf} -DUB_HOST_TEST {inc}',srcs,f'{TMP}/{name}_arm')+f' && qemu-arm -cpu cortex-a9 {TMP}/{name}_arm')
  line=[l.replace(name,name+'_arm',1) for l in out.splitlines() if l.startswith(name+' ')]
  print(line[-1] if line and not rc else name+'_arm FAILED'+chr(10)+out[-3000:])
  good&=not rc
 return good

def model_arm_check():
 """Helper's subtitle model: the offset arithmetic (sync_offset.h) and the disc memory's parser
 (D in ms, the 0.3.1 migration, hint v1/v2, sync save) with the payload's ARM flags (Thumb, -Os)
 under qemu-arm."""
 armf='-mthumb -march=armv7-a -mfpu=neon -mfloat-abi=hard -Os -Wall -Wextra -Werror -Wno-unused-function -fno-strict-aliasing'
 inc=INCLUDE
 good=True
 for name,src in (('sync_offset_test','tests/features/subtitles/model/sync_offset_test.c'),('subtitle_memory_test','tests/features/subtitles/helper/subtitle_memory_test.c')):
  rc,out=sh(cc_link('arm-linux-gnueabihf-gcc',f'-std=gnu11 -static {armf} -DUB_HOST_TEST {inc}',[linux(ROOT/src)],f'{TMP}/{name}_arm')+f' && qemu-arm -cpu cortex-a9 {TMP}/{name}_arm')
  line=[l.replace(name,name+'_arm',1) for l in out.splitlines() if l.startswith(name+' ')]
  print(line[-1] if line and not rc else name+'_arm FAILED'+chr(10)+out[-3000:])
  good&=not rc
 return good

def pgs_check():
 """libpgs: strict C99, a payload-style freestanding ARM link that needs no
 libc symbol beyond the compiler's mem* helpers, and the test under qemu-arm."""
 lib=shlex.quote(linux(ROOT/'lib/pgs/pgs.c'))
 armf='-mthumb -march=armv7-a -mfpu=neon -mfloat-abi=hard -Os -Wall -Wextra -Werror'
 rc,out=sh(f'gcc -std=c99 -pedantic -Wall -Wextra -Werror -c {lib} -o {TMP}/pgs_c99.o')
 good=not rc;print('pgs_c99 '+('passed' if good else 'FAILED'+chr(10)+out))
 rc,out=sh(f'arm-linux-gnueabihf-gcc -std=c99 -shared -fPIC -nostdlib -ffreestanding -fno-stack-protector {armf} {lib} -o {TMP}/pgs_payload.so && arm-linux-gnueabihf-nm -u {TMP}/pgs_payload.so')
 extra=sorted(set(w for w in out.split() if w!='U')-{'memcpy','memset','memmove'}) if not rc else None
 print('pgs_freestanding '+('passed: undefined symbols '+(' '.join(sorted(set(out.split())-{'U'})) or 'none') if extra==[] else 'FAILED'+chr(10)+out))
 good&=extra==[]
 rc,out=sh(cc_link('arm-linux-gnueabihf-gcc',f'-std=gnu11 {INCLUDE} -static {armf} -Wno-unused-function -fno-strict-aliasing -DPGS_FUZZ_ITERS={count(400,100)} -DPGS_PERF_SETS={count(200,50)}',[linux(ROOT/'tests/lib/pgs/pgs_test.c'),linux(ROOT/'lib/pgs/pgs.c')],f'{TMP}/pgs_arm')+f' && qemu-arm -cpu cortex-a9 {TMP}/pgs_arm')
 line=[l for l in out.splitlines() if l.startswith('pgs_arm ') or l.startswith('pgs long')]
 print(chr(10).join(line) if line else 'pgs_arm FAILED')
 if rc:print(out[-3000:])
 good&=not rc
 # PGS mode of the subtitle payload (backend.c + pgs_mode.h) with the payload's
 # ARM flags under qemu: correctness and the emulated cost per display set.
 inc=INCLUDE
 rc,out=sh(cc_link('arm-linux-gnueabihf-gcc',f'-std=gnu11 -static -pthread {armf} -Wno-unused-function -fno-strict-aliasing -DUB_HOST_TEST -DPGS_BENCH_SETS={count(200,50)} {inc}',[linux(ROOT/'tests/hosts/bdplay/subtitle_pgs_test.c'),*[linux(ROOT/s) for s in ENGINE_REST]],f'{TMP}/subtitle_pgs_arm')+f' && cd {TMP} && {FIXTURE_LOCK} qemu-arm -cpu cortex-a9 ./subtitle_pgs_arm')
 line=[l.replace('subtitle_pgs_test','subtitle_pgs_arm',1) for l in out.splitlines() if l.startswith('subtitle_pgs_test ') or l.startswith('pgs mode')]
 print(chr(10).join(line) if line else 'subtitle_pgs_arm FAILED')
 if rc:print(out[-3000:])
 return good and not rc

def sandbox_args(run_dir):
 """bwrap arguments for one command (see the module notes); [] when bubblewrap is missing,
 does not work here, or UB820_TEST_SANDBOX=0: the run is then serial and shares /tmp."""
 if os.environ.get('UB820_TEST_SANDBOX','1')=='0':return []
 args=['bwrap','--dev-bind','/','/','--tmpfs','/tmp','--bind',run_dir,SANDBOX_TMP,
       '--unshare-ipc','--unshare-net','--unshare-pid','--proc','/proc','--die-with-parent','--']
 r=subprocess.run([*K.toolchain('-e'),*args,'test','-d',SANDBOX_TMP],capture_output=True)
 return args if r.returncode==0 else []

# Each tree's last copy of source/ on WSL's file system, refreshed by rsync under a lock per tree; the
# least recently used beyond SRC_CACHE_KEEP are removed (never one in use: its lock is held). rsync
# compares contents (--checksum), not size and time: a file copied in with another tree's time and
# the same size is still new (about 1 s more than the time check for the whole tree).
SRC_CACHE='/tmp/ub820-src'
SRC_CACHE_KEEP=24
def source_snapshot(run_dir):
 """Copies source/ into <run_dir>/src (WSL's file system) and makes the commands read it there
 (linux, INCLUDE). UB820_TEST_SRC names a WSL directory to copy instead (a mutant's tree, made by
 the mutation runner); else this tree's cache is brought up to date first. Python parts of the
 suite keep reading source/ itself. Without rsync or on a copy failure the run reads /mnt/c, as
 before, and says so."""
 dst=f'{run_dir}/src';given=os.environ.get('UB820_TEST_SRC')
 if given:
  if not re.fullmatch(r'/[A-Za-z0-9._/-]+',given) or '..' in given.split('/'):print('UB820_TEST_SRC must be an absolute WSL path of letters, digits, . _ - /');return False
  cmd=f'cp -a -- {shlex.quote(given)} {shlex.quote(dst)}'
 else:cmd=source_cache_cmd(ROOT)+f' && cp -a -- "$_cache" {shlex.quote(dst)}'
 rc,out=sh(cmd,sandbox=False)
 if rc:
  print(f'source/ read through /mnt/c (no copy on WSL\'s file system: {out.strip()[-300:]})')
  return not given   # a mutant's tree exists only as that copy and its Windows twin: keep to the copy
 use_source_copy(SANDBOX_TMP+'/src' if SANDBOX else dst,dst)
 return True
def source_cache_cmd(root):
 """Shell text bringing the cache of the tree at root up to date (in $_cache), under its lock (held
 until the shell ends)."""
 import hashlib
 src=K.wsl(root)
 cache=f'{SRC_CACHE}/'+hashlib.sha1(src.encode()).hexdigest()[:16]
 evict=(f'ls -t {SRC_CACHE}/*.lock | tail -n +{SRC_CACHE_KEEP+1} | while read -r l; do '
        '( flock -n 9 && rm -rf -- "${l%.lock}" ) 9>>"$l"; done')   # the lock file stays: one lock per tree, ever
 return (f'mkdir -p {SRC_CACHE} && exec 9>>{cache}.lock && flock 9 && touch {cache}.lock && _cache={cache} && '
         f"rsync -a --checksum --delete --exclude=/build --exclude=__pycache__ --exclude='[Ll][Oo][Aa][Dd][Ee][Rr].[Mm][Kk][Vv]' "f'{shlex.quote(src)}/ {cache}/ && {{ {evict}; true; }}')
def use_source_copy(path,host):
 global SRC,SRC_HOST,INCLUDE
 SRC,SRC_HOST=path,host;INCLUDE=include_flags()

def shared_fixture_lock():
 """Runners without the sandbox (other trees, older run_tests.py) run every fixture under
 the exclusive lock below, in the shared /tmp, and their fixtures see every process in WSL
 (/proc scans, ptrace, signals by process group). A sandboxed run holds the same lock shared
 while it runs: it never overlaps their fixtures, and sandboxed runs share it with each
 other. Returns the process holding it (closing its stdin releases it)."""
 lock="flock --shared %s -c 'echo locked; exec cat >/dev/null'"%'/tmp/ub820-fixtures.lock'
 p=subprocess.Popen([*K.toolchain('-e'),'bash','-c',lock.replace('--shared','--shared --nonblock')+' || { echo waiting; '+lock+'; }'],
                    stdin=subprocess.PIPE,stdout=subprocess.PIPE,text=True)
 line=p.stdout.readline()
 if line.startswith('waiting'):
  print('waiting for a test run of another tree without the sandbox (/tmp/ub820-fixtures.lock)',flush=True);line=p.stdout.readline()
 if not line.startswith('locked'):print('cannot hold /tmp/ub820-fixtures.lock; runs of other trees may overlap')
 return p

def main():
 global TMP,RUN_DIR,SANDBOX,FIXTURE_LOCK,QUICK,DEADLINE,FAILFAST
 import argparse
 ap=argparse.ArgumentParser(description='UB820 Helper host, ARM and firmware tests (see the module notes)',allow_abbrev=False)
 ap.add_argument('--quick',action='store_true',help='smaller fuzz and replay counts, no premain_loader_test: the inner loop, not a gate')
 ap.add_argument('--only',metavar='REGEX',help='only the jobs whose name matches')
 ap.add_argument('--list',action='store_true',help='print the job names and exit')
 ap.add_argument('--mutate',metavar='SPEC',help='run the mutants of a JSON spec (see mutate_main) instead of the suite')
 ap.add_argument('--mutants',metavar='REGEX',help='with --mutate: only the mutants whose name matches')
 ap.add_argument('--mutate-jobs',type=int,metavar='N',help='with --mutate: mutants run at once (default: half the CPUs)')
 ap.add_argument('--keep',action='store_true',help='with --mutate: keep the scratch copies')
 opts=ap.parse_args();QUICK=opts.quick
 firmware_defaults()
 if opts.mutate:return mutate_main(opts)
 if os.environ.get('UB820_TEST_CASE') and not opts.only and not opts.list:
  print('UB820_TEST_CASE runs only some cases of a test: use it with --only (a full run is the gate and runs every case)');return 2
 FAILFAST=os.environ.get('UB820_TEST_FAILFAST')=='1'
 if FAILFAST and not opts.only and not opts.list:
  print('UB820_TEST_FAILFAST stops at the first failed job: use it with --only (a full run is the gate and runs every job)');return 2
 if os.environ.get('UB820_TEST_SRC') and not opts.only and not opts.list:
  print('UB820_TEST_SRC tests another copy of source/ (a mutant copy): use it with --only (a full run is the gate of this tree)');return 2
 if opts.list:
  TMP=SANDBOX_TMP
  for name,_ in suite_jobs():print(name)
  return 0
 parent=PARENT or '/tmp'
 if not re.fullmatch(r'/[A-Za-z0-9._/-]*',parent) or '..' in parent.split('/'):
  print('UB820_TEST_TMP must be an absolute WSL path of letters, digits, . _ - /');return 2
 parent='/'+posixpath.normpath(parent).lstrip('/')
 prefix=posixpath.join(parent,'ub820-tests.')
 rc,out=sh(f'mkdir -p -- {parent} && mktemp -d -- {prefix}XXXXXX',sandbox=False)
 path=out.strip()
 if rc or not re.fullmatch(re.escape(prefix)+r'[A-Za-z0-9]{6}',path):
  print('cannot create a run directory under',parent,out);return 2
 RUN_DIR=path;SANDBOX=sandbox_args(path)
 TMP=SANDBOX_TMP if SANDBOX else path
 if SANDBOX:FIXTURE_LOCK=''
 print('test directory',path,('(%s in each job\'s sandbox), %d jobs at once'%(TMP,JOBS)) if SANDBOX else '(no bubblewrap sandbox: serial)')
 lock=shared_fixture_lock() if SANDBOX else None
 try:
  if not source_snapshot(path):return 2
  # a mutant's deadline counts its jobs only: the run directory and the copy of source/ are set up first
  if os.environ.get('UB820_TEST_TIMEOUT'):
   DEADLINE=time.time()+float(os.environ['UB820_TEST_TIMEOUT'])
  return run_suite(opts)
 finally:
  if lock:lock.stdin.close();lock.wait()
  if not PARENT:
   subprocess.run([*K.toolchain('--'),'rm','-rf','--',path],check=True)

def genmerge_check():
 """Merges never pick a side of generated/*: source/.gitattributes and genmerge.py on scratch repositories."""
 r=subprocess.run([sys.executable,str(ROOT/'tests/genmerge_test.py')],capture_output=True,text=True)
 print((r.stdout+r.stderr).strip());return not r.returncode

def suite_jobs():
 """The suite as (name, function printing its result lines and returning success), in
 the order of the report."""
 def mutation_runner():
  # the runner (--mutate) on its own spec: one mutant per verdict, each verdict as expected
  r=subprocess.run([sys.executable,str(ROOT/'tests'/'run_tests.py'),'--mutate',str(ROOT/'tests'/'mutation'/'selftest.json'),'--mutate-jobs','5'],
                   capture_output=True,text=True,encoding='utf-8',errors='replace',env={**os.environ,'PYTHONIOENCODING':'utf-8'})
  out=r.stdout+r.stderr;last=[l for l in out.splitlines() if l.startswith('mutation run ')]
  good=not r.returncode and bool(last)
  print(('mutation_runner_test passed: '+last[-1]) if good else 'mutation_runner_test FAILED'+chr(10)+out[-4000:]);return good
 def seqlock_gate():
  r=subprocess.run([sys.executable,str(ROOT/'tests/platform/os/seqlock_gate_test.py')],capture_output=True,text=True)
  print((r.stdout+r.stderr).strip());return not r.returncode
 def state_owner():
  # build.py's one-owner rule for stateful headers on ARM fixtures and on the real engine payload
  r=subprocess.run([sys.executable,str(ROOT/'tests/state_owner_test.py')],capture_output=True,text=True,encoding='utf-8',errors='replace')
  print((r.stdout+r.stderr).strip());return not r.returncode
 def bdplay_payload_sources():
  # the units the white-box tests compile together (bdplay_units.h) plus the sources they link (ENGINE_REST)
  # are the engine payload's sources in module.json, in order
  want=B.payload_sources('external_subtitles','engine')
  good=sorted(ENGINE_UNITS+ENGINE_REST)==sorted(want) and [s for s in want if s in ENGINE_UNITS]==ENGINE_UNITS
  print(f'bdplay_payload_sources passed ({len(ENGINE_UNITS)} through bdplay_units.h, {len(ENGINE_REST)} linked)' if good else
        'bdplay_payload_sources FAILED'+chr(10)+f'  payload "engine": {want}'+chr(10)+f'  units {ENGINE_UNITS}, linked {ENGINE_REST}')
  return good
 def bdplay_ufs_imports():
  # the engine payload reaches libufs only through hosts/bdplay/ufs_gate.c: each source compiled alone for ARM with
  # the payload's flags, then nm -u of every object; UFS_* may be undefined in ufs_gate.o alone. The two
  # negative controls (a direct call, one spelled through a macro) must be reported, or the check proves nothing
  srcs=list(ENGINE_ALL);fix=['tests/hosts/bdplay/ufs_imports/direct.c','tests/hosts/bdplay/ufs_imports/macro.c']
  flags=' '.join(shlex.quote(f) for f in ['-fPIC','-fno-stack-protector',*B.CFLAGS])
  d=f'{TMP}/ufs_imports'
  cmd=f'rm -rf {d} && mkdir -p {d} && '+' && '.join(f'arm-linux-gnueabihf-gcc {flags} {INCLUDE} -c {shlex.quote(linux(ROOT/x))} -o {d}/{i}.o && '
       f'echo "@@{x}" && arm-linux-gnueabihf-nm -u {d}/{i}.o' for i,x in enumerate(srcs+fix))
  rc,out=sh(cmd)
  if rc:print('bdplay_ufs_imports FAILED (build)'+chr(10)+out[-3000:]);return False
  users={};cur=None
  for line in out.splitlines():
   if line.startswith('@@'):cur=line[2:];continue
   m=re.search(r'^U (UFS_\w+)$',line.strip())
   if cur and m:users.setdefault(cur,set()).add(m.group(1))
  inside=sorted(u for u in users if u in srcs);ok=inside==['hosts/bdplay/ufs_gate.c'] and all(f in users for f in fix)
  print(f'bdplay_ufs_imports passed: {len(srcs)} engine objects, UFS_* undefined only in ufs_gate.o ({len(users[inside[0]])} symbols); both negative controls reported' if ok else
        'bdplay_ufs_imports FAILED: UFS_* undefined in '+', '.join(f'{u} ({sorted(v)})' for u,v in sorted(users.items())))
  return ok
 def live_edit_model():
  # The live-edit owner's rules as an exhaustive model (pure Python): the code before the owner
  # fails, each mutant is caught by its invariant, each twin holds
  r=subprocess.run([sys.executable,str(ROOT/'tests/features/subtitles/ui/live_edit_model_test.py')],capture_output=True,text=True,encoding='utf-8',errors='replace')
  out=(r.stdout+r.stderr).strip()
  print(out.splitlines()[-1] if not r.returncode and out else 'live_edit_model_test FAILED'+chr(10)+out[-4000:]);return not r.returncode and bool(out)
 def admission_model():
  # The controller's admission primitive as an exhaustive model (pure Python, bounded: a cut run
  # fails): the proposed checks clean with every goal, the code before them shows exactly its gaps, each mutant caught
  r=subprocess.run([sys.executable,str(ROOT/'tests/hosts/bdplay/admission_model_test.py')],capture_output=True,text=True,encoding='utf-8',errors='replace')
  out=(r.stdout+r.stderr).strip()
  print(out.splitlines()[-1] if not r.returncode and out else 'admission_model_test FAILED'+chr(10)+out[-4000:]);return not r.returncode and bool(out)
 def style_save_model():
  # A look save as an exhaustive model (pure Python, small configurations, a cut run
  # fails): rules S hold, the code before them fails, each rule's mutant caught by its invariant
  r=subprocess.run([sys.executable,str(ROOT/'tests/features/subtitles/helper/style_save_model_check.py')],capture_output=True,text=True,encoding='utf-8',errors='replace')
  out=(r.stdout+r.stderr).strip()
  print(out.splitlines()[-1] if not r.returncode and out else 'style_save_model_check FAILED'+chr(10)+out[-4000:]);return not r.returncode and bool(out)
 def bus_build_id():
  r=subprocess.run([sys.executable,str(ROOT/'tests/platform/bus/bus_build_id_test.py')],capture_output=True,text=True)
  print((r.stdout+r.stderr).strip());return not r.returncode
 def build_info():
  r=subprocess.run([sys.executable,str(ROOT/'tests/platform/log/build_info_test.py')],capture_output=True,text=True)
  print((r.stdout+r.stderr).strip());return not r.returncode
 def boundaries():
  # the rules on hand-written text, then the tree against boundaries.json (source mode)
  good=True
  for script in (ROOT/'tests/boundaries_test.py',ROOT/'boundaries.py'):
   r=subprocess.run([sys.executable,str(script)],capture_output=True,text=True)
   print((r.stdout+r.stderr).strip());good&=not r.returncode
  return good
 def hook_codegen():
  prefix=subprocess.run([sys.executable,str(ROOT/'tests/platform/delivery/hook_codegen_test.py')],capture_output=True,text=True)
  print('hook_codegen_test '+('passed (8 cases)' if not prefix.returncode else 'FAILED\n'+prefix.stdout+prefix.stderr))
  return not prefix.returncode
 tests=[
  ('elf_alignment_test',['tests/platform/delivery/elf_alignment_test.c','generated/payloads.c'],{}),
  ('plan_test',['tests/platform/delivery/plan_test.c','platform/delivery/plan_build.c','platform/delivery/injector.c','platform/os/sys.c','platform/log/log.c','platform/log/line.c','generated/payloads.c'],{'UB_LOG_FILE':TMP+'/plan.log'}),
  ('image_test',['tests/platform/delivery/image_test.c','generated/payloads.c'],{}),
  ('premain_helper_test',['tests/platform/delivery/premain_helper_test.c','platform/delivery/premain.c','platform/delivery/plan_build.c','platform/delivery/injector.c','platform/os/sys.c','platform/log/log.c','platform/log/line.c','generated/payloads.c'],
   {'UB_PREMAIN_DIR':TMP+'/premain-helper','UB_PREMAIN_BIN_DIR':TMP+'/premain-bin','UB_LOG_FILE':TMP+'/premain-helper.log'}),
  ('premain_test',['tests/platform/delivery/loader/premain_test.c','platform/delivery/premain.c','platform/delivery/plan_build.c','platform/delivery/injector.c','platform/os/sys.c','platform/log/log.c','platform/log/line.c','generated/payloads.c'],
   {'UB_PREMAIN_DIR':TMP+'/premain','UB_PREMAIN_LOG':TMP+'/premain-sub.log','UB_LOG_FILE':TMP+'/premain.log','UB_NATIVE_WAIT_DIR':TMP+'/premain-nw'}),
  ('poke_test',['tests/platform/delivery/poke_test.c'],{}),
  ('power_test',['tests/features/power/power_test.c','platform/os/sys.c','platform/bus/json.c','platform/bus/sys.c'],{}),
  ('policy_test',['tests/hosts/mgr/policy_test.c','platform/log/line.c'],{}),
  ('events_test',['tests/tools/events_test.c'],{}),
  ('engage_bus_test',['tests/platform/supervisor/engage_bus_test.c','platform/supervisor/engage_bus.c','platform/supervisor/system.c','platform/bus/sys.c','platform/bus/link.c','platform/bus/json.c',
   'platform/bus/server.c','platform/bus/client.c','platform/bus/report.c','platform/bus/dirs.c','platform/bus/blob_reap.c','platform/bus/blob.c','platform/store/store.c','platform/store/ident.c','platform/store/engage_cfg.c','platform/store/storage_set.c','platform/supervisor/config.c',
   'platform/os/sys.c','platform/log/log.c','platform/log/line.c'],
   {'UB_BUS_ROOT':TMP+'/engage-bus','UB_LOG_FILE':TMP+'/engage-bus.log','UB_KERNEL_NOTES':TMP+'/engage-bus.notes'}),
  # the native EV debug request through engage.sock into launch.cfg v3, as a private
  # build (UB_CTL_MUTATIONS) and as a public one
  *[(name,['tests/platform/delivery/launch_flags_test.c','platform/delivery/module.c','platform/supervisor/engage_bus.c','platform/supervisor/system.c',
     'platform/bus/sys.c','platform/bus/link.c','platform/bus/json.c','platform/bus/server.c','platform/bus/client.c','platform/bus/dirs.c','platform/bus/blob_reap.c',
     'platform/bus/blob.c','platform/bus/ctl.c','platform/bus/keys.c','platform/store/store.c','platform/store/ident.c','platform/store/engage_cfg.c',
     'platform/store/storage_set.c','platform/supervisor/config.c','platform/os/sys.c','platform/log/log.c','platform/log/line.c'],
    {'UB_BUS_ROOT':TMP+'/'+tag+'-bus','UB_LOG_FILE':TMP+'/'+tag+'.log','UB_KERNEL_NOTES':TMP+'/'+tag+'.notes','UB_PREMAIN_DIR':TMP+'/'+tag+'-ram',
     'UB_BD_RAM_DIR':TMP+'/'+tag+'-ram',**extra})
    for name,tag,extra in (('launch_flags_test','launch-flags',{'UB_CTL_MUTATIONS':1}),('launch_flags_public_test','launch-flags-public',{}))],
  ('cpu_backend_test',['tests/features/cpu/cpu_backend_test.c'],{}),
  ('native_popup_test',[*['tests/hosts/dispsrv/native_popup_test.c','platform/os/sys.c'],*UI_SLOT],{}),
  ('button_policy_test',[*['tests/hosts/dispsrv/button_policy_test.c','platform/os/sys.c'],*UI_SLOT],{}),
  ('hook_transfer_test',['tests/platform/delivery/hook_transfer_test.c'],{}),
  ('payload_thread_test',['tests/platform/os/payload_thread_test.c'],{}),
  ('precision_clock_test',['tests/platform/bus/clock/precision_clock_test.c'],{}),
  ('precision_wake_test',['tests/hosts/bdplay/precision_wake_test.c'],{}),
  ('precision_idle_integration_test',['tests/hosts/bdplay/precision_idle_integration_test.c',*ENGINE_REST],{}),
  ('bdplay_seams_test',['tests/hosts/bdplay/bdplay_seams_test.c',*ENGINE_ALL],{}),
  ('precision_transport_test',['tests/platform/bus/clock/precision_transport_test.c'],{}),
  ('subtitle_precision_source_test',['tests/hosts/bdv/subtitle_precision_source_test.c','platform/log/line.c'],{'UB_LOG_FILE':TMP+'/bdv.log'}),
  # disc controls: the module's plans, receipts and row with the real plan builder
  ('uop_test',['tests/features/uop/uop_test.c','platform/delivery/plan_build.c','platform/delivery/injector.c','platform/os/sys.c'],{}),
  # TEXT mode (text_sched.h, sub_clock.h; the controller with the engine runs in the job subtitle_text)
  ('text_sched_test',['tests/features/subtitles/engines/text_sched_test.c'],{}),
  # the one presenter's core and its DAVEX runtime (THREADED: also under TSan and on ARM)
  ('presenter_test',['tests/hosts/bdplay/presenter_test.c'],{}),
  ('davex_rt_test',['tests/hosts/bdplay/davex_rt_test.c'],{}),
  ('sub_clock_test',['tests/hosts/bdplay/sub_clock_test.c'],{}),
  ('seqlock_test',['tests/platform/os/seqlock_test.c'],{}),
  ('sub_sync_test',['tests/features/subtitles/model/sub_sync_test.c'],{'UB_SYNC_EXHAUSTIVE':1}),
  ('style_brightness_test',['tests/features/subtitles/helper/style_brightness_test.c'],{}),
  ('text_publish_test',['tests/features/subtitles/helper/text_publish_test.c','platform/os/sys.c'],{'UB_TEXT_PUBLISH_TEST_DIR':TMP+'/text-publish'}),
  ('subtitle_brightness_ui_test',[*['tests/hosts/dispsrv/subtitle_brightness_ui_test.c','platform/os/sys.c'],*UI_SLOT],{}),
  ('room_ui_test',[*['tests/hosts/dispsrv/room_ui_test.c','platform/os/sys.c'],*UI_SLOT],{}),
  ('room_model_test',['tests/features/subtitles/model/room_model_test.c',*SUBTEXT_STYLE],{}),
  # the frozen contracts' check programs (their ARM runs: jobs <contract>_headers)
  ('key_route_check',['tests/contracts/overlay/key_route_check.c'],{}),
  ('schema_check',['tests/contracts/overlay/schema_check.c',*SUBTEXT_STYLE],{}),
  ('presenter_check',['tests/contracts/presenter/presenter_check.c'],{}),
  ('lifecycle_check',['tests/contracts/lifecycle/lifecycle_check.c'],{}),
  ('store_abi_check',['tests/contracts/store/store_abi_check.c'],{}),
  ('system_wire_check',['tests/contracts/system/system_wire_check.c'],{}),
  ('style_wire_check',['tests/contracts/system/style_wire_check.c'],{}),
  ('bdplay_wire_check',['tests/contracts/system/bdplay_wire_check.c'],{}),
  ('subtitle_wire_check',['tests/contracts/system/subtitle_wire_check.c'],{}),
  ('helper_model_test',['tests/contracts/system/helper_model_test.c','platform/ui/helper_model.c'],{}),
  # engage's SYSTEM owner, the CONFIG domain owner, the style owner
  ('system_ops_test',['tests/platform/supervisor/system_ops_test.c','platform/supervisor/system.c'],{}),
  ('subtitle_brightness_test',['tests/hosts/bdplay/subtitle_brightness_test.c',*ENGINE_REST],{}),
  ('subtitle_memory_test',['tests/features/subtitles/helper/subtitle_memory_test.c'],{}),
  ('sync_offset_test',['tests/features/subtitles/model/sync_offset_test.c'],{}),
  ('disc_id_test',['tests/features/subtitles/helper/disc_id_test.c','platform/os/sys.c'],{}),
  ('settings_tile_test',['tests/hosts/setting/settings_tile_test.c',*SETTINGS_REST],{}),
  ('settings_bus_test',['tests/hosts/setting/settings_bus_test.c',*SETTINGS_REST],{}),
  ('bd_launch_test',['tests/platform/delivery/launcher/bd_launch_test.c'],{}),
  ('native_wait_test',['tests/platform/delivery/native_wait_test.c'],{}),
  ('native_wait_api_test',['tests/platform/delivery/loader/native_wait_api_test.c'],{}),
  ('mgr_launch_test',['tests/platform/delivery/launcher/mgr_launch_test.c'],{}),
  ('subtitle_ui_wait_test',[*['tests/hosts/dispsrv/subtitle_ui_wait_test.c'],*UI_SLOT],{}),
  # one vocabulary per SUBTITLE wire value at dispsrv's readers
  ('wire_vocab_test',[*['tests/hosts/dispsrv/wire_vocab_test.c'],*UI_SLOT],{}),
  # apl_dispsrv's one live-edit owner (features/subtitles/ui/live_edit.c) over the fake link
  ('live_edit_test',[*['tests/hosts/dispsrv/live_edit_test.c'],*UI_SLOT],{}),
  ('ssh_runtime_test',['tests/features/ssh/ssh_runtime_test.c','platform/os/sys.c'],{'UB_TEST_DROPBEARKEY':linux(ROOT/'tools'/'ssh'/'bin'/'dropbearkey')}),
  ('hostkey_job_test',['tests/features/ssh/hostkey_job_test.c','platform/os/sys.c','platform/bus/json.c','platform/bus/sys.c'],{}),
  ('subtitle_startup_test',['tests/features/subtitles/subtitle_startup_test.c','platform/os/sys.c','platform/bus/blob.c','platform/bus/json.c','platform/bus/sys.c'],{}),
  # engage's SUBMEM and ENCODINGS owners with bdplay's deltas
  ('submem_owner_test',['tests/features/subtitles/submem_owner_test.c','platform/os/sys.c','platform/bus/blob.c','platform/bus/json.c','platform/bus/sys.c'],{}),
  ('initial_on_test',['tests/features/subtitles/initial_on_test.c','platform/os/sys.c','platform/bus/blob.c','platform/bus/json.c','platform/bus/sys.c'],{}),
  ('style_owner_test',['tests/features/subtitles/helper/style_owner_test.c','platform/os/sys.c','platform/bus/blob.c','platform/bus/json.c','platform/bus/sys.c'],{}),
  # GREEN's save on engage (STYLE_GREEN_COMMIT)
  ('green_two_hop_test',['tests/features/subtitles/helper/green_two_hop_test.c','platform/os/sys.c','platform/bus/blob.c','platform/bus/json.c','platform/bus/sys.c'],{}),
  ('native_text_test',['tests/hosts/dispsrv/native_text_test.c'],{}),
  ('panel_rows_test',['tests/features/subtitles/ui/panel_rows_test.c'],{}),
  ('native_text_supervisor_test',['tests/features/subtitles/helper/native_text_supervisor_test.c'],{}),
  ('injector_test',['tests/platform/delivery/injector_test.c','platform/os/sys.c','platform/log/log.c','platform/log/line.c'],{'UB_LOG_FILE':TMP+'/injector.log'}),
  ('subtitle_backend_test',['tests/hosts/bdplay/subtitle_backend_test.c',*ENGINE_REST],{}),
  ('subtitle_model_test',['tests/hosts/bdplay/subtitle_model_test.c',*ENGINE_REST],{}),
  ('admission_test',['tests/hosts/bdplay/admission_test.c',*ENGINE_REST],{}),
  ('lifecycle_test',['tests/hosts/bdplay/lifecycle_test.c',*ENGINE_REST],{}),
  ('io_test',['tests/hosts/bdplay/io_test.c',*ENGINE_REST],{}),
  ('ufs_gate_test',['tests/hosts/bdplay/ufs_gate_test.c','platform/log/line.c'],{}),
  ('hint_test',['tests/hosts/bdplay/hint_test.c',*ENGINE_REST,'platform/bus/dirs.c'],{'UB_BUS_ROOT':TMP+'/hint-bus'}),
  # the controller's facts and sync save against engage faked in a process of its own (R5, E1, CP_ENC)
  ('controller_commit_test',['tests/hosts/bdplay/controller_commit_test.c',*ENGINE_REST,'platform/bus/dirs.c'],{'UB_BUS_ROOT':TMP+'/commit-bus'}),
  ('text_style_pair_test',['tests/hosts/bdplay/text_style_pair_test.c',*ENGINE_REST,'platform/bus/dirs.c'],{'UB_BUS_ROOT':TMP+'/style-pair-bus'}),
  ('encoding_memory_test',['tests/features/subtitles/helper/encoding_memory_test.c'],{}),
  ('core_test',['tests/platform/supervisor/core_test.c','platform/supervisor/core.c','platform/supervisor/config.c','platform/log/log.c','platform/log/line.c','platform/os/sys.c','platform/delivery/procmem.c','platform/delivery/injector.c','platform/delivery/premain.c','platform/delivery/plan_build.c',
   'platform/bus/sys.c','platform/bus/dirs.c',*ENGAGE_STUB],
   {'UB_CONFIG_DIR':TMP+'/cfg','UB_LOG_FILE':TMP+'/core.log','UB_PREMAIN_DIR':TMP+'/premain-core','UB_BATCH_WAIT_MS':300,'UB_KMSG':TMP+'/kmsg','UB_BUS_ROOT':TMP+'/core-bus','UB_EVK_PATH':TMP+'/core-evk'}),
  ('region_test',['tests/features/region/region_test.c','platform/delivery/module.c','platform/log/log.c','platform/log/line.c','platform/os/sys.c','platform/delivery/procmem.c','platform/delivery/injector.c','platform/supervisor/config.c','platform/delivery/premain.c','platform/delivery/plan_build.c',*ENGAGE_STUB],
   {'UB_TEST_DIR':TMP+'/disc','UB_BD_RAM_DIR':TMP+'/disc/region-ram','UB_PREMAIN_DIR':TMP+'/disc/region-ram','UB_NATIVE_WAIT_DIR':TMP+'/disc/native-ready','UB_NATIVE_WAIT_LIBRARY':TMP+'/disc/region-ram/libub_premain.so','UB_LOG_FILE':TMP+'/region.log','UB_CONFIG_DIR':TMP+'/regioncfg'}),
  # PAL DVD on NTSC-only units: the translation in apl_meda_dvdv, apl_medm's admission, the engage module (public and private)
  ('pal_moc_test',['tests/hosts/dvdv/pal_moc_test.c','platform/log/line.c'],{'UB_LOG_FILE':TMP+'/pal-moc.log'}),
  ('pal_gate_test',['tests/hosts/medm/pal_gate_test.c','platform/log/line.c'],{'UB_BD_RAM_DIR':TMP+'/pal-gate-ram','UB_LOG_FILE':TMP+'/pal-gate.log'}),
  *[(name,['tests/features/dvd_pal/dvd_pal_test.c'],{'UB_DVD_PAL_ENVIRON':TMP+'/'+name+'-env-%d',**extra})
    for name,extra in (('dvd_pal_test',{}),('dvd_pal_private_test',{'UB_CTL_MUTATIONS':1}))],
  ('remote_test',['tests/features/remote/remote_test.c','platform/log/log.c','platform/log/line.c','platform/os/sys.c','platform/delivery/procmem.c','platform/delivery/injector.c','platform/supervisor/config.c',*ENGAGE_STUB],
   {'UB_LOG_FILE':TMP+'/remote.log','UB_CONFIG_DIR':TMP+'/remotecfg'}),
  ('log_test',['tests/features/log/log_test.c','platform/log/log.c','platform/log/line.c','platform/os/sys.c','platform/delivery/procmem.c'],
   {'UB_LOG_FILE':TMP+'/log.log'}),
  ('log_rotate_test',['tests/platform/log/log_rotate_test.c','platform/log/log.c','platform/log/line.c'],{'UB_LOG_FILE':TMP+'/rot.log','UB_LOG_SEGMENT':1572864}),
  ('log_lines_test',['tests/platform/log/log_lines_test.c','platform/log/log.c','platform/log/line.c'],{'UB_LOG_FILE':TMP+'/lines.log'}),
  ('log_snapshot_test',['tests/platform/log/log_snapshot_test.c','platform/log/log.c','platform/log/line.c'],{'UB_LOG_FILE':TMP+'/snap.log'}),
  ('ssh_test',['tests/features/ssh/ssh_test.c','platform/log/log.c','platform/log/line.c','platform/os/sys.c','platform/bus/json.c','platform/bus/sys.c',*sorted(str(p.relative_to(ROOT)) for p in (ROOT/'generated').glob('tools.c'))],{'UB_LOG_FILE':TMP+'/ssh.log'}),
  ('config_test',['tests/platform/supervisor/config_test.c','platform/supervisor/core.c','platform/supervisor/config.c','platform/log/log.c','platform/log/line.c','platform/os/sys.c','platform/delivery/procmem.c','platform/delivery/injector.c',*ENGAGE_STUB,'features/subtitles/helper/disc_id.c','platform/delivery/premain.c','platform/delivery/plan_build.c',
                  'platform/bus/sys.c','platform/bus/dirs.c',
                  *B.module_sources(),
                  *sorted(str(p.relative_to(ROOT)) for p in (ROOT/'generated').glob('*.c'))],
   {'UB_CONFIG_DIR':linux(ROOT.parent/'USB-CONTENTS'/'sub'),'UB_LOG_FILE':TMP+'/config.log'}),
  ('subtitle_catalogue_utf8_test',['tests/hosts/bdplay/subtitle_catalogue_utf8_test.c',*ENGINE_REST],{}),
  ('subtitle_flat_catalogue_test',['tests/hosts/bdplay/subtitle_flat_catalogue_test.c',*ENGINE_REST],{}),
  ('subtitle_picker_test',['tests/hosts/bdplay/subtitle_picker_test.c',*ENGINE_REST],{}),
  ('subtitle_precision_option_test',['tests/hosts/bdplay/subtitle_precision_option_test.c',*ENGINE_REST],{}),
  ('precision_seek_race_test',['tests/platform/bus/clock/precision_seek_race_test.c'],{}),
  ('ui_fixes_test',[*['tests/hosts/dispsrv/ui_fixes_test.c','platform/os/sys.c'],*UI_SLOT],{}),
  # apl_dispsrv's subtitle link and picker against bdplay's controller over a real bdplay.sock (two processes)
  ('dispsrv_bdplay_e2e',['tests/integration/dispsrv_bdplay_e2e.c','tests/integration/dispsrv_bdplay_e2e_bdplay.c','platform/os/sys.c','platform/bus/dirs.c',
    *ENGINE_REST,*[f for f in UI_SLOT if f not in ENGINE_REST]],{'UB_BUS_ROOT':TMP+'/e2e-bus'}),
  ('sys_dir_test',['tests/platform/os/sys_dir_test.c','platform/os/sys.c'],{}),
  ('bus_header_golden_test',['tests/platform/bus/bus_header_golden_test.c'],{}),
  ('bus_header_validator_test',['tests/platform/bus/bus_header_validator_test.c'],{}),
  ('sha256_test',['tests/platform/os/sha256_test.c'],{}),
  ('config_domain_test',['tests/platform/supervisor/config_domain_test.c'],{}),
  ('pgs_test',['tests/lib/pgs/pgs_test.c','lib/pgs/pgs.c'],{'PGS_PNG_DIR':TMP+'/pgs-png'}),
  ('pgs_asan_test',['tests/lib/pgs/pgs_test.c','lib/pgs/pgs.c'],{}),
  ('subtitle_pgs_test',['tests/hosts/bdplay/subtitle_pgs_test.c',*ENGINE_REST],{}),
  ('set_attr_record_test',['tests/hosts/bdplay/set_attr_record_test.c'],{}),
  ('subtitle_pgs_asan_test',['tests/hosts/bdplay/subtitle_pgs_test.c',*ENGINE_REST],{}),
  ('pgs_sample_test',['tests/lib/pgs/pgs_sample_test.c','lib/pgs/pgs.c'],{}),
 ]
 def unit(name,sources,defines):
  rc,out=build(name,sources,defines)
  if rc:print(name,'BUILD FAILED\n'+out);return False
  env=pgs_samples() if name in ('subtitle_pgs_test','subtitle_pgs_asan_test','pgs_sample_test') else vpts_logs() if name=='vpts_map_test' else ''
  args=device_maps() if name=='image_test' else ''
  rc,out=sh(f'{env}{FIXTURE_LOCK} {TMP}/{name}{args}');summary=[line for line in out.splitlines() if line.startswith(name+' passed') or line.startswith(name+' FAILED')];print(summary[-1] if summary else (out.strip().splitlines()[-1] if out.strip() else name+': no output'))
  extra=[l for l in out.splitlines() if l.startswith(('sample ','pgs timing','pgs vsync','  decode','  objects','  rle_short','vpts_map_test device'))]
  if extra and name in ('subtitle_pgs_test','subtitle_pgs_asan_test','pgs_sample_test','vpts_map_test'):print(chr(10).join(extra))
  if rc:print(out);return False
  return True
 fw=os.environ.get('UB820_FIRMWARE_DIR')
 def lang():
  dat=Path(fw).parent/'data'/'lang'/'apl_lang.dat' if fw else None
  if not(dat and dat.exists()):
   if QUICK:print('lang_test skipped (--quick, no firmware tree)')
   else:gate_skip('lang_test','set UB820_FIRMWARE_DIR')
   return True
  rc,out=build('lang_test',['tests/features/subtitles/helper/lang_test.c','platform/supervisor/core.c','platform/supervisor/config.c','platform/log/log.c','platform/log/line.c','platform/os/sys.c','platform/delivery/procmem.c','platform/delivery/injector.c',*ENGAGE_STUB,'platform/delivery/premain.c','platform/delivery/plan_build.c','platform/bus/sys.c','platform/bus/dirs.c'],{'UB_LOG_FILE':TMP+'/lang.log'})
  if rc:print('lang_test BUILD FAILED\n'+out);return False
  rc,out=sh(f"{TMP}/lang_test '{linux(dat)}' {TMP}/pages.bin")
  if rc:print(out);return False
  # the Windows path of the run directory (TMP is where the sandbox binds it)
  pages=Path(sh(f'wslpath -w {RUN_DIR}/pages.bin',sandbox=False)[1].strip())
  good,detail=decode_lang(dat,pages);print('lang_test',('passed: ' if good else 'FAILED: ')+detail);return good
 # The pre-main loader in the real Class A programs (both firmware) under
 # qemu-arm with the player's ld/libc: needs the firmware extracts.
 def premain_loader():
  if QUICK:print('premain_loader_test skipped (--quick)');return True
  if not(fw and (Path(fw).parents[3]/'v185'/'appfs'/'dtvrec'/'bin'/'apl_bdv').is_file()):
   gate_skip('premain_loader_test','set UB820_FIRMWARE_DIR to analysis/v182/appfs/dtvrec/bin with v185 next to it');return True
  r=subprocess.run([sys.executable,str(ROOT/'tests/platform/delivery/loader/premain_loader_test.py'),str(Path(fw).parents[3])],capture_output=True,text=True,encoding='utf-8',errors='replace')
  last=r.stdout.strip().splitlines()[-1] if r.stdout.strip() else ''
  if not r.returncode and ' skipped' in last:gate_skip('premain_loader_test',last);return True
  print(last or 'premain_loader_test FAILED (no output)')
  if r.returncode:print(r.stdout[-3000:]+r.stderr[-2000:]);return False
  return True
 # The disc-controls sites on the real stock code of both firmware under Unicorn
 def uop_emulation():
  r=subprocess.run([sys.executable,str(ROOT/'tests/features/uop/uop_emulation_test.py')],capture_output=True,text=True,encoding='utf-8',errors='replace')
  last=r.stdout.strip().splitlines()[-1] if r.stdout.strip() else ''
  if not r.returncode and ' skipped' in last:gate_skip('uop_emulation_test',last);return True
  print(last or 'uop_emulation_test FAILED (no output)')
  if r.returncode:print(r.stdout[-3000:]+r.stderr[-2000:]);return False
  return True
 # the runner's own verdict (a full run with a skipped gate test is not a pass)
 def runner_verdict():
  cases=[((True,False,None,[]),('ALL PASSED',0)),((False,False,None,[]),('FAILURES',1)),
         ((False,False,None,['premain_loader_test']),('FAILURES',1))]
  good=all(verdict(*a)==w for a,w in cases)
  t,rc=verdict(True,False,None,['premain_loader_test','lang_test','premain_loader_test'])
  good&=rc==3 and t.startswith('INCOMPLETE: skipped gate tests: lang_test, premain_loader_test ') and 'ALL PASSED' not in t
  for q,o in ((True,None),(False,'x'),(True,'x')):
   t,rc=verdict(True,q,o,['premain_loader_test']);good&=rc==0 and 'PASSED' in t and 'not the full suite' in t and not t.startswith('ALL PASSED')
   t,rc=verdict(False,q,o,[]);good&=rc==1 and t.startswith('FAILURES')
  # --only selects a group's jobs by the group's name too
  names=[(n,None) for n in ('subtext_lib','subtext_fw','subtitle_text','subtitle_text_tsan_test','sha256_test')]
  for only,want in (('^subtext$',3),('subtext',3),('^subtext_lib$',1),('^subtitle_text$',1),('^mutation_selftest_pair$',1)):
   good&=len(select_jobs(names,only))==want
  print('runner_verdict_test','passed: a full run passes only with every job passed and no gate test skipped; --only selects a group by its name' if good else 'FAILED')
  return good
 # one option registry: every SYSTEM option id is the bus id of exactly one
 # option of one module's table, and that option's value words are the id's X-macro list
 # (platform/supervisor/system_wire.h UB_SYS_VALUES_*), so the wire value is the module's index
 def system_values():
  w=(ROOT/'platform/supervisor/system_wire.h').read_text(encoding='utf-8')
  ids=dict(re.findall(r'UB_SYS_O_(\w+)\s*=\s*(\d+),',w));ids.pop('NONE',None);ids.pop('LAST',None)
  found={};bad=[]
  files=sorted((ROOT/'features').rglob('*.[ch]'))+sorted((ROOT/'platform').rglob('*.[ch]'))
  everything=chr(10).join(f.read_text(encoding='utf-8',errors='replace') for f in files)   # a name table may sit in an included header
  for f in files:
   t=f.read_text(encoding='utf-8',errors='replace')
   for key,names,bus in re.findall(r'\{"(\w+)",[^{}]*?,(\w+),UB_SYS_O_(\w+)\}',t):
    found.setdefault(bus,[]).append((str(f.relative_to(ROOT)),key))
    m=re.search(r'%s\[\]=\{UB_SYS_VALUES_(\w+)\(UB_SYS_VALUE_NAME\) 0\}'%re.escape(names),everything)
    if not m or m.group(1)!=bus:bad.append(f'{f.relative_to(ROOT)} {key}: its names are not UB_SYS_VALUES_{bus}')
  for name in ids:
   if len(found.get(name,[]))!=1:bad.append(f'UB_SYS_O_{name}: {len(found.get(name,[]))} module options name it')
  print('system_values '+('FAILED: '+'; '.join(bad) if bad else f'passed: {len(ids)} options, each the bus id of one module option whose values are its X-macro list'))
  return not bad
 # the fonts that come with Helper: the pinned files and the compiled-in list agree
 def fonts():
  r=subprocess.run([sys.executable,str(ROOT/'third_party'/'fonts'/'vendor_fonts.py'),'--check'],capture_output=True,text=True);print(r.stdout.strip() or r.stderr.strip());return not r.returncode
 return [('genmerge_test',genmerge_check),('runner_verdict_test',runner_verdict),('hook_codegen_test',hook_codegen),*[(n,lambda n=n,s=s,d=d:unit(n,s,d)) for n,s,d in tests],('lang_test',lang),
         ('elf_alignment_arm',elf_arm_check),('plan_arm',plan_arm_check),*[(n+'_headers',lambda n=n:contract_headers_check(n)) for n in CONTRACT_HEADERS],('premain_loader_test',premain_loader),('uop_emulation_test',uop_emulation),('pgs',pgs_check),
         ('text_arm',text_arm_check),('model_arm',model_arm_check),('subtext_lib',subtext_lib),('subtext_fw',subtext_fw),('subtitle_text',subtitle_text),('helper_fonts',fonts),('system_values',system_values),('sys_check',sys_check),('linux44_guard',linux44_guard),('boundaries',boundaries),('bus_build_id_test',bus_build_id),('build_info_test',build_info),('seqlock_gate_test',seqlock_gate),('live_edit_model_test',live_edit_model),('admission_model_test',admission_model),('style_save_model_check',style_save_model),('state_owner_test',state_owner),('bdplay_payload_sources',bdplay_payload_sources),('bdplay_ufs_imports',bdplay_ufs_imports),('mutation_runner_test',mutation_runner),*[(t[:-len('_test')]+('_tsan_test' if m=='tsan' else '_arm'),lambda t=t,m=m:threaded_check(t,m)) for t in THREADED for m in THREADED[t][1]],
         *bus_jobs.jobs(sys.modules[__name__]),*mgr_jobs.jobs(sys.modules[__name__]),*dispsrv_jobs.jobs(sys.modules[__name__]),*store_jobs.jobs(sys.modules[__name__])]

def select_jobs(jobs,only):
 """The jobs (name, ...) --only REGEX selects: by a job's name or by its group's (--only subtext and
 --only '^subtext$' select all three jobs of JOB_GROUPS['subtext'])."""
 groups=lambda name:[g for g,m in JOB_GROUPS.items() if name in m]
 return [j for j in jobs if re.search(only,j[0]) or any(re.search(only,g) for g in groups(j[0]))]
def run_suite(opts):
 rc,out=sh(f'mkdir -p {TMP}/cfg {TMP}/disc {TMP}/usb {TMP}/regioncfg {TMP}/remotecfg {TMP}/stylecfg {TMP}/stylebrightcfg')
 if rc:print(out);return 2
 jobs=suite_jobs()
 if opts.only:
  jobs=select_jobs(jobs,opts.only)
  if not jobs:print('no job matches',repr(opts.only),'(--list prints the names)');return 2
 t=time.time();ok,times=run_jobs(jobs)
 slow=sorted(times.items(),key=lambda x:-x[1])[:6]
 print('timing: %.0f s for %d jobs, %d at once; longest: %s'%(time.time()-t,len(jobs),JOBS if SANDBOX else 1,', '.join('%s %.0f s'%x for x in slow)))
 text,code=verdict(ok,QUICK,opts.only,GATE_SKIPS)
 if TIMED_OUT.is_set():
  text,code=f'UB820 TIMEOUT: the run passed its deadline of {os.environ.get("UB820_TEST_TIMEOUT")} s (UB820_TEST_TIMEOUT)',4
 print(text)
 return code

# -- running the jobs
_LOCAL=threading.local()
class _JobStdout:
 """sys.stdout while jobs run: what a job prints goes to that job's buffer."""
 def __init__(self,real):self.real=real
 def write(self,text):
  out=getattr(_LOCAL,'out',None);return (self.real if out is None else out).write(text)
 def flush(self):self.real.flush()
 def __getattr__(self,name):return getattr(self.real,name)
def _job(name,fn):
 _LOCAL.out=buf=io.StringIO();t=time.time()
 try:good=bool(fn())
 except Exception:buf.write(f'{name} FAILED (runner error)\n'+traceback.format_exc());good=False
 finally:_LOCAL.out=None
 return good,buf.getvalue(),time.time()-t
# the longest jobs, for the order of the first run (later runs use test-times.json)
FIRST_RUN_WEIGHT={'subtext_fw':60,'subtitle_text':40,'subtext_lib':20,'premain_loader_test':25,'sys_check':15,'linux44_guard':6,'subtitle_precision_source_test':12,'pgs':12,'config_test':8}
# jobs whose checks depend on wall-clock time, which a fully loaded machine stretches. TIMED:
# precision_transport_test (a sample 20-75 ms old, a reply within 180 ms); it runs once the
# other jobs ended (premain_loader_test, one qemu process, may still run). (ssh_test was here
# until its fixture waited for conditions instead of times; see tests/features/ssh/ssh_test.c.)
# MEASURED: subtext_fw with UB820_BUDGET_GUARD=1 (qemu times against the player's budgets),
# alone at the very end.
TIMED={'precision_transport_test'}
MEASURED={'subtext_fw'} if os.environ.get('UB820_BUDGET_GUARD')=='1' else set()
BACKGROUND={'premain_loader_test'}
def run_jobs(jobs):
 """Runs the jobs (name, fn), JOBS at a time (one without the sandbox), the longest first;
 prints each job's output in the given order as soon as it and every job before it ended.
 TIMED and MEASURED jobs wait as described above. Returns (all passed, {name: seconds})."""
 tfile=ROOT/'build'/('test-times-quick.json' if QUICK else 'test-times.json')
 try:known=json.loads(tfile.read_text())
 except (OSError,ValueError):known={}
 order=list(range(len(jobs)))
 if SANDBOX:order.sort(key=lambda i:-known.get(jobs[i][0],FIRST_RUN_WEIGHT.get(jobs[i][0],1)))
 timed,measured=(TIMED,MEASURED) if SANDBOX else (set(),set())
 first=[];first_lock=threading.Lock()
 def one(name,fn):
  good,text,seconds=_job(name,fn)
  if not good and FAILFAST:
   with first_lock:
    if not first:first.append(name);STOPPED.set();stop_commands()
    else:text=f'{name} stopped: {first[0]} failed first (the run of a mutant ends at its first failure)'+chr(10)
  return good,text,seconds
 def after(done,job):
  concurrent.futures.wait(done);return one(*job)
 real=sys.stdout;sys.stdout=_JobStdout(real);ok=True;times={}
 try:
  with concurrent.futures.ThreadPoolExecutor(JOBS if SANDBOX else 1) as pool,concurrent.futures.ThreadPoolExecutor(max(1,len(timed|measured))) as lane:
   futures={i:pool.submit(one,*jobs[i]) for i in order if jobs[i][0] not in timed|measured}
   heavy=[f for i,f in futures.items() if jobs[i][0] not in BACKGROUND]
   for i in order:
    if jobs[i][0] in timed:futures[i]=lane.submit(after,heavy,jobs[i])
   everything=list(futures.values())
   for i in order:
    if jobs[i][0] in measured:futures[i]=lane.submit(after,everything,jobs[i])
   for i,(name,_) in enumerate(jobs):
    good,text,seconds=futures[i].result()
    real.write(text);real.flush();ok&=good;times[name]=round(seconds,2)
 finally:sys.stdout=real
 try:
  if os.environ.get('UB820_TEST_TIMES')!='0':tfile.parent.mkdir(exist_ok=True);tfile.write_text(json.dumps({**known,**times},indent=1,sort_keys=True)+'\n')
 except OSError:pass
 return ok,times
def stop_commands():
 """The failfast stop: every command of this run still in its sandbox is killed (the sandbox's
 PID namespace ends with it); a job's next command returns at once (STOPPED). Without the
 sandbox the run is serial and has nothing running."""
 if not SANDBOX:return
 pat='--bind '+RUN_DIR.replace('.','[.]')+' '+SANDBOX_TMP+' '
 subprocess.run([*K.toolchain('-e'),'pkill','-KILL','-f','--',pat],capture_output=True)
# -- the mutation runner (--mutate SPEC)
def mutate_main(opts):
 """Every mutation proof through one runner. SPEC is JSON:

   {"title": "...", "mutants": [
     {"name": "K1", "what": "the behaviour the mutant re-inserts",
      "job": "<a job name of this suite (--list), or a group of JOB_GROUPS>",
      "cases": ["<case>", ...],                  optional: UB820_TEST_CASE for tests that support it
      "edits": [{"file": "<path from source/>", "old": "<text found exactly once>", "new": "..."}],
      "expect": "caught",                        optional: caught (the default: a failure or a hang),
                                                 hang, survived, not built or not run (the runner's own test)
      "timeout_s": 3}],                          optional, also for the whole spec: a fixed hang timeout
     "timeout_s": 120}                           (with one for every mutant the baselines run beside them)

 Each mutant runs in its own scratch copy of source/ (third_party/ hard-linked, the rest copied, the
 edited files written new; build/ left out) with that copy's run_tests.py --only <job> (a group: all
 its members): its own run directory and sandboxes, the shared ccache. Its commands read its twin on
 WSL's file system (UB820_TEST_SRC): one clean copy of this tree's source/ made there once, copied
 per mutant with the edited files taken from the scratch copy. A mutant expected to be caught runs
 with UB820_TEST_FAILFAST (the first failed job ends its run). First the unmutated job runs once per
 (job, cases) from the clean copies: it must pass, and its duration sets the mutants' hang timeout
 (3 x + 10 s, at least 20 s; UB820_TEST_TIMEOUT). Verdicts: caught (the job failed), caught (hang)
 (the deadline cut it), SURVIVED (it passed), NOT BUILT (the mutant does not compile: no proof),
 NOT RUN (the run did not run exactly the selected jobs, for example none matched: no proof). At
 most UB820_TEST_JOBS mutants run at once (heavy_slot.py sets it; default half the CPUs). Exit 0
 when every mutant meets its expectation, 1 otherwise, 2 for a spec or baseline problem. The report
 is printed and appended to <spec>.log next to the spec (build/<spec>.log for a spec inside
 source/)."""
 import shutil,tempfile,datetime
 global TMP
 spec_path=Path(opts.mutate).resolve()
 try:spec=json.loads(spec_path.read_text(encoding='utf-8'))
 except (OSError,ValueError) as e:print('cannot read the spec:',e);return 2
 muts=[m for m in spec.get('mutants',[]) if not opts.mutants or re.search(opts.mutants,m['name'])]
 if not muts:print('no mutant selected');return 2
 TMP=SANDBOX_TMP
 names={n for n,_ in suite_jobs()}
 members=lambda job:JOB_GROUPS.get(job,(job,))
 bad=[m['name'] for m in muts if not m.get('job') or not set(members(m['job']))<=names or not m.get('edits')]
 if len({m['name'] for m in muts})!=len(muts):bad.append('(duplicate names)')
 if bad:print('spec error (unknown job, no edits or a duplicate name):',', '.join(bad));return 2
 budget=int(os.environ.get('UB820_TEST_JOBS') or 0) or max(2,(os.cpu_count() or 2)//2)   # heavy_slot.py's share
 par=opts.mutate_jobs or budget
 # the WSL side: <wsl>/clean, a copy of this tree's source/ (its cache), and one copy per mutant
 rc,out=sh('mktemp -d /tmp/ub820-mutants.XXXXXX',sandbox=False);wsl=out.strip()
 if rc or not re.fullmatch(r'/tmp/ub820-mutants\.[A-Za-z0-9]{6}',wsl):print('cannot make the mutants\' folder on WSL:',out);return 2
 # inside a mutant's run (mutation_runner_test of a mutant) this tree is that mutant's copy: start from its twin
 given=os.environ.get('UB820_TEST_SRC')
 rc,out=sh((f'cp -a -- {shlex.quote(given)} {wsl}/clean' if given else source_cache_cmd(ROOT)+f' && cp -a -- "$_cache" {wsl}/clean'),sandbox=False)
 if rc:
  sh(f'rm -rf -- {wsl}',sandbox=False);print('cannot copy source/ to WSL\'s file system (rsync?):',out[-2000:]);return 2
 work=Path(tempfile.mkdtemp(prefix='ub820-mutants-'))
 lock=threading.Lock()
 def copy(dst):
  def place(src,d):
   (os.link if '/third_party/' in src.replace('\\','/') else shutil.copy2)(src,d)
  shutil.copytree(ROOT,dst,ignore=shutil.ignore_patterns('build','__pycache__','.git'),copy_function=place)
 def edit(dst,m):
  for e in m['edits']:
   f=dst/e['file'];text=f.read_text(encoding='utf-8').replace('\r\n','\n')
   n=text.count(e['old'])
   if n!=1:return f"{e['file']}: the old text occurs {n} times"
   f.unlink();f.write_text(text.replace(e['old'],e['new']),encoding='utf-8',newline='\n')
  return None
 def run(dst,src,job,cases,timeout,failfast=False):
  env={**os.environ,'UB820_TEST_TIMES':'0','UB820_TEST_JOBS':str(max(2,budget//par,len(members(job)))),'PYTHONIOENCODING':'utf-8','UB820_TEST_SRC':src}
  for k in ('UB820_TEST_CASE','UB820_TEST_TIMEOUT','UB820_TEST_FAILFAST'):env.pop(k,None)
  if cases:env['UB820_TEST_CASE']=','.join(cases)
  if timeout:env['UB820_TEST_TIMEOUT']=str(timeout)
  if failfast:env['UB820_TEST_FAILFAST']='1'
  t=time.time()
  try:
   r=subprocess.run([sys.executable,str(dst/'tests'/'run_tests.py'),'--only','^'+re.escape(job)+'$'],env=env,   # a group: select_jobs takes its members
                    capture_output=True,text=True,encoding='utf-8',errors='replace',timeout=(timeout or 3600)+120)
   rc,out=r.returncode,r.stdout+r.stderr
  except subprocess.TimeoutExpired as e:
   rc,out=124,(e.stdout or '')+'\nUB820 TIMEOUT (the runner stopped the run)'
  return rc,out,time.time()-t
 def evidence(out):
  """The first failure line, and the cases that failed (tests with tests/ub_test_case.h name them)."""
  lines=[l.strip() for l in out.splitlines()]
  # the most specific line first: a compiler error, a failed check or assertion, a sanitizer or the
  # watchdog, the deadline; a job's own "<name> FAILED" summary only when nothing else names it
  hit=[l for l in lines if re.search(r'error:|FAIL \S+:|Assertion|Sanitizer|runtime error|watchdog|UB820 TIMEOUT',l)]
  hit+=[l for l in lines if re.search(r'FAIL',l) and not l.startswith(('FAILURES','SELECTED'))]
  cases=sorted(set(re.findall(r': (?:watchdog: )?case (\w+)',out)))
  ev=(hit[0][:200] if hit else '')+(' {cases: '+','.join(cases)+'}' if cases else '')
  return ev.replace('\u2018',"'").replace('\u2019',"'").encode('ascii','replace').decode()   # any console, any log
 def verdict_of(rc,out,job):
  # the runner cut a run that outlived its own deadline by 120 s: a hang
  if re.search(r'^UB820 TIMEOUT \(the runner stopped the run\)',out,re.M):return 'caught (hang)'
  # the run must have run exactly the selected jobs (no match, a run that never started its
  # jobs or another selection proves nothing either way, a deadline included)
  ran=re.findall(r'^timing: \d+ s for (\d+) jobs',out,re.M)
  if ran!=[str(len(members(job)))]:return 'NOT RUN'
  # the run's own deadline line (a line of its own: a nested runner's report quoted in a failed
  # mutation_runner_test names its mutants' hangs inside other lines)
  if re.search(r'^UB820 TIMEOUT',out,re.M):return 'caught (hang)'
  if rc==0:return 'SURVIVED'
  if re.search(r'^\S+ BUILD FAILED',out,re.M):return 'NOT BUILT'
  return 'caught'
 def meets(v,expect):
  return {'caught':v.startswith('caught'),'hang':v=='caught (hang)','survived':v=='SURVIVED','not built':v=='NOT BUILT','not run':v=='NOT RUN'}[expect]
 key=lambda m:(m['job'],tuple(m.get('cases') or ()))
 started=time.time()
 print(f"mutation run: {spec.get('title',spec_path.name)}: {len(muts)} mutants, {par} at once, scratch {work} and {wsl}",flush=True)
 try:
  clean=work/'clean';copy(clean)
  base={}
  def wsl_tree(i,dst,m):
   """The mutant's twin on WSL: the clean copy with every edited file taken from its scratch copy."""
   tree=f'{wsl}/m{i:03d}'
   files=sorted({e['file'] for e in m['edits']})
   rc,out=sh(f'cp -a -- {wsl}/clean {tree} && '+' && '.join(f'rm -f -- {shlex.quote(tree+"/"+f)} && cp -- {shlex.quote(linux(dst/f))} {shlex.quote(tree+"/"+f)}' for f in files),sandbox=False)
   return tree if not rc else None
  # a fixed timeout (the mutant's or the spec's timeout_s) needs no baseline first: the baselines then
  # run beside the mutants, and the run still fails when one does not pass
  fixed=lambda m:m.get('timeout_s') or spec.get('timeout_s')
  with concurrent.futures.ThreadPoolExecutor(par) as pool:
   bfut={k:pool.submit(run,clean,f'{wsl}/clean',k[0],list(k[1]),None) for k in sorted({key(m) for m in muts})}
   def baseline(k):
    rc,out,sec=bfut[k].result();base[k]=sec
    if rc:return f"baseline FAILED: {k[0]}{' cases '+','.join(k[1]) if k[1] else ''} does not pass unmutated (no proof possible):\n{out[-3000:]}"
    with lock:print(f"baseline {k[0]}{' ['+','.join(k[1])+']' if k[1] else ''}: passed in {sec:.0f} s; derived hang timeout {max(20,int(3*sec+10))} s",flush=True)
    return None
   if not all(fixed(m) for m in muts):
    for k in bfut:
     bad=baseline(k)
     if bad:print(bad);return 2
   def one(i,m):
    dst=work/f'm{i:03d}'
    copy(dst)
    problem=edit(dst,m)
    if problem:return 'SPEC ERROR',problem,0
    tree=wsl_tree(i,dst,m)
    if not tree:return 'SPEC ERROR','cannot make the mutant\'s copy on WSL',0
    rc,out,sec=run(dst,tree,m['job'],m.get('cases'),int(fixed(m) or max(20,int(3*base[key(m)]+10))),failfast=m.get('expect','caught')=='caught')
    if not opts.keep:shutil.rmtree(dst,ignore_errors=True);sh(f'rm -rf -- {tree}',sandbox=False)
    v=verdict_of(rc,out,m['job'])
    return v,evidence(out) if v!='SURVIVED' else '',sec
   futs=[pool.submit(one,i,m) for i,m in enumerate(muts)]
   if all(fixed(m) for m in muts):
    for k in bfut:
     bad=baseline(k)
     if bad:print(bad);return 2
   rows=[]
   for m,f in zip(muts,futs):
    v,ev,sec=f.result()
    ok=v!='SPEC ERROR' and meets(v,m.get('expect','caught'))
    rows.append((m,v,ev,sec,ok))
    with lock:print(f"{m['name']:<6} {v:<14}{'' if ok else ' (expected '+m.get('expect','caught')+')'} {sec:4.0f} s  {m.get('what','')}  [{m['job']}{' '+','.join(m['cases']) if m.get('cases') else ''}] {ev}",flush=True)
 finally:
  if not opts.keep:shutil.rmtree(work,ignore_errors=True);sh(f'rm -rf -- {wsl}',sandbox=False)
 good=all(r[4] for r in rows)
 counts={}
 for r in rows:counts[r[1]]=counts.get(r[1],0)+1
 summary=f"mutation run {'PASSED' if good else 'FAILED'}: "+', '.join(f'{n} {v}' for v,n in sorted(counts.items()))+f' of {len(rows)}; {time.time()-started:.0f} s'
 print(summary)
 log=spec_path.with_suffix('.log')
 if ROOT in spec_path.parents:log=ROOT/'build'/(spec_path.stem+'.log');log.parent.mkdir(exist_ok=True)   # nothing written into source/
 with open(log,'a',encoding='utf-8') as f:
  f.write(f"== {datetime.datetime.now().isoformat(timespec='seconds')} {spec.get('title',spec_path.name)} (run_tests.py --mutate, tree {ROOT})\n")
  for m,v,ev,sec,ok in rows:
   f.write(f"{m['name']:<6} {v:<14}{'' if ok else ' (expected '+m.get('expect','caught')+')'} {sec:4.0f} s  {m.get('what','')}  [{m['job']}{' '+','.join(m['cases']) if m.get('cases') else ''}] {ev}\n")
  f.write(summary+'\n')
 return 0 if good else 1
if __name__=='__main__':sys.exit(main())
