# Writing a module

Keep local device captures, diagnostic notes and review reports under the
ignored `analysis/` directory. Publish only maintained project documentation;
`docs/` also contains the public project website and its images.

Every feature of the patch is a module in `source/features/<feature>/`. The platform
(`source/platform/`) does the risky plumbing once for everyone: finding player
processes, checking their exact firmware hash, installing payloads, noticing
when a process ends, switching off a part that coincides with a crash, logging
and reading `sub/modules.cfg`. A module only describes what it changes.

## Source layout

```
source/
  platform/      mechanisms more than one feature uses, and owners of single resources
    os/ log/ supervisor/ store/ delivery/ bus/ ui/
  lib/           libraries with their own API and no hooks (subtext, pgs)
  hosts/<proc>/  code compiled into one player process: payload entry points, glue,
                 the process's own state, and its hook manifests (bdplay, bdv,
                 dispsrv, setting, mgr, medm)
  features/<f>/  one feature's behaviour: module.json, module.c, its model, its views
  experimental/  code no default build contains (tests, or UB820_EXPERIMENTS)
  generated/     files build.py and tools/ write; committed
  tools/         build-time tools (ufs, events, ssh, ui)
  tests/         run_tests.py, and the tests grouped like the tree they test
```

Where a file goes, in this order:

1. Code compiled into the payload of player process P that is a hook entry point,
   native glue or the owner of P's state: `hosts/<P>/`, with P's hook manifests.
2. The behaviour of one feature (model, policy, views, the helper side, the
   module's registration): `features/<feature>/`.
3. A mechanism more than one feature uses, or the owner of a single resource:
   `platform/`.
4. A self-contained library with its own API and no hooks: `lib/`.
5. Code outside the default build: `experimental/`.
6. One feature and one user: it stays with that feature until a second user
   appears.

`source/boundaries.py` (configuration `source/boundaries.json`) has two modes.
The source checks run in `run_tests.py` (job `boundaries`) and in every build:
includes from `source/`, the layers
(`lib/X` -> itself and `third_party`; `platform` -> `platform`, `generated`;
`features/F` -> itself, `platform`, `lib`, `generated`; `hosts/P` -> itself,
`features`, `platform`, `lib`, `generated`; no feature into another feature,
no host into another host; the bus core, `platform/bus/` outside `legacy/` and
`clock/`, reaches only itself, `platform/os` and `generated`), the frozen
contracts (a header of a frozen phase 2 contract, `boundaries.json` `frozen`,
is included from outside its contract only by a listed client, added with the
slice that cuts that client over; every `platform/bus/legacy/` file is
registered in `bus.legacy` with the slice that replaces it), `#include` of `.c` files only in tests, one
mechanism per concern (sockets, FIFOs, shared maps and `/tmp/ub820` paths in
`platform/bus` and `platform/store`, the stick through `platform/store`, X11
and UCDD only in the bdplay presenter, threads only where an owner is listed),
generated files only in `generated/`, and no review history in comments. The
build's own evidence is checked only by `build.py` (`boundaries.py --build`,
after a full or `--helper` build): the compiler's dependency files of that build
(every input in `source/` or the toolchain, none in `tests/`, none in
`experimental/` without experiments), the pinned undefined imports of every
embedded payload and asset, and no constructors in a payload. Today's exceptions are entries of a
ratchet, each with its owner and the phase that removes it: a new finding
fails, and so does an entry that no longer matches (`boundaries.py
--ratchet-down` lowers it).

## A module

```
source/features/<feature>/
├── module.json       id, build order, optional payloads, assets, patch sets
├── module.c          helper side: options, parts, step() functions
└── (optional)        its model, views and helper-side stores
source/hosts/<process>/
└── payload source + hook manifest for each process the feature enters
```

`build.py` finds every `module.json` under `platform/` and `features/`. The
module's `[id]` section in `sub/modules.cfg` switches it on or off and sets
its options; the id stays when a directory has another name
(`features/subtitles/` is `external_subtitles`).

`module.json`:

```json
{
  "format": 2,
  "id": "my_feature",
  "order": 60,
  "payloads": []
}
```

