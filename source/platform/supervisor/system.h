/* engage's SYSTEM owner: SYS_SET_OPTION and SYS_ACTION on
 * engage.sock, and the SYSTEM topic.
 *
 * The option registry is the modules' option tables: an option with a bus id (struct
 * ub_option.bus) is a SYSTEM option of its module. A SET_OPTION is decided before its DONE and
 * cannot fail after it (prepare, then commit): unknown or reserved -> R_OPTION, outside the
 * values -> R_VALUE, class READONLY -> R_READONLY, the module switched off or the option not
 * ready (ub_sys_avail) -> R_UNAVAILABLE, then the module's pure check; DONE{chg}; then class RAM is
 * applied and staged here (ub_config_stage) and the module's set does its follow-up, class EFFECT
 * goes to the module's set, which starts the effect in its pass. Actions belong to the module
 * that lists them (struct ub_module_bus.actions).
 *
 * The rest of the topic is the modules' state, set through the calls below (flags, log mode,
 * facts, effects, notes, action outcomes) and the CONFIG domain's settlements. Every call only
 * changes RAM and marks the topic for the loop to publish; none may be made from a render.
 * Everything here runs on engage's one thread.
 */
#ifndef UB_SYSTEM_H
#define UB_SYSTEM_H
#include <stdint.h>
#include "platform/supervisor/system_wire.h"

struct ub_bus_call;
struct ub_bus_json;

/* The option is offered (its module is on and ready): 1, or not: 0 (refused R_UNAVAILABLE). */
void ub_sys_avail(uint16_t option, int avail);
/* Class EFFECT: the effect state of change chg (0: a change of the module's own, e.g. the policy
 * sent at start) and the effective value (-1 unknown); code: < 0x100 the producer's own result,
 * else enum ub_sys_effect_code. */
void ub_sys_effect(uint16_t option, uint32_t chg, uint8_t effect, int32_t value, uint16_t code);
/* Class EFFECT: only the effective value (-1 unknown), for a state found or reached without a
 * change (a start, an automatic apply, a refresh); the last change's effect state stays. */
void ub_sys_effect_value(uint16_t option, int32_t value);
/* The newest admitted change of an option (0 none this run) and its requested value. */
uint32_t ub_sys_option_chg(uint16_t option);
int32_t ub_sys_option_requested(uint16_t option);
/* An option's or an action's note (printf; cut at UB_SYS_NOTE_MAX bytes). */
void ub_sys_option_note(uint16_t option, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void ub_sys_action_note(uint16_t action, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
/* An action's admitted run act_chg ended: outcome (enum ub_sys_outcome) and, for one that saves,
 * the settlement of the write it needed (saved enum ub_store_saved or UB_SYS_SAVED_NONE, reason,
 * media_gen for SAVED), and a diagnostic code. An act_chg that is not the newest is ignored. */
void ub_sys_action_end(uint16_t action, uint32_t act_chg, uint8_t outcome, uint8_t saved, uint8_t reason,
                       uint16_t code, uint32_t media_gen);
/* The newest admitted run of an action (0 none) and whether it still runs. */
uint32_t ub_sys_action_chg(uint16_t action);
int ub_sys_action_running(uint16_t action);
/* Header flags (enum ub_sys_flag), the log mode, the facts. */
void ub_sys_flag(uint32_t flag, int on);
void ub_sys_log_mode(uint8_t mode);
void ub_sys_facts_region(uint8_t disc_region, uint8_t player_region);
void ub_sys_facts_ssh(uint8_t running, int32_t code);
void ub_sys_facts_cpu(uint8_t effective);
/* The CONFIG domain settled a key's change: the topic shows it (config.c calls it). */
void ub_sys_changed(void);

/* ---- the loop's side (platform/supervisor/engage_bus.c) --------------------------------------- */
void ub_sys_init(void);                              /* once at start: the epoch */
void ub_sys_on_request(struct ub_bus_call *c);      /* SYS_SET_OPTION and SYS_ACTION */
uint16_t ub_sys_render(uint8_t *body, uint16_t cap); /* the SYSTEM topic now (pure) */
int ub_sys_take_dirty(void);                         /* 1 once after a change: publish */
void ub_sys_dump(struct ub_bus_json *j);             /* "system" section of engage ctl dump (pure) */
#endif
