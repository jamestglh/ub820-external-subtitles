/* The CONFIG domain owner (platform/supervisor/config.c) against the domain owner model of
 * its freeze, compose and settlement handler driven as the store drives them
 * (freeze when a flush starts, compose after run 1 read the stick, DOMAIN_SETTLED by the target
 * write or the fence), with engage's loop and the SYSTEM owner faked
 * (tests/platform/supervisor/engage_fakes.h). Cases C1, O3, O4, O4b, O4c, O5 (fence semantics),
 * O6, O9, O10, O11 and the compose limits. The fence's own timing against the real store is the
 * store's (store_core_test); here a mark-0 settlement is delivered as the store emits it. */
#define _GNU_SOURCE
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#define FX_REAL_CONFIG 1
#include "tests/platform/supervisor/engage_fakes.h"
#include "platform/supervisor/config.c"

static int region = 1, netflix = 2, armed, brightness = 100;
static const char *const bd_names[] = {UB_SYS_VALUES_BD_REGION(UB_SYS_VALUE_NAME) 0};
static const char *const nf_names[] = {UB_SYS_VALUES_NETFLIX_KEY(UB_SYS_VALUE_NAME) 0};
static const struct ub_option region_options[] = {{"bd_region", 0, 5, &region, bd_names, UB_SYS_O_BD_REGION}, {0, 0, 0, 0, 0, 0}};
static const struct ub_option remote_options[] = {{"netflix_key", 0, 2, &netflix, nf_names, UB_SYS_O_NETFLIX_KEY}, {0, 0, 0, 0, 0, 0}};
static const struct ub_option misc_options[] = {{"auto_on_armed", 0, 1, &armed, 0, 0}, {"brightness", 0, 100, &brightness, 0, 0}, {0, 0, 0, 0, 0, 0}};
static struct ub_module region_m = {"region", "", 1, region_options, 0, 0, 0, 0, 0, 0, 0, 0};
static struct ub_module remote_m = {"remote", "", 1, remote_options, 0, 0, 0, 0, 0, 0, 0, 0};
static struct ub_module misc_m = {"misc", "", 1, misc_options, 0, 0, 0, 0, 0, 0, 0, 0};
struct ub_module *const ub_modules[] = {&region_m, &remote_m, &misc_m, 0};
static char logged[4096];
void ub_log(const char *module, int level, const char *format, ...) {
 va_list ap; size_t n = strlen(logged); (void)module; (void)level;
 va_start(ap, format); vsnprintf(logged + n, sizeof logged - n, format, ap); va_end(ap);
 n = strlen(logged); if (n + 1 < sizeof logged) { logged[n] = '\n'; logged[n + 1] = 0; }
}
static unsigned long long now_v = 1000;
unsigned long long ub_now_ms(void) { return now_v; }

static char dir[64];
static void file(const char *name, const char *text) {
 char path[128]; FILE *f;
 snprintf(path, sizeof path, "%s/%s", dir, name);
 if (!text) { unlink(path); return; }
 f = fopen(path, "w"); assert(f); fputs(text, f); fclose(f);
}
static void settle(uint32_t mark, int saved, int reason, uint32_t gen) {
 struct ub_store_event ev;
 memset(&ev, 0, sizeof ev);
 ev.kind = UB_STORE_EV_DOMAIN_SETTLED; ev.domain = UB_STORE_D_CONFIG;
 ev.u.settled.mark = mark; ev.u.settled.saved = saved; ev.u.settled.reason = reason; ev.u.settled.media_gen = gen;
 fx.in_store_event = 1; ub_config_test_event(&ev); fx.in_store_event = 0;
}
static char out[UB_CONFIG_FILE_MAX + 1];
static int compose(uint32_t mark, const char *base, int source, uint32_t *n) {
 const struct ub_store_domain *d = ub_config_test_domain();
 int rc = d->compose(d->user, mark, (const uint8_t *)base, base ? (uint32_t)strlen(base) : 0, source, (uint8_t *)out, UB_CONFIG_FILE_MAX, n);
 if (rc >= 0) out[*n] = 0;
 return rc;
}
static uint32_t freeze(void) { const struct ub_store_domain *d = ub_config_test_domain(); return d->freeze(d->user); }
/* the start-up read from UB_TEST_CONFIG_DIR: config.c's store-less path (the store's is engage_loop_test.c) */
static void load(void) { fx.no_store = 1; ub_config_load(); fx.no_store = 0; }
static struct ub_config_settled st(const struct ub_option *o) { struct ub_config_settled s; ub_config_settled(o, &s); return s; }

