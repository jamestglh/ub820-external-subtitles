/* engage's loop: engage.sock's server and the one stick store, driven by one poll() on engage's one
 * thread.
 *
 * engage's one thread owns both. Both are pull APIs: the loop watches their descriptors, ticks them
 * when due and drains them to quiescence (the store to zero, then the bus to zero, again until a
 * whole pass yields nothing), then runs the module passes that a handler asked for, and drains
 * again. Handlers (a bus request, a store event) record and answer; they never start an effect,
 * fork or touch the USB stick, and a store event handler never stages a domain: the
 * module pass and the modules' 1 s steps act on what they recorded.
 *
 * The server's op table is engage's own ops (SYSTEM: SET_OPTION and ACTION; STORE: GET) and the
 * ops the modules declare (struct ub_module_bus, ub.h), each op owned by one; its topic table is
 * platform/bus/ops.h's: RECEIPT, SYSTEM, STORE STATE, STYLE (a module's topic). The store is opened
 * with engage.sock as its bus (STATE topic) and the write gate of platform/store/write_gate.h.
 * Its evidence lines ("store start: ...", "store ring: seq=...") go to
 * engage's log from here, the one place that writes them.
 */
#ifndef UB_ENGAGE_BUS_H
#define UB_ENGAGE_BUS_H
#include <stdint.h>
#include "platform/store/store.h"

struct ub_module;

/* At start, after the bus directories exist and before the configuration is read: opens the
 * store once (logged; unavailable: every stick read and write is refused) and engage.sock. 0
 * serving; -1 engage.sock not served yet (logged once; ub_engage_idle() tries again once a second
 * until it serves; everything else works meanwhile). Idempotent. */
int ub_engage_bus_open(void);
/* engage's wait between module ticks: ms of loop iterations (at least one poll, also for 0). */
void ub_engage_idle(unsigned ms);
/* A handler recorded work for module m: its bus->pass runs in this loop iteration, after the drain. */
void ub_engage_kick(struct ub_module *m);
/* A topic of engage's table changed (platform/bus/ops.h); never from a render or dump. */
void ub_engage_publish(uint16_t topic);
/* The terminal receipt of a module's deferred op (ub_bus_settle on engage.sock): 1 settled, 0 the ref was stale (expired,
 * or engage.sock not served). From a module's pass or handler; never from a render or dump. */
int ub_engage_settle(const struct ub_bus_ref *ref, uint8_t outcome, int32_t result, int32_t detail, int32_t value);

/* ---- the store, for engage's owners (domains and explicit jobs) --------------------------------- */
/* An explicit job's owner: its JOB_BETWEEN and JOB_DONE are handed to on_event, inside the loop's
 * store drain (a JOB_BETWEEN must be answered with ub_store_continue before the handler returns;
 * a JOB_DONE's RAM outputs are valid only inside it). */
struct ub_engage_job { void (*on_event)(struct ub_engage_job *job, const struct ub_store_event *ev); };
/* The store (0 when it is unavailable). */
struct ub_store *ub_engage_store(void);
/* ub_store_submit with spec->user = job: 0 admitted (*id), -1 refused (pool full, invalid, no
 * store), -2 refused by the write gate. */
int ub_engage_submit(struct ub_store_job_spec *spec, struct ub_engage_job *job, uint32_t *id);
/* Registers a domain and the handler of its DOMAIN_VIEWED and DOMAIN_SETTLED events. 0 / -1. */
int ub_engage_domain(const struct ub_store_domain *d, void (*on_event)(void *user, const struct ub_store_event *ev));
/* ub_store_changed on the one store (nothing without one). */
void ub_engage_changed(uint8_t domain, unsigned urgency);
/* This firmware is in the write gate (and the store is open). */
int ub_engage_write_enabled(void);
/* The store's state (zeroed without a store). */
void ub_engage_status(struct ub_store_state_hdr *out);
/* The one test of held stick evidence: 1 when gen (a job receipt's, a
 * view's or a settlement's media_gen) is the store's current readable generation now. 0 for gen 0, with no
 * store, with no readable stick, and after any attachment change since: the evidence is then unknown. */
int ub_engage_gen_current(uint32_t gen);
/* 1 while a store event is being handled: a stage then is a defect. */
int ub_engage_in_store_event(void);

/* ---- for the log's field-report lines ------------------------------------------------------------ */
/* The heartbeat's view: the store's media state by name ("unavailable" without a store), its
 * generation, and the connections engage.sock holds now (handshaking ones included). */
struct ub_engage_vitals { const char *media; uint32_t media_gen; unsigned sessions; };
void ub_engage_vitals(struct ub_engage_vitals *out);
/* The firmware whose kernel runs: the label of the storage_sets.h row whose kernel GNU build id
 * equals the running kernel's (/sys/kernel/notes), else "unknown". Read once per incarnation. */
const char *ub_engage_firmware(void);
#ifdef UB_HOST_TEST
/* Tests: open with this store configuration (the firmware tool and gate lists of the test), and close. */
int ub_engage_test_open(const struct ub_store_cfg *cfg);
/* Tests: open as the player does (the storage set of ub_storage_set_running and write_gate.h's lists), with
 * the test's tool in place of the embedded one. */
int ub_engage_test_open_running(const uint8_t *tool, uint32_t tool_size);
void ub_engage_bus_close(void);
#endif
#endif
