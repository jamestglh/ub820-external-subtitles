#ifndef UB_CORE_H
#define UB_CORE_H
/* UB820 QoL module interface.
 *
 * A module is one feature that can be switched on or off in sub/modules.cfg.
 * It consists of parts; each part works on one player process (or on none),
 * may carry an in-process payload, and gets a step() call once per second.
 * The core finds the process, checks its exact executable hash, installs the
 * payload, notices when the process ends and runs the circuit breaker. A part
 * must not touch a process whose hash was not verified (target->verified==1,
 * which is the only state in which step() is called for a process part).
 */
#include "platform/delivery/injector.h"
#include "platform/log/log.h"
#include "platform/os/sys.h"
#include <stddef.h>
#include <stdint.h>

/* Integer option "key=value" in the module's [section]. names (optional,
 * NULL-terminated) lets "key=name" select min+index. bus: the option's SYSTEM id on
 * engage.sock (enum ub_sys_option, platform/supervisor/system_wire.h; its value is min+index
 * of names), 0 for an option no UI sets: the modules' option tables are the one option
 * registry. */
struct ub_option {
 const char *key;
 int min,max;
 int *value;
 const char *const *names;
 uint16_t bus;
};

struct ub_target {
 int pid;
 unsigned long long born;     /* start time, tells a reused PID apart */
 int verified;                /* 1 exact hash, -1 mismatch, 0 not checked */
 int installed,failed,attempts;
 /* Install refused because the hook sites already held changed code (for
  * example a previous helper run's hooks, still resident this boot). */
 int changed_code;
 unsigned retry;
 unsigned changed;            /* order of this part's first change, 0 = none */
 int state[8];                /* part-private, zeroed for every new process */
 struct ub_code_ranges code;  /* where this part's code lives in it (the crash breaker's) */
};

struct ub_plan_builder;
struct ub_part {
 const char *name;                 /* log label inside the module */
 const char *process,*sha256;      /* NULL process: step() runs every second */
 const struct ub_payload *payload; /* optional, installed before step() */
 int guarded;                      /* may be switched off by the circuit breaker */
 /* Before install: setting target->retry defers without consuming an install
  * attempt; setting target->failed refuses installation for this instance. */
 void (*prepare)(struct ub_part *,struct ub_target *);
 void (*step)(struct ub_part *,struct ub_target *);
 /* core-owned */
 struct ub_target target;
 const char *module;
 int tripped;
 /* Optional, for Class A programs (platform/delivery/premain.c): called while the
  * program's launch plan is built (sha: its executable). Returns 1 to put
  * the part's pre-main payload in the plan, 0 to leave it out; may add
  * patch units of its own. NULL: the payload goes in when the part is on. */
 int (*plan)(struct ub_part *,struct ub_plan_builder *,const char *sha);
};

/* What a module adds to engage.sock (platform/supervisor/engage_bus.c serves it). Every hook runs
 * on engage's one thread, in its loop, never inside a module tick or a store
 * hook, and also while the module is switched off or not started yet (its state then is the one
 * before start(); a MUTATE or QUERY of its own is then refused UB_SYS_R_UNAVAILABLE by its own
 * handler, a REPORT dropped: one rule for every module op).
 *   ops, request: the server's op-table entries this module owns (bus.h struct ub_bus_op), one owner
 *     per op; request handles each of them: it answers (a MUTATE or QUERY exactly once, bus.h),
 *     records what the module acts on and never starts an effect, forks or touches the USB stick.
 *   dump: optional, the module's section of "engage ctl dump engage" (pure, bus.h).
 *   actions, action: the SYS_ACTION ids this module owns. action(m, id, 0, &retry) decides
 *     admission without effect: 0 admit, a UB_SYS_R_* refusal, or -1 busy (retry_ms set);
 *     action(m, id, act_chg, 0) after the DONE was queued records the admitted action (cannot fail).
 *   topic, render: optional, one topic of the engage topic table (platform/bus/ops.h), rendered
 *     at send time (pure).
 *   pass: optional, the module pass: called by the loop after a handler recorded work for this
 *     module (ub_engage_kick), outside any handler: it starts what was recorded (an effect, a
 *     store job). The module's 1 s step runs it too. */
struct ub_bus_op;
struct ub_bus_call;
struct ub_bus_json;
struct ub_module;
struct ub_module_bus {
 const struct ub_bus_op *ops;
 unsigned op_count;
 void (*request)(struct ub_module *,struct ub_bus_call *);
 void (*dump)(struct ub_module *,struct ub_bus_json *);
 const uint16_t *actions;
 unsigned action_count;
 int (*action)(struct ub_module *,uint16_t action,uint32_t act_chg,uint32_t *retry_ms);
 uint16_t topic;
 uint16_t (*render)(struct ub_module *,uint8_t *body,uint16_t cap);
 void (*pass)(struct ub_module *);
};

