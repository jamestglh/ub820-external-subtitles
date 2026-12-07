/* The one presenter's host in apl_meda_bdplay with Helper: its DAVEX
 * runtime (davex_rt.h over the window of davex_screen.h and the vsync grid of vsync_grid.h), and the
 * output-profile observer (output_observer.h) with its thread's body. This unit alone includes
 * those stateful headers (build.py refuses a second reader).
 *
 * What the presenter runs on: the window's X calls (the firmware's, davex_x.h; a test's fakes), the monotonic
 * clock, the clock of each source kind (TEXT: the clock thread's snapshot of its binding's playback; PGS: its own
 * estimator), the observer's FrameRate, its log (the PGS log: the presenter's lines start "present:").
 * The sources wake it when they publish. The grid's and the
 * observer's hosts (their logs, clock, memo and FrameRate reader) are bound here, to the engines' facade. */
#define _GNU_SOURCE
#include <unistd.h>
#include "hosts/bdplay/bdplay.h"
#include "hosts/bdplay/present/present.h"
#include "hosts/bdplay/present/present_rt.h"
#include "hosts/bdplay/present/davex_rt.h"
#include "hosts/bdplay/output_observer.h"
#ifndef UB_HOST_TEST
#include "hosts/bdplay/present/davex_x.h"   /* the presenter's X11 / Xdx / UCDD calls */
/* libmoc / librpc, as apl_meda_bdplay 0x150a0 (check_display_capability)
 * reads a monitor attribute: RPC_start(0, 0, &h); _MOC_GetMonitorAttributes
 * (pairs, count, func, file, line); RPC_end(h). Get only; the observer's thread alone calls it. */
extern unsigned _MOC_GetMonitorAttributes(void *,int,const char *,const char *,int);
extern int RPC_start(int,int,void *);
extern int RPC_end(int);
int ub_hrt_moc_get(void *pairs,int count){
 int h=0;unsigned rc;
 if(RPC_start(0,0,&h))return -1;
 rc=_MOC_GetMonitorAttributes(pairs,count,"ub_pgs","pgs_mode.h",0);
 RPC_end(h);
 return rc?-1:0;
}
#endif
static struct ub_drt pres_drt;
static uint64_t pres_now(void){return ub_engines.ms();}
static void pres_sleep(unsigned ms){ub_engines.sleep_ms(ms);}
static int pres_clock(struct ub_clock_snap *io,uint32_t g,uint32_t kind){return kind==UB_SRC_PGS?ub_engines.pgs_clock_snap(io):ub_clock_read_gen(io,g);}
/* the PGS source's commit line: what the presenter's runtime measured of the commit that just landed */
static int pres_pgs_landing(struct ub_pgs_landing *g){
 struct ub_drt_last l;
 ub_drt_last(&pres_drt,&l);
 g->began=l.began;g->written=l.written;g->flushed=l.flushed;g->done=l.done;g->target=l.target;g->plan=l.plan;
 g->wake=l.wake;g->lead_us=l.lead_us;g->cost_ms=l.cost_ms;g->x_errors=__atomic_load_n(&ub_dvx_x_errors,__ATOMIC_RELAXED);
 return 0;
}
/* TEXT's ub_clock_ops.next_vsync (any thread): the first vsync of the presenter's grid after `after` */
int ub_hrt_next_vsync(int64_t after_us,int64_t *mono_us,uint32_t *period_us){
 struct ub_vsg_view g;int k;double v;
 ub_vsg_view(&g);
 if(!g.locked)return -1;
 v=ub_vsg_offset(&g,ub_engines.us_ms(after_us),&k);
 if(v<0)v+=g.period;
 *mono_us=after_us+(int32_t)(v*1000.0);
 *period_us=(uint32_t)(g.period*1000.0+0.5);
 return 0;
}
static void pres_init(const struct ub_dvx_x *x){
 struct ub_drt_host h={x,ub_engines.pgs_log,pres_now,pres_sleep,pres_clock,ub_engines.rate_now};
 const struct ub_pres_rt *rt=ub_drt_init(&pres_drt,&h);

 ub_pres_setup(rt);
 ub_engines.bind_presenter(ub_pres_wake,pres_pgs_landing);
}
/* The output-profile observer (output_observer.h): MOC FrameRate while a subtitle is shown, HdrInfo while TEXT
 * is configured, on this thread of its own (never on a presentation deadline). */
void *ub_hrt_observer_main(void *unused) {
 (void)unused;
 for(;;){
  (void)ub_obs_step(ub_engines.ms(),ub_ctl_subtitle_live(),ub_engines.text_env_on());
  usleep(UB_OBS_RATE_PERIOD_MS*1000u);
 }
 return (void *)0;
}

/* The grid's and the observer's hosts: the engines' clock, logs, FrameRate reader and memo, bound
 * by name. */
static void hrt_bind_hosts(void){
 struct ub_vsg_host g={ub_engines.pgs_log,ub_engines.rate_now};
 struct ub_obs_host o={ub_engines.ms,ub_engines.pgs_log,ub_engines.text_log};
 ub_vsg_bind(&g);ub_obs_bind(&o);
}
/* the observer's snapshot, for the engines' platform (any thread) */
int ub_hrt_obs_read(struct ub_output_snap *out){return ub_obs_read(out);}
#ifndef UB_HOST_TEST
/* bootstrap, once, before ub_pres_start: the presenter's runtime on the firmware's X calls */
void ub_hrt_init_payload(void){pres_init(&ub_dvx_x_firmware);}
/* bootstrap, once, before the observer thread starts: nothing known, the firmware's MOC */
void ub_hrt_observer_reset(void){hrt_bind_hosts();ub_obs_reset(ub_hrt_moc_get);}
#endif
#ifdef UB_HOST_TEST
/* tests: the one presenter on the test's fake X calls, stepped inline by the test (and by ub_pres_wait in
 * the hooks, as its thread would run meanwhile); set up afresh at every ub_test_reset once a test asked */
static const struct ub_dvx_x *test_pres_x;
void ub_test_presenter(const struct ub_dvx_x *x){
 test_pres_x=x;
 ub_pres_test_reset();ub_pres_test_inline(1);
 pres_init(x);
 (void)ub_pres_start();
}
/* every test: the hosts bound as the payload binds them, the observer and the vsync grid from nothing (no
 * published sample, no learnt grid; a test that wants a MOC binds its own with ub_obs_reset), the presenter set
 * up again once a test asked */
void ub_hrt_test_reset(void) UB_BD_LOCAL;
void ub_hrt_test_reset(void){
 hrt_bind_hosts();
 ub_obs_reset(0);ub_vsg_reset();
 if(test_pres_x)ub_test_presenter(test_pres_x);
}
#endif