/* M9: the start-up read with the store (faked): engage's wait hands over, per script, the
 * start-up job's JOB_DONE and the CONFIG views on the generations the case names */
static const char M9_MODULES[] = "[region]\nbd_region=C\n[remote]\nnetflix_key=helper\n", M9_MENU_A[] = "[region]\nbd_region=A\n", M9_MENU_B[] = "[region]\nbd_region=B\n";
static int script, script_step;
static void m9_put(const char *path, const char *text) { FILE *f = fopen(path, "w"); assert(f); fputs(text, f); fclose(f); }
static void m9_view(uint32_t gen, const char *text) {
 struct ub_store_event ev;
 memset(&ev, 0, sizeof ev);
 ev.kind = UB_STORE_EV_DOMAIN_VIEWED; ev.domain = UB_STORE_D_CONFIG; ev.source = text ? UB_STORE_SRC_TARGET : UB_STORE_SRC_ABSENT;
 ev.u.view.media_gen = gen; ev.u.view.bytes = (const uint8_t *)text; ev.u.view.n = text ? (uint32_t)strlen(text) : 0;
 fx.in_store_event = 1; ub_config_test_event(&ev); fx.in_store_event = 0;
}
static void m9_start_done(uint32_t gen) {
 static const uint8_t cls[2] = {UB_UFS_DONE, UB_UFS_ABSENT};
 struct ub_store_result r = fx_result(UB_STORE_C_DURABLE, 0, gen, cls, 2, 0, 0);
 m9_put(START_RAM_MODULES, M9_MODULES);
 fx_event(fx_last(), UB_STORE_EV_JOB_DONE, &r);
}
static void m9_idle(unsigned ms) {
 now_v += ms; script_step++;
 if (script == 1 && script_step == 1) { m9_start_done(4); m9_view(4, M9_MENU_A); }
 if (script == 2 && script_step == 1) { m9_start_done(4); m9_view(4, M9_MENU_A); fx.status.media_gen = 5; m9_view(0, 0); }   /* a swap: the stale notice */
 if (script == 2 && script_step == 2) m9_view(5, M9_MENU_B);                                                                   /* the new stick's view */
 if (script == 3 && script_step == 1) { m9_start_done(4); m9_view(4, M9_MENU_A); fx.status.media_gen = 5; }                     /* swapped after the handover */
}
static void m9_load(int which) {
 fx_reset(); fx.status.media_gen = 4; fx.status.media_state = UB_STORE_M_VERIFIED; fx.idle = m9_idle;
 script = which; script_step = 0; region = UB_SYS_BD_STOCK; netflix = UB_SYS_NETFLIX_STOCK; logged[0] = 0;
 ub_config_load();
 fx.idle = 0;
}