struct ub_module {
 const char *id,*summary;
 int enabled;                       /* default; the config may change it */
 const struct ub_option *options;   /* terminated by {0} */
 void (*start)(struct ub_module *); /* once, after the config is read */
 struct ub_part *parts;
 unsigned part_count;
 /* Optional command line handled before the helper starts (another process,
  * e.g. one the kernel runs); returns the exit code, or -1 if not its own. */
 int (*command)(int argc,char **argv);
 /* Optional disabled-module housekeeping, once after config and on existing
  * core ticks. May reconcile/finish an already resident operation; must not
  * activate the disabled feature. NULL leaves disabled modules untouched. */
 void (*disabled_step)(struct ub_module *);
 /* Optional: what this module adds to engage.sock (struct ub_module_bus above). */
 const struct ub_module_bus *bus;
 /* Optional, for the options of this module with a bus id (SYS_SET_OPTION):
  * check is pure and may be called again: 0 admit, a UB_SYS_R_* refusal, or -1 busy (retry_ms
  * set). set runs only after the DONE was queued and cannot fail: it records the admitted value
  * as change chg. Class RAM: the SYSTEM owner has already applied and staged the value
  * (ub_config_stage) when set is called; set does the module's follow-up (retried in the module
  * pass if it can fail). Class EFFECT: set records the request; the effect starts in the module
  * pass and the value is staged only once the effect is confirmed. NULL check admits. */
 int (*check)(const struct ub_option *,int value,uint32_t *retry_ms);
 void (*set)(const struct ub_option *,int value,uint32_t chg);
};

extern struct ub_module *const ub_modules[]; /* generated/registry.c */

/* Record that a part changed its process; the newest guarded change is the
 * first one switched off if that process ends. */
void ub_changed(struct ub_part *part);
/* 1 when every enabled payload part for this process has finished installing
 * (installed, failed or switched off): one ptrace session at a time. */
int ub_settled(const char *process);
/* The PID of process as engage's last process scan saw it (0: not running). The first call adds
 * it to the scan (process must stay valid: a string literal), so it is known from the next tick. */
int ub_process_pid(const char *process);
int ub_module_enabled(const char *id);

/* Process memory and files (platform/delivery/procmem.c). */
int ub_mem_read(int pid,uint32_t address,void *buffer,size_t length);
int ub_mem_write(int pid,uint32_t address,const void *buffer,size_t length);
/* Start of the first mapping (file offset 0) whose path ends with suffix. */
uint32_t ub_map_base(int pid,const char *suffix,char *path,size_t path_size);
/* The /proc/mounts line whose mount point is the longest prefix of path. */
int ub_mount_for(const char *path,char *line,size_t line_size);

/* Config (platform/supervisor/config.c): the CONFIG domain owner of the stick store.
 * sub/modules.cfg and sub/disc_style.cfg are read once at start; the
 * module choices of sub/ub820_menu.cfg are the CONFIG domain: read at start through the store,
 * staged per key, and written back by the store's flush, on top of a fresh read of the file. */
/* At start, before any module starts: the start-up read through engage's loop, until it settled
 * or its budget passed; then the files are applied. What was not read stays unknown. */
void ub_config_load(void);
/* The menu configuration was read completely or confirmed absent at startup. */
int ub_menu_known_at_start(void);
/* The declared option of a module, or 0. */
const struct ub_option *ub_option_find(const char *module,const char *key);
/* A choice for sub/ub820_menu.cfg: *o->value = value at once (in RAM, the value in effect), and the
 * key is staged as change chg (0: a change of the module's own, no UI waits for it) with the store's
 * urgency (enum ub_store_urgency). It cannot fail: every declared key has its slot from start. Only
 * from bus handlers and the module pass (never from a store event).
 * Returns the stamp of this stage. value must be within the option's range. */
uint32_t ub_config_stage(const struct ub_option *o,int value,unsigned urgency,uint32_t chg);
/* The newest settlement of a key's changes: chg it covered (0 none yet), saved (enum
 * ub_store_saved, 0xff none), reason (enum ub_store_reason) and the attachment (SAVED only). */
/* current: SAVED on the stick that is in now; a consumer never compares generations itself */
struct ub_config_settled { uint32_t chg,media_gen; uint8_t saved,reason,current; };
void ub_config_settled(const struct ub_option *o,struct ub_config_settled *out);
/* The same for the first settlement of the key's newest settled change (a retry of that change never replaces it):
 * for a join that must answer with exactly its change's first outcome (GREEN). */
void ub_config_first_settled(const struct ub_option *o,struct ub_config_settled *out);
/* ub_config_stage, written by the flush only where the stick's own value of the key (absent: 0) is
 * expect; otherwise the stick keeps its value and the change settles NOT_SAVED (W_COMPOSE). For a
 * value that must never land on another stick's (the CPU safety marker). */
uint32_t ub_config_stage_cas(const struct ub_option *o,int value,int expect,unsigned urgency,uint32_t chg);
/* The key's change not yet saved is withdrawn: no later flush writes it (a flush already composing
 * it still settles it once). Nothing is staged; *o->value is the caller's to set. For a change
 * whose meaning ended with its first outcome (the CPU safety marker's arm).
 * The same callers as ub_config_stage. */
void ub_config_unstage(const struct ub_option *o);

/* Core loop (platform/supervisor/core.c); split out so host tests can drive it. */
void ub_core_start(void);
void ub_core_tick(void);
#endif