Every path in `module.json` is written from `source/`. `"helper"` lists the
module's files linked into the helper (default: the `module.c` next to
`module.json`); the module ids must be unique.

`order` decides the order in which modules run each second (lower first). A
module that has to wait for another one's payload uses `ub_settled()` rather
than relying on order alone.

The same order applies to one-time `start()` callbacks, after configuration
has loaded and before the first tick installs any payload. SSH uses order 5
for optional automatic startup; logging uses 10 for its initial persistence.
Both full and `--helper` builds regenerate the registry from module metadata.

Every helper build checks the addresses of all embedded ELF images in the
final ARM executable. An unaligned image or section table fails the build.
Host tests use the alignment sanitizer and stop on an invalid aligned access.
`elf_alignment_test` also parses the generated images and checks rejection
of misaligned inputs. An ARM/QEMU run covers that parser separately.

When reviewing binary data, check the alignment of its storage and file
offsets before casting bytes to structures. Inspect the linked ARM artifact
when generated data or its layout changes. Record which startup paths and
on-device operations were actually exercised.

## The interface (`source/platform/supervisor/ub.h`)

A module (`struct ub_module`) has an id, a one-line summary, a default
`enabled`, optional options and one or more **parts**. A part
(`struct ub_part`) works on one player process, or on none:

| Field | Meaning |
| --- | --- |
| `name` | label in the log |
| `process`, `sha256` | target program and its exact 1.82 hash; `NULL` process = runs every second without a target |
| `payload` | optional in-process code (see below), installed before `step()` runs |
| `guarded` | 1 if this part changes the process in a way that could crash it; the circuit breaker may then switch it off |
| `prepare` | optional, called before each payload install attempt |
| `step` | called once per second while the process runs **and its hash matched** |

`step(part, target)` gets `target->pid` and `target->state[8]`, which is
zeroed for every new process instance. Call `ub_changed(part)` the first
time the part changes the process, so the breaker knows who changed it last.

Helpers: `ub_mem_read`/`ub_mem_write` (process memory), `ub_map_base` (where
a library or file is mapped), `ub_mount_for`, `ub_overlay_pages` (swap whole
pages of a mapping for a private copy), `ub_hash_file`,
`ub_stick_read`/`ub_stick_write` (`platform/store/storage.h`: copy a file between the
USB stick and `/tmp`; the stick is not mounted in Linux, so plain `open()` on
`/mnt/usb` does not work), and
`ub_log(id, level, ...)`. `UB_ALWAYS` lines are always kept; `UB_INFO` and
`UB_DEBUG` follow the `[log] level` setting.

## Template

Every project `#include` is written from `source/` (the build has one include
root, `-I source -I source/generated`); only a file in the includer's own
directory may be named bare. No `../`.

```c
/* What the module does, and the firmware facts it relies on
 * (function/address names from the 1.82 analysis). */
#include "platform/supervisor/ub.h"
#include "generated/payloads.h"   /* UB_SHA256_<PROGRAM> for programs with payloads */

#define ID "my_feature"
#define TARGET_ADDR 0x00123456u

static int strength=1;
static const struct ub_option options[]={
 {"strength",0,3,&strength,0},
 {0,0,0,0,0}
};

/* state[0]: 1 once applied in this process instance */
static void step(struct ub_part *p,struct ub_target *t){
 uint32_t value;
 if(t->state[0])return;
 if(ub_mem_read(t->pid,TARGET_ADDR,&value,4))return;
 if(value!=EXPECTED_STOCK_VALUE){t->state[0]=1;ub_log(ID,UB_ALWAYS,"unexpected value 0x%x; skipped",value);return;}
 /* ... change it ... */
 ub_changed(p);t->state[0]=1;
 ub_log(ID,UB_INFO,"applied in PID%d",t->pid);
}

static struct ub_part parts[]={
 {"main","apl_dispsrv",UB_SHA256_APL_DISPSRV,0,1,0,step,{0},0,0},
};
struct ub_module ub_module_my_feature={
 ID,"One line that says what the user gets",
 1,options,0,parts,sizeof parts/sizeof *parts
};
```

