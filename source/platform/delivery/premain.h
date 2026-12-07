/* Pre-main delivery in the helper: one launch plan per Class A child
 * (platform/delivery/plan.h), built from the enabled parts of that program and published
 * in RAM; and the receipts the loader (platform/delivery/loader/premain.c)
 * leaves in each child. A child whose plan is published without the legacy
 * flag is never stopped by ptrace (stop_threads asks ub_premain_only). */
#ifndef UB_PREMAIN_H
#define UB_PREMAIN_H
#include <stddef.h>
#include <stdint.h>
#ifndef UB_PREMAIN_DIR
#define UB_PREMAIN_DIR "/tmp/.ub820_premain"
#endif
#define UB_PREMAIN_LOADER UB_PREMAIN_DIR "/libub_premain.so"
#define UB_PREMAIN_RECEIPTS UB_PREMAIN_DIR "/r"
/* A receipt line: header + 16 units of at most ~100 bytes each. */
#define UB_PREMAIN_RECEIPT_MAX 4096
/* launch.cfg bits: which programs the launcher starts with the loader. */
enum { UB_PREMAIN_BDV=1u, UB_PREMAIN_BDPLAY=2u, UB_PREMAIN_DVDV=4u, UB_PREMAIN_SETTING=8u };
struct ub_premain_program { const char *name,*path; uint32_t bit,shield; };
extern const struct ub_premain_program ub_premain_programs[4];
/* Build every plan from the current parts and configuration and write the
 * ones that changed (atomic rename, a generation that never goes back within
 * a boot). write_mem selects the /proc/self/mem write primitive. Returns the
 * launch.cfg bit mask of programs with a published plan, -1 when the
 * directory is unusable. */
int ub_premain_publish(int write_mem);
/* The launch.cfg flags (bd_launch.h) the plans published now ask for: the
 * launch requests of their units (plan_build.h). */
uint32_t ub_premain_launch(void);
/* Remove every plan (native_events disabled). */
void ub_premain_clear(void);
/* The receipt of process pid (start time born) for unit: 1 installed, 0 not
 * installed (why holds the loader's reason), -1 no valid receipt (yet). */
int ub_premain_adopt(int pid,unsigned long long born,const char *unit,char *why,size_t why_size);
/* The same; for an installed unit also where its code lives (for the crash breaker). */
struct ub_code_ranges;
int ub_premain_adopt_code(int pid,unsigned long long born,const char *unit,char *why,size_t why_size,struct ub_code_ranges *code);
/* 1 when the program's published plan has no legacy flag: every code change
 * reaches it before main and nothing may stop it. Without a publication in
 * this process (engage --probe, a second helper) the plan file decides. */
int ub_premain_only(const char *name);
/* The library a patch variant names (variant->module) as a plan module:
 * its identity, its SHA-256 (once per file and boot) equal to the variant's
 * module_sha256. Returns the module index for ub_plan_add_patch_in, -1 when
 * the file is missing or another build (the unit is then left out). */
struct ub_plan_builder;struct ub_patch_variant;
int ub_premain_library(struct ub_plan_builder *b,const struct ub_patch_variant *v);
/* The same for any library by path and SHA-256 (a payload variant's module). */
int ub_premain_module(struct ub_plan_builder *b,const char *path,const char *sha256);
/* Receipts of ended processes are removed; returns how many. */
unsigned ub_premain_sweep(void);
#endif
