#ifndef UB_INJECTOR_H
#define UB_INJECTOR_H
#include <stdint.h>
#include <stddef.h>
struct ub_hook_spec {
 uint32_t target,length;
 const char *replacement,*original_pointer;
 const unsigned char *expected,*trampoline;
 uint32_t trampoline_length;
};
struct ub_binding { const char *symbol; uint32_t value; };
/* One firmware build a payload can go into: that executable's exact hash and
 * its addresses (hooks with their expected bytes and trampolines, bindings,
 * where the gateway page can go). The payload's code is the same for all. */
struct ub_payload_variant {
 const char *firmware,*sha256;
 const struct ub_hook_spec *hooks; unsigned hook_count;
 const struct ub_binding *bindings; unsigned binding_count;
 uint32_t gateway_hint;
 /* Pre-main payloads only: the library all hooks lie in (absolute path) and
  * its SHA-256 in this firmware, as ub_patch_variant; 0 when they lie in the
  * program itself (build.py: the manifest hooks' one "source_image"). */
 const char *module,*module_sha256;
};
struct ub_payload {
 const char *process,*sha256;          /* sha256: the 1.82 pin, variants[0] */
 const unsigned char *elf; size_t elf_size;
 const struct ub_payload_variant *variants; unsigned variant_count;
 const char *name;                     /* <module>_<payload>, the plan unit name */
 int premain;                          /* manifest "delivery": "premain": never installed by ptrace */
};
/* Code patches declared in a patch manifest (build.py verifies every site's
 * stock bytes in each firmware): a closed list of replacements per site; a
 * module picks one by name, never supplies bytes. Delivered by the plan. */
struct ub_patch_site {
 const char *name; uint32_t address,length;
 const unsigned char *expected;
 const char *const *choice_names; const unsigned char *const *choices; unsigned choice_count;
};
struct ub_patch_variant {
 const char *firmware,*sha256;
 const struct ub_patch_site *sites; unsigned site_count;
 /* The library the sites lie in (absolute path) and its SHA-256 in this
  * firmware; 0 when they lie in the program itself. */
 const char *module,*module_sha256;
};
struct ub_patch_set {
 const char *name,*process;
 const struct ub_patch_variant *variants; unsigned variant_count;
};
/* The variant for the executable hash sha (exact, or 1.82 for a code-identical
 * 1.85 build as ub_payload_variant), NULL if none. */
const struct ub_patch_variant *ub_patch_variant(const struct ub_patch_set *set,const char *sha);
/* Index of the choice named name at a site, -1 if absent. */
int ub_patch_choice(const struct ub_patch_site *site,const char *name);
/* The variant for an executable whose SHA-256 is sha: one with that exact
 * hash, or the 1.82 variant for a 1.85 build whose code is byte-identical to
 * 1.82 (ub_firmware_injectable); NULL if none, then nothing is installed. */
const struct ub_payload_variant *ub_payload_variant(const struct ub_payload *payload,const char *sha);
/* 0 installed; 1 a hook site holds code that is not stock (e.g. hooks of
 * an earlier helper run): nothing was changed, the process was not stopped,
 * and retrying will not help; -1 safely not installed, may be retried;
 * -2 rollback failed, the process is quarantined. */
int ub_install_payload(int pid,const struct ub_payload *payload);
/* Up to UB_BATCH_MAX payloads of one process in one stop (one
 * stop_threads, one detach); rc[i] as ub_install_payload for each. Returns
 * how many were installed. */
#define UB_BATCH_MAX 8
/* Where a part's code lives in a process (for the crash breaker): its image
 * with the trampolines after it, [image, image+span+4096), and its gateway
 * pages. Empty (image 0) for code changed in place only. */