int main(void) {
 unsigned cases = 0;
 uint32_t n, m1, m2;
 struct ub_config_settled s;
 snprintf(dir, sizeof dir, "/tmp/ub820-config-domain-XXXXXX"); assert(mkdtemp(dir));
 setenv("UB_TEST_CONFIG_DIR", dir, 1);
 /* C1: the start-up files: modules.cfg, then the menu choices (which win) */
 file("modules.cfg", "[region]\nbd_region=C\n[remote]\nnetflix_key=netflix\n");
 file("ub820_menu.cfg", "# Written by the UB820 Helper menu\n\n[region]\nbd_region=A\n[other]\nkeep=1\n");
 load();
 assert(region == UB_SYS_BD_A && netflix == UB_SYS_NETFLIX_STOCK && ub_menu_known_at_start() && (fx.flags & UB_SYS_F_MENU_KNOWN)); cases++;
 /* the domain: a declared key's stage applies at once and arms the store; no settlement yet */
 assert(ub_config_stage(&region_options[0], UB_SYS_BD_B, UB_STORE_NOW, 7) && region == UB_SYS_BD_B && fx.changed_dom[UB_STORE_D_CONFIG] == 1);
 s = st(&region_options[0]); assert(!s.chg && s.saved == 0xffu); cases++;
 /* O4b: A frozen, B staged before run 1 returns: compose writes A; SAVED settles A, B stays pending */
 m1 = freeze(); assert(m1);
 ub_config_stage(&region_options[0], UB_SYS_BD_C, UB_STORE_NOW, 8);
 assert(compose(m1, "[region]\nbd_region=stock\n[other]\nkeep=2\n", UB_STORE_SRC_TARGET, &n) == 0);
 assert(strstr(out, "bd_region=B\n") && !strstr(out, "bd_region=C") && strstr(out, "keep=2") && !strstr(out, "keep=1"));   /* O10: the stick's own keys */
 settle(m1, UB_STORE_SAVED, 0, 4);
 s = st(&region_options[0]); assert(s.chg == 7 && s.saved == UB_STORE_SAVED && s.media_gen == 4);
 assert(region == UB_SYS_BD_C && ub_ledger_dirty(&ledger, 0)); cases++;
 /* O4: the next job carries B: a new, larger mark */
 m2 = freeze(); assert(m2 > m1);
 assert(compose(m2, "[region]\nbd_region=B\n", UB_STORE_SRC_TARGET, &n) == 0 && strstr(out, "bd_region=C\n"));
 /* O9: not saved while the key was staged again after the freeze: the old change is superseded */
 ub_config_stage(&region_options[0], UB_SYS_BD_ABC, UB_STORE_NOW, 9);
 settle(m2, UB_STORE_NOT_SAVED, UB_STORE_W_NO_MEDIA, 0);
 s = st(&region_options[0]); assert(s.chg == 8 && s.saved == UB_STORE_NOT_SAVED);
 m1 = freeze(); assert(compose(m1, 0, UB_STORE_SRC_ABSENT, &n) == 0 && strstr(out, "bd_region=ABC\n") && strstr(out, "# Written by the UB820 Helper menu"));
 { unsigned k = fx.kicks; settle(m1, UB_STORE_SAVED, 0, 5); assert(fx.kicks > k); }   /* the owners' pass hears it (Classic's STYLE) */
 s = st(&region_options[0]); assert(s.chg == 9 && s.saved == UB_STORE_SAVED && !ub_ledger_dirty(&ledger, 0)); cases++;
 /* O4c / O6: NOT_SAVED with nothing staged since: the same change goes again and SAVED upgrades it */
 ub_config_stage(&remote_options[0], UB_SYS_NETFLIX_HELPER, UB_STORE_NOW, 3);
 m1 = freeze(); assert(compose(m1, "[remote]\nnetflix_key=netflix\n", UB_STORE_SRC_TARGET, &n) == 0 && strstr(out, "netflix_key=helper\n"));
 settle(m1, UB_STORE_NOT_SAVED, UB_STORE_W_IO, 0);
 s = st(&remote_options[0]); assert(s.chg == 3 && s.saved == UB_STORE_NOT_SAVED);
 m2 = freeze(); assert(m2 > m1 && compose(m2, "[remote]\nnetflix_key=netflix\n", UB_STORE_SRC_TARGET, &n) == 0);
 settle(m2, UB_STORE_SAVED, 0, 6);
 s = st(&remote_options[0]); assert(s.chg == 3 && s.saved == UB_STORE_SAVED && s.media_gen == 6);
 /* the first settlement of that change is kept through the retry (the real ledger's latch, ledger.h
  * ub_ledger_report; GREEN's CONFIG half reads it): NOT_SAVED W_IO, while the latest is SAVED */
 {struct ub_config_settled f; ub_config_first_settled(&remote_options[0], &f);
  assert(f.chg == 3 && f.saved == UB_STORE_NOT_SAVED && f.reason == UB_STORE_W_IO && !f.media_gen);}
 /* a newer change replaces the first: its own first settlement */
 ub_config_stage(&remote_options[0], UB_SYS_NETFLIX_HELPER, UB_STORE_NOW, 4);
 m1 = freeze(); assert(compose(m1, "[remote]\nnetflix_key=netflix\n", UB_STORE_SRC_TARGET, &n) == 0);
 settle(m1, UB_STORE_SAVED, 0, 7);
 {struct ub_config_settled f; ub_config_first_settled(&remote_options[0], &f);
  assert(f.chg == 4 && f.saved == UB_STORE_SAVED && f.media_gen == 7);}
 /* a SAVED change is never revised downward */
 settle(0, UB_STORE_APPLIED_ONLY, UB_STORE_W_GATE, 0);
 s = st(&remote_options[0]); assert(s.chg == 4 && s.saved == UB_STORE_SAVED); cases++;
 /* O5: the fence (mark 0) settles every pending change, which stays armed; a later job settles it again */
 ub_config_stage(&misc_options[0], 1, UB_STORE_NOW, 42);
 settle(0, UB_STORE_APPLIED_ONLY, UB_STORE_W_GATE, 0);
 s = st(&misc_options[0]); assert(s.chg == 42 && s.saved == UB_STORE_APPLIED_ONLY && s.reason == UB_STORE_W_GATE && ub_ledger_dirty(&ledger, 2));
 m1 = freeze(); assert(compose(m1, "", UB_STORE_SRC_TARGET, &n) == 0 && strstr(out, "[misc]\nauto_on_armed=1\n"));
 settle(m1, UB_STORE_SAVED, 0, 7);
 s = st(&misc_options[0]); assert(s.chg == 42 && s.saved == UB_STORE_SAVED); cases++;
 /* compose: a new key goes at the end of its own section; the stick already holding exactly this: 1 */
 ub_config_stage(&misc_options[1], 60, UB_STORE_LATER, 0);
 m1 = freeze();
 assert(compose(m1, "[misc]\nauto_on_armed=1\n[remote]\nnetflix_key=helper\n", UB_STORE_SRC_TARGET, &n) == 0);
 assert(!strcmp(out, "[misc]\nauto_on_armed=1\nbrightness=60\n[remote]\nnetflix_key=helper\n"));
 assert(compose(m1, "[misc]\nauto_on_armed=1\nbrightness=60\n", UB_STORE_SRC_TARGET, &n) == 1);
 assert(compose(m1, "[misc]\nauto_on_armed=1\nbrightness=60\n", UB_STORE_SRC_OLD, &n) == 0);   /* only TARGET may skip the write */
 settle(m1, UB_STORE_SAVED, 0, 8); cases++;
 /* a stick file over the parser's limits is never rewritten */
 {static char big[300 * 8]; size_t k = 0;
  for (unsigned i = 0; i < 300; i++) k += (size_t)snprintf(big + k, sizeof big - k, "a%u=1\n", i);
  ub_config_stage(&region_options[0], UB_SYS_BD_A, UB_STORE_NOW, 10); m1 = freeze();
  assert(compose(m1, big, UB_STORE_SRC_TARGET, &n) < 0);
  settle(m1, UB_STORE_NOT_SAVED, UB_STORE_W_COMPOSE, 0);
  s = st(&region_options[0]); assert(s.chg == 10 && s.saved == UB_STORE_NOT_SAVED && s.reason == UB_STORE_W_COMPOSE);} cases++;
 /* STORE_GET: the value in effect, as the file spells it */
 {const struct ub_store_domain *d = ub_config_test_domain(); uint8_t v[32]; int k = d->lookup(d->user, (const uint8_t *)"region.bd_region", 16, 1, v, sizeof v);
  assert(k == 1 && v[0] == 'A'); assert(d->lookup(d->user, (const uint8_t *)"region.nope", 11, 1, v, sizeof v) < 0);} cases++;
 /* O11: a stage inside a store event is a defect (6.5 M6) and is logged */
 fx.in_store_event = 1; ub_config_stage(&region_options[0], UB_SYS_BD_B, UB_STORE_NOW, 11); fx.in_store_event = 0;
 assert(strstr(logged, "defect: a choice staged inside a store event")); cases++;
 /* C1: an unreadable (over the limits) menu file: MENU_KNOWN 0, nothing of it applied */
 {static char big[300 * 8]; size_t k = 0;
  k += (size_t)snprintf(big + k, sizeof big - k, "[region]\nbd_region=C\n");
  for (unsigned i = 0; i < 300; i++) k += (size_t)snprintf(big + k, sizeof big - k, "a%u=1\n", i);
  file("ub820_menu.cfg", big); region = UB_SYS_BD_STOCK; load();
  assert(!ub_menu_known_at_start() && !(fx.flags & UB_SYS_F_MENU_KNOWN) && region == UB_SYS_BD_C /* modules.cfg */);
  file("ub820_menu.cfg", 0); load(); assert(ub_menu_known_at_start());} cases++;
 /* M9: all three read on the current generation: applied (the menu wins) */
 mkdir("/tmp/.ub820", 0700); mkdir("/tmp/.ub820/store", 0700); mkdir(UB_STORE_JOB_DIR, 0700);
 m9_load(1);
 assert(fx.job_count == 1 && region == UB_SYS_BD_A && netflix == UB_SYS_NETFLIX_HELPER && ub_menu_known_at_start() && (fx.flags & UB_SYS_F_MENU_KNOWN)); cases++;
 /* M9: the view goes stale (a swap) before the modules start: the new stick's view is waited for and
  * used; the start-up read of the old stick is unknown, never applied */
 m9_load(2);
 assert(script_step == 2 && region == UB_SYS_BD_B && netflix == UB_SYS_NETFLIX_STOCK && ub_menu_known_at_start());
 assert(strstr(logged, "modules.cfg and disc_style.cfg were read from another USB attachment")); cases++;
 /* M9: the attachment changed after both handovers, before the modules start: nothing of it is
  * applied and the menu is not known (the CPU marker's gate) */
 m9_load(3);
 assert(region == UB_SYS_BD_STOCK && netflix == UB_SYS_NETFLIX_STOCK && !ub_menu_known_at_start() && !(fx.flags & UB_SYS_F_MENU_KNOWN));
 assert(strstr(logged, "ub820_menu.cfg was read from another USB attachment")); cases++;
 /* minor: compose never writes a file the next start would ignore: a base at the parser's
  * line limit that would grow by the batch's new key is not rewritten (W_COMPOSE) */
 {static char base[UB_CONFIG_LINES * 8 + 16]; size_t k = 0;
  k += (size_t)snprintf(base + k, sizeof base - k, "[misc]\nbrightness=10\n");
  for (unsigned i = 0; i < UB_CONFIG_LINES - 3; i++) k += (size_t)snprintf(base + k, sizeof base - k, "a%u=1\n", i);   /* 255 lines */
  ub_config_stage(&misc_options[0], 1, UB_STORE_NOW, 50); m1 = freeze();
  assert(compose(m1, base, UB_STORE_SRC_TARGET, &n) == 0);                       /* + the batch's key: 256 lines, read whole */
  k += (size_t)snprintf(base + k, sizeof base - k, "z=1\n");
  assert(compose(m1, base, UB_STORE_SRC_TARGET, &n) < 0);                        /* 257: not written */
  settle(m1, UB_STORE_NOT_SAVED, UB_STORE_W_COMPOSE, 0);} cases++;
 /* B3: one grammar. A malformed header ends the section for the writer as for the
  * reader: the key after it is not the batch's, the batch's key goes into the valid section, and the
  * file reads back with the frozen value */
 ub_config_stage(&misc_options[0], 1, UB_STORE_NOW, 51); m1 = freeze();
 assert(compose(m1, "[misc]\n[broken\nauto_on_armed=0\n", UB_STORE_SRC_TARGET, &n) == 0);
 assert(!strcmp(out, "[misc]\nauto_on_armed=1\n[broken\nauto_on_armed=0\n"));
 /* M6: a hand-edited file is never refused for its last line. A last line the reader
  * takes whole only without its newline (255 bytes) stays exactly as it was when the key is replaced
  * in place, and stays last (after what has to be added) when it is a comment */
 {static char base[64 + 300], last[300]; size_t k = (size_t)snprintf(base, sizeof base, "[misc]\nauto_on_armed=0\n");
  memset(last, 'x', 255); last[0] = '#'; last[255] = 0; snprintf(base + k, sizeof base - k, "%s", last);
  assert(compose(m1, base, UB_STORE_SRC_TARGET, &n) == 0 && n == strlen(base) && !strncmp(out, "[misc]\nauto_on_armed=1\n#", 24) && out[n - 1] == 'x');
  snprintf(base, sizeof base, "[misc]\n%s", last);                                   /* the key added before it */
  assert(compose(m1, base, UB_STORE_SRC_TARGET, &n) == 0 && !strncmp(out, "[misc]\nauto_on_armed=1\n#", 24) && out[n - 1] == 'x');
  snprintf(base, sizeof base, "[other]\n%s", last);                                  /* a new section, the comment last */
  assert(compose(m1, base, UB_STORE_SRC_TARGET, &n) == 0 && strstr(out, "[misc]\nauto_on_armed=1\n#") && out[n - 1] == 'x');
  snprintf(base, sizeof base, "[misc]\nauto_on_armed=0\n#short");                   /* a shorter one: kept as it was */
  assert(compose(m1, base, UB_STORE_SRC_TARGET, &n) == 0 && !strcmp(out, "[misc]\nauto_on_armed=1\n#short"));}
 /* M6: repeated sections at the line limit: the key is replaced where it is, nothing added */
 {static char base[UB_CONFIG_LINES * 8 + 32]; size_t k = 0; unsigned lines = 0;
  k += (size_t)snprintf(base + k, sizeof base - k, "[misc]\nbrightness=10\n[x]\n"); lines = 3;
  while (lines < UB_CONFIG_LINES - 2) { k += (size_t)snprintf(base + k, sizeof base - k, "a%u=1\n", lines); lines++; }
  k += (size_t)snprintf(base + k, sizeof base - k, "[misc]\nauto_on_armed=0\n");          /* 256 lines */
  assert(compose(m1, base, UB_STORE_SRC_TARGET, &n) == 0 && n == k && strstr(out, "[misc]\nauto_on_armed=1\n"));
  /* an invalid assignment after the valid one: replaced too, the file reads back */
  assert(compose(m1, "[misc]\nauto_on_armed=1\nauto_on_armed=bogus\n", UB_STORE_SRC_TARGET, &n) == 0 && !strcmp(out, "[misc]\nauto_on_armed=1\nauto_on_armed=1\n"));}
 settle(m1, UB_STORE_SAVED, 0, 9); cases++;
 /* B1 (F.3): a compare-and-set stage is written only where the stick's own value is the expected one;
  * elsewhere the stick keeps its value and the change settles NOT_SAVED, never SAVED */
 ub_config_stage_cas(&misc_options[0], 1, 0, UB_STORE_NOW, 60); m1 = freeze();
 assert(compose(m1, "[misc]\nbrightness=5\n", UB_STORE_SRC_TARGET, &n) == 0 && strstr(out, "auto_on_armed=1\n"));   /* absent: 0 */
 assert(compose(m1, "[misc]\nauto_on_armed=1\n", UB_STORE_SRC_TARGET, &n) == 1 && !strcmp(out, "[misc]\nauto_on_armed=1\n"));   /* another breaker: kept */
 settle(m1, UB_STORE_SAVED, 0, 10);
 s = st(&misc_options[0]); assert(s.chg == 60 && s.saved == UB_STORE_NOT_SAVED && s.reason == UB_STORE_W_COMPOSE && !s.current && !ub_ledger_dirty(&ledger, 2));
 ub_config_stage_cas(&misc_options[0], 0, 1, UB_STORE_NOW, 61); m1 = freeze();   /* the clear of this run's token */
 assert(compose(m1, "[misc]\nauto_on_armed=1\n", UB_STORE_SRC_TARGET, &n) == 0 && !strcmp(out, "[misc]\nauto_on_armed=0\n"));
 settle(m1, UB_STORE_SAVED, 0, 11); s = st(&misc_options[0]); assert(s.chg == 61 && s.saved == UB_STORE_SAVED); cases++;
 /* F.5: a file with a NUL is never rewritten (the writer could not keep the rest of its line); an
  * edited line keeps its inline comment */
 ub_config_stage(&misc_options[0], 1, UB_STORE_NOW, 62); m1 = freeze();
 {static const char nul[] = "[misc]\nauto_on_armed=0\n# a\0b\n[other]\nkeep=1\n";   /* the key before the NUL, the user's lines after it */
  const struct ub_store_domain *d = ub_config_test_domain();
  assert(d->compose(d->user, m1, (const uint8_t *)nul, sizeof nul - 1, UB_STORE_SRC_TARGET, (uint8_t *)out, UB_CONFIG_FILE_MAX, &n) < 0);}
 assert(compose(m1, "[misc]\nauto_on_armed=0   # set by me\n", UB_STORE_SRC_TARGET, &n) == 0 && !strcmp(out, "[misc]\nauto_on_armed=1 # set by me\n"));
 /* F.6: a comment with a lone CR is one line to the reader (lines end at LF): kept whole, CR and all;
  * a CRLF line keeps its CR */
 assert(compose(m1, "[misc]\nauto_on_armed=0 # first\rsecond\n[other]\nkeep=1\n", UB_STORE_SRC_TARGET, &n) == 0 &&
        !strcmp(out, "[misc]\nauto_on_armed=1 # first\rsecond\n[other]\nkeep=1\n"));
 assert(compose(m1, "[misc]\r\nauto_on_armed=0 # note\r\n", UB_STORE_SRC_TARGET, &n) == 0 && !strcmp(out, "[misc]\r\nauto_on_armed=1 # note\r\n"));
 settle(m1, UB_STORE_SAVED, 0, 12); cases++;
 /* the CPU arm withdrawn with no write (M6). B's modules.cfg holds a breaker written by
  * hand, B's menu file no key: the arm (compare-and-set on 0) writes the token there and settles
  * UNKNOWN, so the ledger puts it back to pend (M4); ub_config_unstage drops it. The next flush (another
  * key) keeps B's token, and B's two files read again keep the breaker (a clear staged instead would
  * have written auto_on_armed=0 into the menu file, which is read last and wins) */
 {static char menu_b[256];
  file("modules.cfg", "[misc]\nauto_on_armed=1\n");
  ub_config_stage_cas(&misc_options[0], 1, 0, UB_STORE_NOW, 63); m1 = freeze();
  assert(compose(m1, "[misc]\nbrightness=5\n", UB_STORE_SRC_TARGET, &n) == 0 && !strcmp(out, "[misc]\nbrightness=5\nauto_on_armed=1\n"));
  assert(n < sizeof menu_b); memcpy(menu_b, out, n + 1);
  settle(m1, UB_STORE_UNKNOWN, 0, 0); assert(ub_ledger_dirty(&ledger, 2));
  ub_config_unstage(&misc_options[0]); assert(!ub_ledger_dirty(&ledger, 2));
  s = st(&misc_options[0]); assert(s.chg == 63 && s.saved == UB_STORE_UNKNOWN);
  ub_config_stage(&misc_options[1], 40, UB_STORE_NOW, 64); m1 = freeze();
  assert(!ub_ledger_in_batch(&ledger, 2));
  assert(compose(m1, menu_b, UB_STORE_SRC_TARGET, &n) == 0 && !strcmp(out, "[misc]\nbrightness=40\nauto_on_armed=1\n"));
  settle(m1, UB_STORE_SAVED, 0, 13);
  file("ub820_menu.cfg", out); armed = 0; load(); assert(armed == 1);
  file("ub820_menu.cfg", 0);}
 /* M6 on a change already frozen again: its settlement still reports it once, but a failed one does
  * not put it back, so no later flush writes it; a new stage afterwards is an ordinary change */
 ub_config_stage_cas(&misc_options[0], 1, 0, UB_STORE_NOW, 65); m1 = freeze();
 ub_config_unstage(&misc_options[0]);
 settle(m1, UB_STORE_NOT_SAVED, UB_STORE_W_IO, 0);
 s = st(&misc_options[0]); assert(s.chg == 65 && s.saved == UB_STORE_NOT_SAVED && !ub_ledger_dirty(&ledger, 2));
 ub_config_stage(&misc_options[0], 1, UB_STORE_NOW, 66); m1 = freeze(); assert(ub_ledger_in_batch(&ledger, 2));
 settle(m1, UB_STORE_NOT_SAVED, UB_STORE_W_IO, 0); assert(ub_ledger_dirty(&ledger, 2)); cases++;
 /* F.7: a batch with nothing to write (the arm withdrawn while the store had no stick, so the store's
  * flush finds no unit; or every compare-and-set missed) leaves the stick as it is: an empty target
  * gets no header and is not replaced (its .old would be dropped), any other base comes back byte for byte */
 m1 = freeze(); settle(m1, UB_STORE_SAVED, 0, 14);                                   /* the requeued 66 written */
 ub_config_stage_cas(&misc_options[0], 1, 0, UB_STORE_NOW, 67);
 settle(0, UB_STORE_NOT_SAVED, UB_STORE_W_NO_MEDIA, 0);                              /* the fence: no stick */
 ub_config_unstage(&misc_options[0]); m1 = freeze(); assert(!ub_ledger_in_batch(&ledger, 2));
 assert(compose(m1, "", UB_STORE_SRC_TARGET, &n) == 1 && n == 0);                   /* empty target: not written */
 assert(compose(m1, "[misc]\nbrightness=40\n", UB_STORE_SRC_TARGET, &n) == 1 && !strcmp(out, "[misc]\nbrightness=40\n"));
 assert(compose(m1, "[misc]\nbrightness=40\n", UB_STORE_SRC_OLD, &n) == 0 && !strcmp(out, "[misc]\nbrightness=40\n"));
 assert(compose(m1, 0, UB_STORE_SRC_ABSENT, &n) == 0 && n == 0);
 settle(m1, UB_STORE_SAVED, 0, 15);
 s = st(&misc_options[0]); assert(s.chg == 67 && s.saved == UB_STORE_NOT_SAVED);
 ub_config_stage_cas(&misc_options[0], 0, 1, UB_STORE_NOW, 68); m1 = freeze();       /* a clear whose CAS misses */
 assert(compose(m1, "", UB_STORE_SRC_TARGET, &n) == 1 && n == 0);
 settle(m1, UB_STORE_SAVED, 0, 16);
 s = st(&misc_options[0]); assert(s.chg == 68 && s.saved == UB_STORE_NOT_SAVED && s.reason == UB_STORE_W_COMPOSE); cases++;
 /* the settlement's log line: "saved" only for SAVED, a reason only when there is one */
 logged[0] = 0;
 ub_config_stage(&misc_options[1], 41, UB_STORE_NOW, 69); m1 = freeze();
 settle(m1, UB_STORE_SAVED, 0, 17);
 assert(strstr(logged, "menu choices saved\n") && !strstr(logged, "(none)"));
 ub_config_stage(&misc_options[1], 42, UB_STORE_NOW, 70); m1 = freeze();
 settle(m1, UB_STORE_NOT_SAVED, UB_STORE_W_IO, 0);
 assert(strstr(logged, "menu choices not saved (USB read or write error)\n"));
 settle(0, UB_STORE_UNKNOWN, UB_STORE_W_CONTINUITY, 0);
 assert(strstr(logged, "menu choices may not be saved (USB stick continuity lost"));
 m1 = freeze(); settle(m1, UB_STORE_SAVED, 0, 18); cases++;
 file("modules.cfg", 0); rmdir(dir);
 printf("config_domain_test passed (%u cases)\n", cases);
 return 0;
}
