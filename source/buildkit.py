"""Execution helpers shared by build.py and tests/run_tests.py (a Windows host with the tools in WSL,
or a Linux host with the tools installed natively).

parallel(cmds)  one bash fragment that runs independent commands at the same time, at most
                UB820_JOBS (default: the CPU count in WSL) at once. Each command's output goes
                to its own file and every file is printed in the given order once all have
                ended, so the log reads as a serial run; the fragment fails if any command did.
                Use it only for commands that write separate outputs (one object file each):
                their artefacts are then the same bytes as a serial run.
LINUX44_LDFLAGS link flags platform/os/linux44.c needs (see there).
firmware_analysis(root)  the workspace folder with both firmware extracts at or above root (or None).
CCACHE          shell prefix putting Ubuntu's ccache masquerade directory (/usr/lib/ccache: gcc,
                arm-linux-gnueabihf-gcc, ...) first on PATH when ccache is installed. ccache
                keys every object on the compiler, its arguments and the preprocessed input
                (direct mode: the source and every header it includes), so a hit gives the
                bytes the same compile would produce. Links and multi-source compile-and-link
                commands pass through uncached. UB820_CCACHE=0 turns it off.

toolchain(*opts)  the prefix that runs a command in the toolchain's Linux: wsl.exe -d Ubuntu with
                opts on Windows, nothing on Linux (the command runs directly).

The project's runners keep using one wsl.exe call per step; a step with many compiles
becomes one call through parallel() instead of one call per compile.
"""
import os
import posixpath
import re
import shlex
from pathlib import Path

JOBS_ENV = 'UB820_JOBS'
# Link flags of every static glibc program that carries platform/os/linux44.c (engage, sys_check):
# its start-up hook turns rseq off (glibc.pthread.rseq=0); without the flag it does not link.
LINUX44_LDFLAGS = ['-Wl,--wrap=__tunables_init']


def firmware_analysis(root):
    """The workspace's extracts folder holding both firmware extracts (v182 and v185, each with
    appfs/dtvrec/bin/apl_bdv): the nearest one at or above root, or None. One lookup for
    tests/run_tests.py and genmerge.py."""
    root = Path(root).resolve()
    for base in [root, *root.parents]:
        a = base / 'analysis'
        if all((a / v / 'appfs' / 'dtvrec' / 'bin' / 'apl_bdv').is_file() for v in ('v182', 'v185')):
            return a
    return None


def ccache_prefix():
    """Shell commands enabling ccache for the compilers named on the rest of the line."""
    if os.environ.get('UB820_CCACHE', '1') == '0':
        return 'export CCACHE_DISABLE=1; '   # also when ccache is already on PATH
    return 'if [ -x /usr/lib/ccache/gcc ]; then export PATH=/usr/lib/ccache:$PATH; fi; '


def parallel(cmds, jobs=None):
    """A bash fragment running cmds concurrently (see the module notes). jobs: the
    concurrency limit (default: $UB820_JOBS, else nproc). Usable inside a && chain."""
    cmds = list(cmds)
    if not cmds:
        return 'true'
    if len(cmds) == 1:
        return cmds[0]
    limit = str(int(jobs)) if jobs else '${%s:-$(nproc)}' % JOBS_ENV
    # one line (it can travel as a single bash -c argument). set +e: a caller's set -e
    # must not end the batch at the first failure (before every command was joined and
    # every log printed), as a && chain is not ended by it either. Each exit status goes
    # to a file; wait -n only throttles, and the final wait joins every command.
    parts = ['( set +e; _d=$(mktemp -d) || exit 1; _j=%s; _n=0;' % limit]
    for i, c in enumerate(cmds):
        parts.append('{ ( %s ); echo $? > "$_d/%d.rc"; } > "$_d/%d.log" 2>&1 &' % (c, i, i))
        parts.append('_n=$((_n+1)); if [ $_n -ge $_j ]; then wait -n; _n=$((_n-1)); fi;')
    parts.append('wait; _rc=0; for _i in $(seq 0 %d); do cat "$_d/$_i.log";'
                 ' [ "$(cat "$_d/$_i.rc" 2>/dev/null)" = 0 ] || _rc=1; done; rm -rf "$_d"; exit $_rc )' % (len(cmds) - 1))
    return ' '.join(parts)


