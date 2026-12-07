"""Build recipe of libubsubtext, shared by build.py (the release artefact) and
tests/run_tests.py (host and ARM tests, link gates, isolation test).

The library is our sources plus the vendored FreeType 2.13.3 subset, configured by
ftcfg/ (subtext_ftoption.h, subtext_ftmodule.h); third_party/freetype stays byte for
byte as vendored (MANIFEST.sha256).

ARM shared object (libubsubtext-<sha16>.so):
- every object -fPIC -fvisibility=hidden, -fstack-protector-strong;
- linked -nostdlib against the player's own libc-2.20 and ld-2.20 (so every versioned
  import is one glibc 2.20 has) plus a static libgcc, -z defs (nothing unresolved),
  -Bsymbolic, a version script with one global symbol (ub_subtext_get_api), relro and
  BIND_NOW, no build id;
- FreeType marks its API visibility("default") itself; the version script makes every
  such symbol local, so neither our FreeType nor anything else is exported, and every
  internal call binds inside the library (on the player, a default build under
  RTLD_LOCAL does call into the player's FreeType).
"""
import posixpath

FT = 'third_party/freetype/freetype-2.13.3'
FT_SOURCES = [FT + '/src/' + s for s in (
    'base/ftbase.c', 'base/ftinit.c', 'base/ftbitmap.c', 'base/ftglyph.c', 'base/ftstroke.c', 'base/ftsynth.c',
    'base/ftmm.c', 'base/ftbbox.c', 'base/ftdebug.c', 'autofit/autofit.c', 'truetype/truetype.c', 'cff/cff.c', 'sfnt/sfnt.c',
    'psaux/psaux.c', 'pshinter/pshinter.c', 'psnames/psnames.c', 'smooth/smooth.c')]
# our sources that need no FreeType header
CORE_SOURCES = ['lib/subtext/src/' + s for s in (
    'st_heap.c', 'st_enc.c', 'st_srt.c', 'st_tags.c', 'st_fw2311.c', 'st_gcache.c', 'st_classic.c', 'st_style.c',
    'st_cfg.c', 'st_effects.c', 'st_styled.c', 'st_api.c')]
FT_GLUE = ['lib/subtext/src/st_ft213.c']
# the pixel kernels of the styled path: loops over planes with independent iterations,
# built with the vectoriser's dynamic cost model (gcc -O2 alone only vectorises loops it
# can prove need no epilogue); results are integer and identical either way
KERNELS = ('st_effects.c', 'st_styled.c')
KERNEL_FLAGS = '-fvect-cost-model=dynamic'
ALL_SOURCES = CORE_SOURCES + FT_GLUE
MAP = 'lib/subtext/libubsubtext.map'
ARM = '-mthumb -march=armv7-a -mfpu=neon -mfloat-abi=hard'
WARN = '-Wall -Wextra -Werror'


def ft_flags(root):
    """Preprocessor flags of FreeType and of st_ft213.c (root: the source/ dir, POSIX)."""
    return ("-DFT2_BUILD_LIBRARY '-DFT_CONFIG_MODULES_H=<subtext_ftmodule.h>' '-DFT_CONFIG_OPTIONS_H=<subtext_ftoption.h>' "
            f"-I{q(root + '/lib/subtext/ftcfg')} -I{q(root + '/' + FT + '/include')}")


def include_root(root):
    """The project's one include root (build.py include_flags): the library's own
    sources write every project include from source/. FreeType's sources do not get it."""
    return f"-I{q(root)} -I{q(root + '/generated')}"


def q(s):
    return "'" + s.replace("'", "'\"'\"'") + "'"


def objects(root, out, cc, cflags, sources, ft=False):
    """Shell commands compiling sources into out/<name>.o; returns (commands, objects)."""
    cmds, objs = [], []
    for s in sources:
        o = posixpath.join(out, posixpath.basename(s)[:-2] + '.o')
        extra = ft_flags(root) if ft else ''
        if posixpath.basename(s) in KERNELS:
            extra += ' ' + KERNEL_FLAGS
        cmds.append(f'{cc} {cflags} {extra} -c {q(root + "/" + s)} -o {q(o)}')
        objs.append(o)
    return cmds, objs


def serial(cmds):
    return ' && '.join(cmds)


