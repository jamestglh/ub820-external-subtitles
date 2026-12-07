/* The GTK loop adapter (platform/ui/ui_loop.c) against a GDK 1.2 model that is level-triggered
 * like the stock one (OL5): a registered watch whose descriptor is ready fires on
 * every loop iteration. The cases: AD1, AD2, AD3, AD5, AD6, plus the re-entered timer. */
#include <assert.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "platform/ui/ui_loop.h"

#include "tests/hosts/dispsrv/gdk_model.h"

/* ---- test sources: a pipe each; dispatch may run a nested loop before it reads ---- */
struct src { int rd, wr, listed; uint32_t gen; int dispatches, ticks, nested, read_on_dispatch; struct src *poke; };
static unsigned s_watch(const void *o, struct ub_bus_watch *out, unsigned cap) {
 const struct src *s = o; if (!s->listed || !cap) return 0;
 out[0].fd = s->rd; out[0].events = POLLIN; out[0].reserved = 0; return 1;
}
static uint32_t s_gen(const void *o) { return ((const struct src *)o)->gen; }
static int nested_fired;
static struct ub_ui_loop loop;
static struct src *sync_other, *sync_add, *sync_swap, *unlist_quiet, *reuse_same; static int sync_before, sync_deferred, add_deferred;
static void s_dispatch(void *o, int fd, short rev) {
 struct src *s = o; char c; int k;
 assert(fd == s->rd && (rev & POLLIN));
 s->dispatches++;
 if (s->nested) { s->nested--; if (s->poke) { char one = 1; assert(write(s->poke->wr, &one, 1) == 1); s->poke = 0; } for (k = 0; k < 5; k++) nested_fired += iterate(); }   /* a nested GTK loop, descriptor unread */
 if (sync_other) { sync_other->listed = 0; sync_other->gen++; sync_before = removes[sync_other->rd]; ub_ui_loop_sync(&loop); sync_deferred = removes[sync_other->rd] == sync_before; sync_other = 0; }
 if (reuse_same) {   /* closed and the same number reused by a new pipe; watch_gen moves */
  int p[2]; struct src *x = reuse_same; assert(!pipe(p)); assert(dup2(p[0], x->rd) == x->rd); close(p[0]); close(x->wr); x->wr = p[1]; x->gen++; reuse_same = 0;
 }
 if (unlist_quiet) { unlist_quiet->listed = 0; unlist_quiet->gen++; unlist_quiet = 0; }   /* watch_gen moves, no ub_ui_loop_sync */
 if (sync_swap) { int p[2]; assert(!pipe(p)); sync_swap->rd = p[0]; sync_swap->wr = p[1]; sync_swap->gen++; ub_ui_loop_sync(&loop); sync_swap = 0; }
 if (sync_add) { int before = adds[sync_add->rd]; sync_add->listed = 1; sync_add->gen++; ub_ui_loop_sync(&loop); add_deferred = adds[sync_add->rd] == before; sync_add = 0; }
 if (s->read_on_dispatch) { ssize_t r = read(s->rd, &c, 1); (void)r; }
}
static void s_tick(void *o) { ((struct src *)o)->ticks++; }
static int host_ticks;
static void host_tick(void *h) { (void)h; host_ticks++; }
/* a stop from inside the timer's own call (apl_setting's shutdown from a tick or
 * a nested loop under it) */
static struct ub_ui_loop loop2;
static int host2_ticks, stopper_ticks;
static void stopper_tick(void *o) { (void)o; stopper_ticks++; ub_ui_loop_stop(&loop2); }
static void host2_tick(void *h) { (void)h; host2_ticks++; }
static struct ub_ui_loop loop3;
static int host3_ticks, stopper3_ticks;
static void stopper3_tick(void *o) { (void)o; stopper3_ticks++; ub_ui_loop_stop(&loop3); }
static void host3_tick(void *h) { (void)h; host3_ticks++; }
static int (*timer3_fn)(void *); static void *timer3_data;
static void nested_timer_dispatch(void *o, int fd, short rev) { char ch; (void)fd; (void)rev; if (read(((struct src *)o)->rd, &ch, 1) != 1) {} assert(timer3_fn(timer3_data) == 1); }
static void mk(struct src *s) { int p[2]; assert(!pipe(p)); memset(s, 0, sizeof *s); s->rd = p[0]; s->wr = p[1]; s->listed = 1; s->gen = 1; s->read_on_dispatch = 1; }
static void ready(struct src *s) { char c = 1; assert(write(s->wr, &c, 1) == 1); }