def cc_link(cc, flags, sources, out, link_flags=None, libs='', objdir=None, depdir=None):
    """`cc <flags> <sources> <libs> -o <out>` as its two halves, so that ccache can keep every
    object: each source compiled with the same flags (all at once, parallel()), then the
    objects linked in the same order with link_flags (default: the same flags). This is
    what the compiler driver does itself with temporary objects, so the output is the same.
    flags, link_flags and libs are shell text; sources, out and objdir are WSL paths (objdir
    default: <out>.obj; it may be shell text such as "$o"). depdir (a WSL path): every compile
    also writes its make-style dependency file there (-MD -MF <depdir>/<n>-<name>.d), the
    files it really read; the objects are the same. Returns a shell command."""
    obj = objdir or quote(out + '.obj')
    names = [d[:-2] for d in depfile_names(sources)]
    objs = ['%s/%s.o' % (obj, n) for n in names]
    dep = ['' if depdir is None else ' -MD -MF %s' % quote('%s/%s.d' % (depdir, n)) for n in names]
    build = parallel('%s %s%s -c %s -o %s' % (cc, flags, d, quote(s), o) for s, o, d in zip(sources, objs, dep))
    link = flags if link_flags is None else link_flags
    mk = obj if depdir is None else '%s %s' % (obj, quote(depdir))
    return 'mkdir -p %s && %s && %s %s %s %s -o %s' % (mk, build, cc, link, ' '.join(objs), libs, quote(out))


def depfile_names(sources):
    """The dependency files cc_link(depdir=...) writes for these sources, in order: one per
    source, <n>-<name>.d (the roster a build checks: none missing, none more)."""
    return ['%d-%s.d' % (i, posixpath.basename(str(s).replace('\\', '/')).rsplit('.', 1)[0]) for i, s in enumerate(sources)]


def depfile_paths(text):
    """The prerequisites of one make-style dependency file (gcc -MD, one rule): every path after
    the rule's colon, with gcc's escapes (backslash-space, $$, backslash-#) undone. A file that
    is not such a rule raises ValueError (an unreadable dependency file is not "no inputs")."""
    body = text.replace('\\\r\n', ' ').replace('\\\n', ' ')
    m = re.match(r'\s*(?:\\.|[^\s:\\]|:(?!\s))+:\s', body)
    if not m:
        raise ValueError('not a make-style dependency rule')
    rest = body[m.end():].split('\n', 1)[0]
    out = [t.replace('\\ ', ' ').replace('$$', '$').replace('\\#', '#')
           for t in re.findall(r'(?:\\.|[^\s\\])+', rest)]
    if not out:
        raise ValueError('a dependency rule without prerequisites (a compile reads at least its source)')
    return out


def toolchain(*opts):
    """The argv prefix that runs a command in the toolchain's Linux (see the module notes)."""
    return ['wsl.exe', '-d', 'Ubuntu', *opts] if os.name == 'nt' else []


def wsl(p):
    """The WSL path of a Windows path, as every runner passes it to the compiler (on Linux: the path)."""
    s = str(Path(p).resolve()).replace('\\', '/')
    return '/mnt/' + s[0].lower() + s[2:] if len(s) > 1 and s[1] == ':' else s


def project_path(prereq, root):
    """A dependency file's prerequisite, normalised, as a path relative to the source root
    (root: its WSL path), or None outside it (toolchain headers, firmware libraries). Every
    compile gets absolute paths: a relative prerequisite raises ValueError."""
    if not prereq.startswith('/'):
        raise ValueError(f'relative prerequisite {prereq!r}')
    p, r = posixpath.normpath(prereq), posixpath.normpath(root)
    return p[len(r) + 1:] if p.startswith(r + '/') else None


def quote(s):
    return shlex.quote(str(s))