def arm_so_script(root, out, libc_dir, isolated=True, par=serial, deps=False):
    """Bash script building out/libubsubtext.so for the player (root, out, libc_dir: POSIX
    paths). isolated=False is the negative control of the isolation test: default
    visibility, no version script, no -Bsymbolic (never shipped). par turns the list of
    object compiles into one command (default: one after another; buildkit.parallel runs
    them at the same time: every compile writes its own object, the link is the same).
    deps=True: every compile also writes its dependency file next to its object (-MD:
    out/<name>.d), the files it read; the objects are the same."""
    cc = 'arm-linux-gnueabihf-gcc'
    vis = '-fvisibility=hidden' if isolated else ''
    base = f'{ARM} -O2 -fPIC {vis} -fstack-protector-strong -ffunction-sections -fdata-sections' + (' -MD' if deps else '')
    c1, o1 = objects(root, out, cc, f'-std=c99 {WARN} {base} {include_root(root)}', CORE_SOURCES)
    c2, o2 = objects(root, out, cc, f'-std=c99 {WARN} {base} {include_root(root)}', FT_GLUE, ft=True)
    # FreeType without the auto-vectoriser: gcc 13 -O2 for ARMv7 NEON vectorises a loop in
    # ftbase.c wrongly, and CFF outlines come out unscaled (about 256x: every CFF glyph then
    # fails with Out_Of_Memory in the renderer). Found by bisection: -O0 or
    # -fno-tree-vectorize for ftbase alone fixes it; the host build is not affected.
    c3, o3 = objects(root, out, cc, f'-std=gnu99 {base} -fno-strict-aliasing -fno-tree-vectorize -w', FT_SOURCES, ft=True)
    link = ('-shared -nostdlib -Wl,-z,defs -Wl,--gc-sections -Wl,--hash-style=sysv -Wl,--build-id=none '
            '-Wl,-z,relro -Wl,-z,now -Wl,-z,noexecstack -Wl,-soname,libubsubtext.so')
    if isolated:
        link += f' -Wl,-Bsymbolic -Wl,--version-script={q(root + "/" + MAP)}'
    libs = f'{q(libc_dir + "/libc-2.20-2014.11.so")} {q(libc_dir + "/ld-2.20-2014.11.so")} -lgcc'
    objs = ' '.join(q(o) for o in o1 + o2 + o3)
    return ' && '.join([f'mkdir -p {q(out)}', par([*c1, *c2, *c3]),
                        f'{cc} {ARM} {link} {objs} {libs} -o {q(out + "/libubsubtext.so")}'])


def host_objects_script(root, out, cflags, par=serial):
    """Bash script compiling FreeType and st_ft213.c for the host into out/ (for host tests
    that link the whole library statically). Returns (script, object paths)."""
    c2, o2 = objects(root, out, 'gcc', f'-std=c99 {WARN} {cflags} {include_root(root)}', FT_GLUE, ft=True)
    c3, o3 = objects(root, out, 'gcc', f'-std=gnu99 {cflags} -fno-strict-aliasing -w', FT_SOURCES, ft=True)
    return ' && '.join([f'mkdir -p {q(out)}', par([*c3, *c2])]), o3 + o2


def check_elf(readelf_dyn, readelf_syms, readelf_versions, readelf_headers, target_versions):
    """The link gates on readelf output of the built .so. Returns a list of failures.
    1. exactly one exported (defined, GLOBAL, DEFAULT) symbol: ub_subtext_get_api;
    2. DT_NEEDED only libc.so.6 and ld-linux-armhf.so.3 (the stack protector guard lives
       in ld.so on ARM), SYMBOLIC and BIND_NOW, no TEXTREL, no INIT/FINI(_ARRAY): the
       library runs no code when loaded;
    3. every GLIBC_x.y requirement is at most 2.20 and defined by the player's libc;
    4. no writable and executable segment, stack not executable."""
    import re
    bad = []
    exported = []
    for line in readelf_syms.splitlines():
        f = line.split()
        if len(f) >= 8 and f[0].endswith(':') and f[6] != 'UND' and f[4] in ('GLOBAL', 'WEAK') and f[5] == 'DEFAULT':
            if f[6] == 'ABS' and f[7] == 'UBSUBTEXT_1':
                continue                      # the version node of the script, not a symbol
            exported.append(f[7].split('@')[0])
    if exported != ['ub_subtext_get_api']:
        bad.append('exports: %s' % exported[:20])
    needed = re.findall(r'\(NEEDED\)\s+Shared library: \[([^\]]+)\]', readelf_dyn)
    if not set(needed) <= {'libc.so.6', 'ld-linux-armhf.so.3'}:
        bad.append('NEEDED: %s' % needed)
    if not re.search(r'\(FLAGS\)\s+.*SYMBOLIC', readelf_dyn) or not re.search(r'BIND_NOW|FLAGS_1\)\s+Flags:.*NOW', readelf_dyn):
        bad.append('SYMBOLIC / BIND_NOW missing')
    for tag in ('TEXTREL', '(INIT)', '(FINI)', 'INIT_ARRAY', 'FINI_ARRAY', 'PREINIT_ARRAY'):
        if tag in readelf_dyn:
            bad.append('dynamic tag ' + tag)
    versions = set(re.findall(r'Name: (GLIBC_[0-9.]+)', readelf_versions))
    for v in versions:
        major, minor = (int(x) for x in v[6:].split('.')[:2])
        if (major, minor) > (2, 20) or v not in target_versions:
            bad.append('needs ' + v)
    segs = re.findall(r'^\s*(LOAD|GNU_STACK)\s+(?:0x[0-9a-fA-F]+\s+){5}([RWE ]+?)\s+0x', readelf_headers, re.M)
    if not any(k == 'GNU_STACK' for k, _ in segs):
        bad.append('no GNU_STACK header')
    for kind, flags in segs:
        if kind == 'LOAD' and 'W' in flags and 'E' in flags:
            bad.append('writable and executable LOAD segment')
        if kind == 'GNU_STACK' and 'E' in flags:
            bad.append('executable stack')
    return bad