int main(void) {
 struct src a, b;
 struct ub_ui_source sa, sb;
 mk(&a); mk(&b);
 sa.obj = &a; sa.watch = s_watch; sa.watch_gen = s_gen; sa.dispatch = s_dispatch; sa.tick = s_tick;
 sb = sa; sb.obj = &b;

 /* AD6 start idempotent: one adapter, one timer */
 assert(ub_ui_loop_start(&loop, host_tick, 0) == 0 && ub_ui_loop_start(&loop, host_tick, 0) == 0 && timers == 1);
 assert(ub_ui_loop_add(&loop, &sa) == 0 && ub_ui_loop_add(&loop, &sb) == 0);
 assert(installed(a.rd) == 1 && installed(b.rd) == 1);                 /* registered at once */

 /* a ready descriptor is served once per readiness */
 ready(&a); assert(iterate() == 1 && a.dispatches == 1 && iterate() == 0);

 /* AD1 watch_gen change: only that source is looked at again; an unchanged watch is not churned */
 { int ra = removes[a.rd], aa = adds[a.rd], ab = adds[b.rd], rb = removes[b.rd];
   a.gen++; ub_ui_loop_sync(&loop);
   assert(installed(a.rd) == 1 && adds[a.rd] == aa && removes[a.rd] == ra && adds[b.rd] == ab && removes[b.rd] == rb); }
 /* AD5 a source masks its descriptor (the key socket during a transition): removed at once on sync */
 a.listed = 0; a.gen++; ub_ui_loop_sync(&loop); assert(installed(a.rd) == 0);
 ready(&a); assert(iterate() == 0);                                      /* masked: never fires, no spin */
 a.listed = 1; a.gen++; ub_ui_loop_sync(&loop); assert(installed(a.rd) == 1);
 assert(iterate() == 1 && a.dispatches == 2);                            /* the queued record, served after unmasking */

 /* AD2 a nested GTK loop inside a handler while the handler's own and another descriptor are ready
  * and unread: the re-entered callbacks remove their watches (no spin), the outer call serves them */
 { int rem_a = removes[a.rd], rem_b = removes[b.rd], db = b.dispatches;
   ready(&a); a.poke = &b; a.nested = 1; a.read_on_dispatch = 0; nested_fired = 0;   /* b becomes ready inside the nested loop */
   assert(iterate() == 1);
   assert(nested_fired == 2);                                            /* one re-entered callback each, then silence */
   assert(removes[a.rd] == rem_a + 1 && removes[b.rd] == rem_b + 1);      /* removed before returning */
   assert(a.dispatches == 4 && b.dispatches == db + 1);                  /* outer: a again (pending), b served */
   assert(installed(a.rd) == 1 && installed(b.rd) == 1);                 /* re-added by the outer call */
   a.read_on_dispatch = 1; { char c; assert(read(a.rd, &c, 1) == 1); } }

 /* AD5 sync called during a dispatch: a removal (a masked descriptor) happens at once, an
  * addition waits for the outer call */
 ready(&a); sync_other = &b;
 assert(iterate() == 1 && !sync_deferred && removes[b.rd] == sync_before + 1 && installed(b.rd) == 0);
 { int before = adds[b.rd]; ready(&a); sync_add = &b;
   assert(iterate() == 1 && add_deferred && adds[b.rd] == before + 1 && installed(b.rd) == 1); }

 /* a descriptor seen ready by a re-entered callback is replayed only while its source still
  * lists it: withdrawn, or replaced by another descriptor, before the outer call, never served */
 { int db = b.dispatches; char c;
   /* a stays unread through its dispatch (its own re-entered callback makes it pending too) */
   a.read_on_dispatch = 0;
   ready(&a); a.poke = &b; a.nested = 1; nested_fired = 0; sync_other = &b;     /* b pending, then withdrawn */
   assert(iterate() == 1 && nested_fired == 2 && b.dispatches == db && installed(b.rd) == 0);
   assert(read(a.rd, &c, 1) == 1 && read(b.rd, &c, 1) == 1);
   b.listed = 1; b.gen++; ub_ui_loop_sync(&loop); assert(installed(b.rd) == 1);
   { int old = b.rd; b.read_on_dispatch = 0;
     ready(&a); a.poke = &b; a.nested = 1; nested_fired = 0; sync_swap = &b;
     assert(iterate() == 1 && nested_fired == 2 && b.dispatches == db);   /* the old pipe's readiness is not the new one's */
     assert(installed(old) == 0 && installed(b.rd) == 1);
     assert(read(a.rd, &c, 1) == 1 && read(old, &c, 1) == 1); close(old);
     a.read_on_dispatch = 1; b.read_on_dispatch = 1; }
   /* CLASS-5: withdrawn by its watch_gen alone (no sync call) inside the nested loop's handler:
    * the pending readiness is dropped at replay */
   a.read_on_dispatch = 0;
   ready(&a); a.poke = &b; a.nested = 1; nested_fired = 0; unlist_quiet = &b;
   assert(iterate() == 1 && nested_fired == 2 && b.dispatches == db && installed(b.rd) == 0);
   assert(read(a.rd, &c, 1) == 1 && read(b.rd, &c, 1) == 1);
   a.read_on_dispatch = 1; b.listed = 1; b.gen++; ub_ui_loop_sync(&loop); assert(installed(b.rd) == 1);
   /* the descriptor closed and its number reused (same fd, same events) with watch_gen
    * moved: the old readiness is not the new descriptor's */
   ready(&a); a.poke = &b; a.nested = 1; nested_fired = 0; a.read_on_dispatch = 0; b.read_on_dispatch = 0; reuse_same = &b;
   { int same = b.rd; assert(iterate() == 1 && nested_fired == 2 && b.dispatches == db && b.rd == same && installed(b.rd) == 1); }
   assert(read(a.rd, &c, 1) == 1); a.read_on_dispatch = 1; b.read_on_dispatch = 1;
   /* a still-watched pending descriptor is served once, after the nested loop */
   ready(&a); a.poke = &b; a.nested = 1; nested_fired = 0; a.read_on_dispatch = 0;
   assert(iterate() == 1 && b.dispatches == db + 1 && installed(b.rd) == 1);
   assert(read(a.rd, &c, 1) == 1); a.read_on_dispatch = 1; }

 /* timer: ticks every source and then the host; a timer fired inside a nested loop is pending */
 assert(timer_fn(timer_data) == 1 && a.ticks == 1 && b.ticks == 1 && host_ticks == 1);

 /* AD3 stop: inputs removed, the timer ends at its next firing touching nothing */
 ub_ui_loop_stop(&loop);
 assert(installed(a.rd) == 0 && installed(b.rd) == 0);
 assert(timer_fn(timer_data) == 0 && a.ticks == 1 && b.ticks == 1 && host_ticks == 1);
 assert(ub_ui_loop_start(&loop, host_tick, 0) == -1);

 /* B1: stopped inside the timer's own call: nothing after the stop runs and that very call returns
  * FALSE (GLib 1.2 removes the timer as it returns; the adapter never removes it under its dispatch) */
 { struct src c, d; struct ub_ui_source sc, sd; int (*fn)(void *); void *arg;
   mk(&c); mk(&d);
   sc.obj = &c; sc.watch = s_watch; sc.watch_gen = s_gen; sc.dispatch = s_dispatch; sc.tick = stopper_tick;
   sd = sc; sd.obj = &d; sd.tick = s_tick;
   assert(ub_ui_loop_start(&loop2, host2_tick, 0) == 0);
   fn = timer_fn; arg = timer_data;
   assert(ub_ui_loop_add(&loop2, &sc) == 0 && ub_ui_loop_add(&loop2, &sd) == 0);
   assert(fn(arg) == 0 && stopper_ticks == 1 && d.ticks == 0 && host2_ticks == 0);
   assert(installed(c.rd) == 0 && installed(d.rd) == 0);
   assert(fn(arg) == 0 && stopper_ticks == 1); }
 /* a timer that fired during a dispatch is replayed by finish(); a stop in its
  * first tick ends the replay too */
 { struct src e, f; struct ub_ui_source se, sf;
   mk(&e); mk(&f);
   se.obj = &e; se.watch = s_watch; se.watch_gen = s_gen; se.dispatch = nested_timer_dispatch; se.tick = stopper3_tick;
   sf = se; sf.obj = &f; sf.dispatch = s_dispatch; sf.tick = s_tick;
   assert(ub_ui_loop_start(&loop3, host3_tick, 0) == 0);
   timer3_fn = timer_fn; timer3_data = timer_data;
   assert(ub_ui_loop_add(&loop3, &se) == 0 && ub_ui_loop_add(&loop3, &sf) == 0);
   ready(&e); iterate();
   assert(stopper3_ticks == 1 && f.ticks == 0 && host3_ticks == 0 && timer3_fn(timer3_data) == 0); }
 printf("ui_loop_test passed (AD1-AD3, AD5, AD6: level-triggered model, nested loops without spin)\n");
 return 0;
}
