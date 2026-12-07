# SSH runtime for the UB820

The optional SSH module provides an ordinary root SSH session in RAM. It bundles
static ARM tools: Dropbear server/key generator/client, BusyBox ash and utilities,
legacy SCP, and a standalone OpenSSH SFTP server. The helper remains the single
file installed on the stick: these components are embedded by `source/build.py`.

For diagnostic startup access, set `enabled=1` and `autostart=1` in `[ssh]` in
`sub/modules.cfg`, with the usual key or password configured. SSH starts once
after the helper reads its configuration, before other module initialization
and process patching. Both switches default to 0. A failed automatic start is
logged and can be retried from the menu; a manual Stop is not undone.
This is not a firmware boot service: it cannot cover a failure before `engage`
starts, and configuration/credential reads still need the vendor file service.

The environment belongs to SSH sessions. No firmware passwd entry, system shell,
system profile or firmware filesystem is changed. There is no forced command,
command whitelist or production chroot. The optional diagnostic session guard
remains off by default. Password login checks only the helper's own hash; if
that file is missing or unreadable, every password is refused. Dropbear never
falls back to the firmware account's password field.

## Session environment

- HOME and initial working directory: `/tmp/.ub820_ssh/home`.
- Shell: `/tmp/.ub820_ssh/bin/sh` (BusyBox ash).
- PATH starts with `/tmp/.ub820_ssh/bin`, then includes the normal firmware paths.
  Custom PATH entries retain normal precedence; ash does not force internal
  applets ahead of PATH.
- The private system login profile is `/tmp/.ub820_ssh/profile`; the usual
  `$HOME/.profile` and ENV handling remain available. Profiles and home contents
  survive Stop/Start until a power cycle.
- Incoming key authentication still reads the configured stick authorized_keys;
  outgoing SSH uses `$HOME/.ssh`, including keys and known_hosts.
- SFTP and both modern and legacy SCP work, including the managed root `~/` home.
  The bundled `ssh` command is Dropbear dbclient; host-key verification stays on.
- Standard session umask is 022. Signals and inherited descriptors are reset
  before launching tools; descriptor cleanup has no arbitrary 256-FD cap.

The firmware's absolute `/bin/sh` still means its original sash. Use `sh file.sh`
from the SSH PATH, or a `#!/tmp/.ub820_ssh/bin/sh` shebang for executable POSIX
scripts. This preserves factory scripts that intentionally use sash. Bundled
utilities' implicit shell helpers use the managed POSIX shell.

All managed directories are private (0700), secrets are 0600, and tools are
published as complete files by rename. Failed key generation never publishes a
partial final key. A full power cycle removes the environment.

## Host key

With `hostkey=stick` (the default) the ed25519 host key persists on the stick
as `sub/ssh_hostkey`, written through the storage tool like the helper's other
files (complete copy first, previous copy kept until the replacement is in
place). At every start the stick file is read and checked before it is copied
to `/tmp/.ub820_ssh/hostkey` (0600): exactly 83 bytes in Dropbear's ed25519
format, and a public half that the private half really derives (a key whose
halves disagree loads in Dropbear, but every client rejects its signatures).
RAM files are opened without following links and without blocking on special
files; the RAM key is always replaced by rename.

- No key on the stick: this power cycle's RAM key, or a new one from
  dropbearkey, is used and saved.
- A damaged key: it is first written to `sub/ssh_hostkey.bad`, then replaced.
  If that copy cannot be made, the stick is not changed.
- Any other read result (no stick, tool timeout, file over the tool's 1 MB
  limit): the stick is never written, because its state is unknown.

In every case SSH still starts; the fallback is a RAM-only key until the power
cycle. One log line gives the key's SHA256 fingerprint (the same form `ssh`
and `dropbearkey -y` print) and where it came from.