struct ub_code_ranges { uint32_t image,span; uint32_t gateway[8]; unsigned gateways; };
int ub_code_contains(const struct ub_code_ranges *r,uint32_t address);
/* The code ranges of member i of the last batch (valid when it was installed). */
void ub_batch_code(unsigned i,struct ub_code_ranges *out);
int ub_install_batch(int pid,const struct ub_payload *const *payloads,unsigned n,int *rc);
/* The stage member i of the last batch ended at (its own, not the last one's). */
const char *ub_batch_stage(unsigned i);
/* Without stopping the process, reads every hook site of the variant for the
 * executable hash sha: 0 all stock, 1 one is not stock (refuse, do not adopt),
 * -1 not readable yet or no variant. Names the site in ub_install_stage(). */
int ub_hook_sites(int pid,const struct ub_payload *payload,const char *sha);
/* The phase ub_install_payload was in at its last return; names the step a
 * retry stalled on (e.g. "stop", "thread-busy", "base-mmap", "gateway"). */
const char *ub_install_stage(void);
/* Diagnostic one-shot injection into pid; logs the result. Returns the remote
 * syscall rc. See `engage --probe`. */
int ub_probe(int pid);
/* 0 replaced (or already replaced), 1 current bytes match neither, negative:
 * the step that failed. Failed swaps restore anonymous original bytes and
 * protection, or quarantine the process if recovery cannot be verified. */
enum { UB_OVERLAY_ARGS=-1, UB_OVERLAY_STOP=-2, UB_OVERLAY_READ=-3, UB_OVERLAY_MAP=-4,
       UB_OVERLAY_FILL=-5, UB_OVERLAY_SEAL=-6, UB_OVERLAY_SWAP=-7, UB_OVERLAY_VERIFY=-8, UB_OVERLAY_RECOVER=-9 };
int ub_overlay_pages(int pid,uint32_t address,const unsigned char *expected,const unsigned char *replacement,uint32_t length);
/* Stops every thread of pid (ptrace), calls fn(pid, mem, arg) with mem an
 * open /proc/<pid>/mem, and lets the process go on. Returns fn's result, or
 * -1 if the process could not be stopped (fn is then not called). A callback
 * result of -2 means its rollback failed: quarantine rather than resume. */
int ub_while_stopped(int pid,int (*fn)(int pid,int mem,void *arg),void *arg);
/* A program for which ub_premain_only() (platform/delivery/premain.c, weakly linked) is
 * 1 is never stopped: every code change reaches it before main. */
/* Complete deferred, nonblocking detach after a thread took longer than the
 * pause deadline (e.g. uninterruptible I/O). Call once per supervisor tick. */
void ub_injector_poll(void);
struct ub_code_patch {
 uint32_t address,length;
 const unsigned char *expected,*alternate,*replacement;
};
/* One stopped transaction: preflight every executable mapping and byte range,
 * reject every thread PC within a range, then write and verify all sites.
 * replacement is also an accepted input, alternate may be NULL. 0 success,
 * 1 unknown bytes, -1 safely aborted/retry, -2 rollback failed/quarantined. */
int ub_patch_code(int pid,const struct ub_code_patch *patches,unsigned count);
/* Last transaction phase, with the failing address/TID and OS error. */
const char *ub_patch_stage(void);

const char *ub_overlay_error(int rc);
int ub_hash_file(const char *path,char result[65]);
/* SHA256 of embedded immutable bytes, without a temporary file. */
void ub_hash_bytes(const void *data,size_t size,char result[65]);
/* Whether a file whose SHA-256 is have may stand in for the 1.82 file
 * pinned: 182 the same file, 185 a supported 1.85 build (code-identical, or
 * data-only with addresses a module selects by version), 0 neither. Accepted
 * 1.85 builds are not yet confirmed on a player. */
int ub_firmware_match(const char *have,const char *pinned);
/* 1 when a payload's code may be injected into have for a 1.82 pinned file:
 * the same file, or a 1.85 build whose code is byte-identical. A data-only
 * 1.85 match is NOT injectable. */
int ub_firmware_injectable(const char *have,const char *pinned);
#endif
