/* Building a launch plan (platform/delivery/plan.h) in the helper: from embedded payloads
 * and patch sets of the variant that matches the program's hash, plus the
 * module identities the helper measured once per boot. Serialization only:
 * no I/O (platform/delivery/premain.c publishes). Deterministic: the same inputs give the
 * same bytes, so an unchanged plan is never rewritten. */
#ifndef UB_PLAN_BUILD_H
#define UB_PLAN_BUILD_H
#include "injector.h"
#include "plan.h"
#include <stddef.h>
#include <stdint.h>

struct ub_plan_builder {
 uint32_t flags,shield,generation;
 /* launch.cfg flags (bd_launch.h) this plan asks of the launcher; not part
  * of the plan file. A part's plan() requests them for its own payload
  * (ub_plan_request_launch); they count only once that payload's unit is in
  * the plan (platform/delivery/premain.c), so a flag never outlives its unit. */
 uint32_t launch,launch_request;
 unsigned char exe_sha256[32];
 unsigned modules,units,error;
 struct { char name[UB_PLAN_MAX_NAME+1]; struct ub_plan_identity id; uint32_t flags,role; } module[UB_PLAN_MAX_MODULES];
 struct {
  uint32_t kind; char name[UB_PLAN_MAX_NAME+1];
  const struct ub_payload *payload; const struct ub_payload_variant *variant;
  const struct ub_binding *params; unsigned param_count;
  const struct ub_patch_variant *patches; unsigned char choice[UB_PLAN_MAX_SITES]; unsigned module;
  unsigned guards; struct { char path[UB_PLAN_MAX_PATH+1]; struct ub_plan_identity id; unsigned char digest[32]; int has_digest; } guard[UB_PLAN_MAX_GUARDS];
 } unit[UB_PLAN_MAX_UNITS];
};
/* exe_sha256: 64 hex digits of the program's SHA-256. 0 or -1. */
int ub_plan_begin(struct ub_plan_builder *b,const char *exe_sha256,struct ub_plan_identity exe,uint32_t flags,uint32_t shield,uint32_t generation);
/* A library the plan refers to (role, or a patch/hook site module). Returns
 * its module index, -1 when full or invalid. */
int ub_plan_add_module(struct ub_plan_builder *b,const char *name,struct ub_plan_identity id,uint32_t flags,uint32_t role);
/* A payload unit named payload->name with the variant's hooks, bindings, and
 * params (plan-time values for 4-byte payload symbols; may be 0/0). Returns
 * the unit index or -1. */
int ub_plan_add_payload(struct ub_plan_builder *b,const struct ub_payload *payload,const struct ub_payload_variant *variant,const struct ub_binding *params,unsigned param_count);
/* The same for hooks in a library: module is its index from
 * ub_plan_add_module, named as the variant's module; a variant without a
 * module needs 0 (the program), one with a module anything else. */
int ub_plan_add_payload_in(struct ub_plan_builder *b,const struct ub_payload *payload,const struct ub_payload_variant *variant,const struct ub_binding *params,unsigned param_count,int module);
/* From a part's plan(): launch.cfg flags for the payload it puts in. */
static inline void ub_plan_request_launch(struct ub_plan_builder *b,uint32_t flags){b->launch_request|=flags;}
/* A patch unit: choice[i] is the index of the replacement at site i (of
 * variant->sites); sites whose choice equals the expected bytes are kept and
 * cost nothing at load. Returns the unit index or -1. */
int ub_plan_add_patch(struct ub_plan_builder *b,const char *name,const struct ub_patch_variant *variant,const unsigned char *choice);
/* The same for sites in a library: module is its index from
 * ub_plan_add_module (the variant's module, measured by the caller). */
int ub_plan_add_patch_in(struct ub_plan_builder *b,const char *name,const struct ub_patch_variant *variant,const unsigned char *choice,int module);
int ub_plan_add_guard(struct ub_plan_builder *b,int unit,const char *path,struct ub_plan_identity id);
/* The same with the SHA-256 (64 hex digits) of the file's contents as they
 * were read for the decision: the loader checks identity and content. A
 * unit's guards either all carry a digest or none does. */
int ub_plan_add_guard_digest(struct ub_plan_builder *b,int unit,const char *path,struct ub_plan_identity id,const char *sha256);
/* The plan's size in out (<= capacity), 0 on any error or overflow. */
size_t ub_plan_finish(struct ub_plan_builder *b,unsigned char *out,size_t capacity);
#endif