The exported name must be `ub_module_<id>`.

Before installation, `prepare(part, target)` may set `target->retry` to defer
without consuming an injection attempt, or `target->failed` to refuse this
process instance. The core checks both before installing any branch. This
allows an earlier writer to finish and detach before ownership changes.

## Native-loader assets

An optional `assets` list in `module.json` builds DSOs for the native ELF
loader, separately from the injected payloads:

```json
"assets": [{"name": "premain", "sources": ["platform/delivery/loader/premain.c"], "libraries": ["dl"]}]
```

The build embeds `ub_asset_<module>_<name>`, its `_size` and `_sha256` in
`generated/assets.c` and declares them in `assets.h`. It links these DSOs
against the firmware's libc with undefined symbols rejected and checks
required symbol versions against that libc. Constructors are appropriate
only for this normal loader path; injected payloads still have no constructors.
The native_events module publishes its asset (the pre-main loader) atomically
in RAM; the launchers add it only for the children that have a launch plan,
first in LD_PRELOAD, and the loader removes itself from the environment.

## Pre-main delivery (Class A children)

The children our launchers start (`apl_bdv`, `apl_meda_bdplay`,
`apl_meda_dvdv`, `apl_setting`) get their code before `main()`: the helper
builds one launch plan per program (`platform/delivery/plan.h`, `platform/delivery/plan_build.c`,
`platform/delivery/premain.c`) and the loader (`platform/delivery/loader/premain.c`) applies
it, so they are never stopped by ptrace. A payload takes this path when its
manifest says `"delivery": "premain"` (`build.py` allows it only for those
four programs); code patches are declared in a patch manifest (module.json
`"patches"`, format `ub820-patches-v1`) with a closed list of replacements per
site that `build.py` checks against both firmwares. Sites in a library of the
program name it (`"module": "/usr/dtvrec/lib/<name>.so"`, with `module_sha256`
in every variant); the part then adds that library to the plan by its file
identity and uses `ub_plan_add_patch_in` (`features/region/dvd_patches.json`). A part
may set `plan(part, builder, sha)` to leave its payload out or add patch units.
Anything a payload needs per process instance must be read where it is used,
since its hooks are live from the first instruction of the process.

## Payloads (code inside a player process)

A payload is a small position-independent shared object with no
constructors. List it in `module.json`:

```json
"payloads": [{"name": "ui", "sources": ["hosts/<program>/ui.c"],
              "manifest": "hosts/<program>/ui_hooks.json", "defines": []}]
```

A payload is linked from all its `sources`, each compiled with the payload's
`defines` (`-D` flags). `build.json` records for every payload, asset, library
and the helper the project files that went in (`inputs`, with SHA-256), the
payload's flags and the toolchain.

The manifest names the `program`, its `sha256`, the `hooks` (target address,
replacement function, original-pointer variable) and `bindings` (fixed
addresses handed to the payload), all for firmware 1.82. The full build turns
each hook into a trampoline from the stock executable and refuses to build if
two modules hook overlapping bytes. At run time the injector checks the
original bytes again before patching, and installs nothing if they differ. The
payload is then available to `module.c` as `ub_payload_<id>_<name>`.

Another firmware whose program changed gets a `variants` entry with its own
hash and the address of **every** hook (by replacement) and **every** binding
(by symbol); the build refuses a variant that leaves one out, and builds its
trampolines from that firmware's executable (`UB820_FIRMWARE_DIR_185` for
1.85). The payload's code is the same for all variants:

```json
"variants": [{"firmware": "1.85", "sha256": "…",
              "hooks": {"ub_hook_key_filter": "0x2e568"}, "bindings": {}}]
```

At run time the injector takes the variant whose hash is the process's; a
1.85 program that is byte for byte the 1.82 one (listed in `platform/delivery/injector.c`)
takes the 1.82 variant. Give a variant only for code you compared with the
1.82 code instruction by instruction, and say how in its `note`.

Several payloads may live in the same process, one per module part.

## Rules