**The file is the private key.** Whoever has the stick, or a copy of the file,
can impersonate the player's SSH server to clients that trust that key. Use
`hostkey=ram` to keep the 0.3 behavior instead: the stick is not consulted, the
RAM key is reused across Stop/Start, and each power cycle makes a new identity
the client must verify again. Authentication is not weakened to hide that
change. To rotate a persisted key, delete `sub/ssh_hostkey` and fully restart
the player (a Stop/Start within the same power cycle saves the current RAM key
again).

## Linux 4.4 compatibility

The target has an ARM64 Linux 4.4.8 kernel with ARM32 compat applications. Tools
are static musl ARMv7 hardfloat binaries. `linux44_compat.c` preserves musl's
public 64-bit time ABI while making the older ARM clock/stat/timestamp syscalls
directly, avoiding repeated unsupported time64/statx probes on the vendor kernel.
The time32 kernel interface reports overflow rather than truncating times beyond
its representable range.

Only the standalone SFTP filesystem subsystem is built from OpenSSH; it does not
implement SSH transport or authentication. Those remain in Dropbear. SFTP uses the
same managed root home for its tilde expansion, without editing `/etc/passwd`.

## Rebuilding

Exact upstream sources/toolchain checksums are in `sources.json`; packaged
binary hashes and sizes are in `binaries.json`. Verify downloaded archives against
those values before unpacking. The BusyBox source archive is included under
`src/`, alongside this repository's complete config, patches and build recipe.
Corresponding license texts are in `licenses/`.

Use a Linux/WSL build environment with make, Python 3 and qemu-arm. The extracted
musl cross toolchain directory contains `bin/arm-linux-musleabihf-gcc`.

1. Apply `python3 patch_dropbear.py <clean-dropbear-source>` and run
   `UB820_MUSL_TC=<toolchain>/bin bash build_dropbear.sh <patched-source>`.
   Copy its dropbear, dropbearkey, scp and dbclient into `bin/` after validation.
2. Run `bash build_busybox.sh <busybox-source> <toolchain>`. It applies the patch,
   installs `busybox.config`, builds and writes `bin/busybox` by default.
3. Run `UB820_MUSL_TOOLCHAIN=<toolchain> bash build_sftp.sh <openssh-source>`.
   It applies `patch_sftp.py`, links the shared compatibility code and builds
   sftp-server. Copy the validated result to `bin/sftp-server`.
4. Run the repository's normal full build with both firmware inputs to regenerate
   `generated/tools.c` and the helper. The build hash self-test uses a generated
   text fixture and does not read a media file.

## Tests

`source/tests/run_tests.py` includes the SSH module and RAM-preparation unit tests:
real descriptor cleanup, inherited signal/umask state, atomic publication failure,
private directories, profiles, nonblocking rejection of FIFOs, key-generation
failure/retry/reuse, the ed25519 check (RFC 8032 vectors), and the stick host
key: load, generate and save, damaged files, unreadable or missing stick,
write failures and `hostkey=ram`. It also generates keys with the real ARM
dropbearkey under qemu-arm and compares its fingerprint with the helper's.

`test_linux44_compat.c` exercises the tool ABI under the musl cross compiler and
qemu-arm: stat fields, symlinks, large files, timestamp precision, sleep EINTR and
range errors. Link it together with `linux44_compat.c` as a static ARM executable.

`python source/tools/ssh/test_ssh_runtime.py` runs real ARM SSH binaries under
QEMU in a disposable local mount/PID namespace and chroot. It tests key/password
login, failure paths (including refusal of every password, the firmware account's
own included, once the helper's password hash is missing), HOME/cwd/SHELL/PATH,
normal commands, quoting, binary I/O,
PTY, scripts, outgoing SSH, TCP forwarding, SFTP, both SCP protocols, ordinary
PATH overrides, EOF during host-key confirmation, and awk shell helpers. The
chroot is a test fixture, not a restriction imposed on player sessions.

These tests do not replace the combined package test on the physical player.