1. **Exact hash first.** Never touch a process (or a file you patch in
   memory) whose SHA-256 is not the one you analysed. The core does this for
   processes; check files yourself, as `features/subtitles/helper/english_text.h` does.
2. **Verify before you write.** Read the bytes or value you are about to
   change and compare them with the stock value; if they differ, log it and
   do nothing.
3. **RAM only.** No writes to flash, EEPROM, firmware files or the drive.
4. **Prefer data over code.** A data write or page overlay is safer than a
   hook. If you need a hook, keep the payload small and on the thread that
   already calls the hooked function.
5. **Fail closed and say why.** If something is unexpected, leave the player
   as it is and write one `UB_ALWAYS` line explaining it.
6. **Call `ub_changed()` after changes.** Mark long-lived process parts
   `guarded` when appropriate. The current breaker treats any process exit
   as a failure, so do not use it for a process that normally ends per disc.
7. **Document the firmware facts** in the module's header comment: which
   function or address, what it does, how you found it.

## Testing

- `python source/tests/run_tests.py` runs the host tests (x86, WSL or native Linux). Add a
  test for any parser or decision logic next to the tests of its layer, as the
  tree it tests is laid out (`tests/features/region/region_test.c` tests
  `features/region/`); job names stay the file names. `config_test` builds the real module set and checks
  that the shipped `modules.cfg` parses without warnings, so add your
  section there.
- Before a commit or a build for the player: the full `python source/build.py`
  (needs the firmware files, below) and the full `run_tests.py` (`ALL PASSED`;
  `--quick` and `--only` are for the inner loop and are no gate). Both build
  with `-Wall -Wextra -Werror`, and the build runs `boundaries.py --build`.
- `python source/build.py --helper` is the offline path without firmware
  files: it rebuilds only engage from the committed `generated/` files. It
  stops with "bus/flag inputs changed: run a full build" when anything under
  `platform/bus/`, a body header registered in `platform/bus/ops.h` or an
  effective flag changed since the full build that wrote
  `generated/bus_build_id.h` (the bus build id every peer checks); any other
  engage-only change keeps it working.
- On the player: test with `[log] level=debug`, read the log in OPTIONS >
  UB820 Helper > Helper log, and say in your pull request which disc
  types and menu languages you tried.

## Building the helper

The build scripts run on Windows with WSL Ubuntu. Install
`arm-linux-gnueabihf-gcc`, `gcc` and `qemu-arm` in WSL, and Python with
`pyelftools`, `capstone` and `keystone-engine` on Windows.

They also run natively on Linux (Ubuntu and its derivatives), where every
command runs directly instead of through `wsl.exe`. Install the same tools
there; `bubblewrap` lets the tests run in parallel and `ccache` is optional:

```sh
sudo apt install gcc gcc-arm-linux-gnueabihf qemu-user rsync bubblewrap ccache
pip install pyelftools capstone keystone-engine   # in a virtualenv
```

The commands below are the same; on Linux set the firmware paths with
`export` instead of `$env:`.

Offline, without firmware files (engage only, from the committed generated
payloads; not a substitute for the full build before a commit):

```sh
python source/build.py --helper
```

The result is `source/build/engage`. The script also runs its self-test and
checks file hashing under QEMU. To rebuild payloads and their hook tables,
provide the decoded stock firmware paths in PowerShell:

```powershell
$env:UB820_FIRMWARE_DIR = 'C:/firmware/v182/appfs/dtvrec/bin'
$env:UB820_FIRMWARE_DIR_185 = 'C:/firmware/v185/appfs/dtvrec/bin'
python source/build.py
python source/tests/run_tests.py
```

`UB820_ROOTFS_LIB` can override the directory containing the stock
`libc-2.20-2014.11.so`; the default is the 1.82 firmware's `rootfs/lib`.
Firmware files are not included in this repository. Build reports are written
to `source/build/`.

The optional CPU component is embedded from its checked-in binary. Ordinary
helper builds do not rebuild the kernel component. Its source, licenses,
verification and separate rebuild instructions are in
[`source/features/cpu/kernel/`](source/features/cpu/kernel/README.md).
