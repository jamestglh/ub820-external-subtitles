/* The clock thread of apl_meda_bdplay with Helper: the one
 * writer of the media clock (media_clock.h). It asks the clock lane (platform/bus/clock/, samples from apl_bdv)
 * while a subtitle is shown, takes the Draw hook's whole seconds from its mailbox, and publishes every change
 * of the snapshot, which the engines (ub_clock_read: the current playback) and the presenter
 * (ub_clock_read_gen: its binding's playback) copy. Stock firmware has only the whole-second play time its ESL
 * Draw receives.
 *
 * Every clock step runs on this thread and takes no lock of the controller or the lifecycle (tests call
 * the steps inline): the playback it serves is the life record's generation as published (ub_life_play_gen,
 * ub_life_live), and what other threads ask of it are posts (ub_clock_invalidate, ub_clock_wake). Datagrams carry
 * a whole coherent sample; no unprotected ARM32 64-bit shared load. */
#define _GNU_SOURCE
#include <poll.h>
#include <unistd.h>
#include "hosts/bdplay/bdplay.h"
#include "hosts/bdplay/media_clock.h"
#include "platform/bus/clock/precision_transport.h"
#include "platform/os/precision_wake.h"
#include "platform/os/payload_time.h"
#include "hosts/bdplay/present/present_rt.h"   /* ub_pres_wake: a new snapshot */
#include "features/subtitles/engines/clock_rec.h"

/* The clock thread's state: the lane's freshness (precision_*), the one estimator (struct ub_mc), the Draw
 * mailbox's cursor, the invalidations taken and whether the last step saw a live playback; written only on
 * this thread (tests drive the same steps inline). */
static struct ub_clock_ctx {
 uint32_t precision_refresh_requested,precision_refresh_consumed,precision_refresh_generation,precision_refresh_ms;
 uint32_t precision_valid,precision_seconds,precision_cc;
 uint32_t precision_native_seen,precision_native_seconds,precision_drawn;
 uint64_t precision_stamp,precision_last_ticks,precision_native_ms;
 struct ub_mc clk;
 uint32_t clk_draw_seen;
 uint32_t invalidate_taken,live_seen;
} ck;
/* The fields whose start value is not zero: the clock lane's generation (never 0) and the thread's wake (fd -1
 * until the thread opens it); and the posts other threads make. precision_on: the start-up hint's switch of the
 * clock lane, written by the controller (ub_clock_precision), read by this thread at
 * every pass: 0 until a hint said 1 (whole seconds are stock behaviour; the user's precision=0 cannot be known
 * without engage's answer). */
static struct ub_clock_start {
 uint32_t precision_generation;
 struct ub_precision_wake precision_wake;
 volatile uint32_t invalidate_asked;   /* ub_clock_invalidate's posts (any thread) */
 volatile uint32_t precision_on;
} cks={1,{-1,0},0,0};
static void precision_invalidate(void) {
 uint32_t next=atomic_read(&cks.precision_generation)+1;
 atomic_write(&cks.precision_generation,next?next:1);
 UB_CLOCK_REC(UB_CREC_LANE_RESET,&next,sizeof next,ub_engines.ms());
 ck.precision_refresh_consumed=atomic_read(&ck.precision_refresh_requested);
 ck.precision_valid=ck.precision_drawn=0;
 ub_precision_wake_signal(&cks.precision_wake);
}
static int precision_fresh(uint32_t native_seconds,uint64_t now) {
 uint64_t low,high,ticks;
 if(!ck.precision_valid || now<ck.precision_stamp || now-ck.precision_stamp>200)return 0;
 ticks=(uint64_t)ck.precision_seconds*45000u+ck.precision_cc*450u;
 low=(uint64_t)(native_seconds?native_seconds-1:0)*45000u;
 high=((uint64_t)native_seconds+2)*45000u;
 return ticks>=low && ticks<high;
}
static void precision_split(uint32_t ticks,uint32_t *seconds,uint32_t *cc) {
 /* Floor-reciprocal division, followed by its at-most-one correction. Avoid
  * introducing __aeabi_uidiv imports with the payload's -Os toolchain. */
 uint32_t sec=(uint32_t)(((uint64_t)ticks*95443u)>>32),rem,fraction;
 if(ticks-sec*45000u>=45000u)sec++;
 rem=ticks-sec*45000u;
 fraction=(uint32_t)(((uint64_t)rem*9544371u)>>32);
 if(rem-fraction*450u>=450u)fraction++;
 *seconds=sec;*cc=fraction;
}
/* ---- the clock thread's steps (on the clock thread; tests call them inline) ----
 * The one estimator gets what the engines got before: lane samples admitted by precision_commit, whole
 * seconds admitted by clock_draw. Each change of the snapshot is published once and told to the engine
 * (TEXT reads the snapshot); PGS still gets the admitted samples for its own estimator. */
static void clock_publish(uint64_t now,int changed){
 const struct sub_engine *e=ub_ctl_engine();
 if(ub_mc_publish(&ck.clk,now)||changed){
  if(e&&e->clock_moved)e->clock_moved();
  ub_pres_wake();                                 /* a new snapshot */
 }
}
/* the engine running now and its session, taken before the clock checks a sample's playback: a sample is
 * handed to that session only (an engine switch or a new playback after the checks: the engine drops it) */
struct clock_to { const struct sub_engine *e; uint32_t session; };
static struct clock_to clock_target(void){
 struct clock_to t={ub_ctl_engine(),0};
 if(t.e){struct ub_engine_now n;t.e->now(&n);t.session=n.session;}
 return t;
}
static void clock_apply_to(struct clock_to t,uint64_t ticks,uint64_t stamp,int precise,int coarse,uint64_t now){
 const struct sub_engine *e=t.e;
 int changed=ub_mc_input(&ck.clk,ticks,stamp,precise,coarse,now);
 if(e){
  if(coarse){if(e->clock_coarse)e->clock_coarse(ticks,stamp,t.session);}else if(e->clock)e->clock(ticks,stamp,precise,t.session);
  if(e->clock)ub_pres_wake();   /* until PGS reads the snapshot (5c), the presenter plans PGS on every sample */
 }
 clock_publish(now,changed);
}
/* tests: a sample for the engine running now */
__attribute__((unused)) static void clock_apply(uint64_t ticks,uint64_t stamp,int precise,int coarse,uint64_t now){clock_apply_to(clock_target(),ticks,stamp,precise,coarse,now);}
/* What the other threads asked and the life record's moves (posts, not calls under a shared lock): an
 * invalidation (an engine switch); a new playback (its generation) or the end of one: the lane's samples so far
 * are not used and no Draw is seen yet; a new playback also starts the estimator again under its generation. */
static void clock_sync(uint64_t now){
 uint32_t g=ub_life_play_gen(),asked=atomic_read(&cks.invalidate_asked),live=(uint32_t)ub_life_live();
 if(asked!=ck.invalidate_taken){ck.invalidate_taken=asked;precision_invalidate();}
 if(ck.live_seen&&!live){precision_invalidate();ck.precision_native_seen=0;}   /* the playback ended */
 ck.live_seen=live;
 if(ck.clk.published&&ck.clk.play_gen==g)return;
 precision_invalidate();ck.precision_native_seen=0;
 ub_mc_reset(&ck.clk,g);clock_publish(now,1);
 UB_CLOCK_REC(UB_CREC_PLAYBACK,&g,sizeof g,now);
}
/* The Draw hook's whole second: the coarse clock when the precise one has nothing fresh (a precise value
 * already given for this second is kept); a second that does not follow the last one is a jump. */
static void clock_draw(void){
 uint32_t d[3],time;uint64_t now=ub_engines.ms(),at;
 struct clock_to t;
 if(!ub_mc_draw_take(&ck.clk_draw_seen,d))return;
 t=clock_target();   /* before the playback check: the sample goes to this session or nowhere */
 UB_CLOCK_REC(UB_CREC_DRAW,d,sizeof d,now);
 if(d[0]!=ub_life_play_gen()||d[0]!=ck.clk.play_gen)return;   /* a second of another playback */
 time=d[1];at=now-(uint32_t)((uint32_t)now-d[2]);
 if(ck.precision_native_seen && time!=ck.precision_native_seconds && time!=ck.precision_native_seconds+1)
  precision_invalidate();
 ck.precision_native_seen=1;ck.precision_native_seconds=time;ck.precision_native_ms=at;
 if(!t.e||precision_fresh(time,at))return;
 {uint64_t base=(uint64_t)time*45000u;
  if(!(ck.precision_drawn && ck.precision_last_ticks>=base && ck.precision_last_ticks<base+90000u)){
   ck.precision_drawn=1;ck.precision_last_ticks=base;clock_apply_to(t,base,at,0,1,at);
  }}
 if(ub_ctl_subtitle_live())ub_precision_wake_signal(&cks.precision_wake);   /* the lane is asked again at once */
}
/* the platform's reader of the snapshot for the current playback (any thread) */
int ub_clock_read(struct ub_clock_snap *io){return ub_mc_read(io,ub_life_play_gen());}
int ub_clock_read_gen(struct ub_clock_snap *io,uint32_t play_gen){return ub_mc_read(io,play_gen);}
static int precision_commit(const struct ub_pc_state *clock,uint32_t generation) {
 uint64_t now,ticks;uint32_t seconds,cc,refresh;
 struct clock_to t=clock_target();   /* before the playback check: the sample goes to this session or nowhere */
 if(generation!=cks.precision_generation||ck.clk.play_gen!=ub_life_play_gen())return 0;   /* asked in another playback */
 if(ub_payload_now_ms(&now)){ck.precision_valid=0;return 0;}
 ub_mc_rec_lane(clock,((uint64_t)(uint32_t)getpid()<<32)|generation,now);
 refresh=atomic_read(&ck.precision_refresh_requested);
 if(atomic_read(&ck.precision_refresh_generation)!=generation ||
    (uint32_t)((uint32_t)now-atomic_read(&ck.precision_refresh_ms))>500)
  ck.precision_refresh_consumed=refresh;
 /* Validated again after the socket wait, with the current coarse clock and life record. */
 if(!ub_life_live() || !ub_ctl_subtitle_live() ||
    !ub_pc_sample(clock,now,UB_PC_MAX_AGE_MS,ub_life_coarse_seconds(),&ticks) || ticks>=3888000000ULL){
  ck.precision_valid=0;return 0;
 }
 precision_split((uint32_t)ticks,&seconds,&cc);
 ck.precision_valid=1;ck.precision_seconds=seconds;ck.precision_cc=cc;ck.precision_stamp=clock->monotonic_ms;
 /* The firmware's Draw comes once per whole second while it plays: within that
  * window, or within the second it last drew (resume, paused frame step), the
  * changed clock is that playback, not a menu; the engine schedules on the
  * full 45 kHz value. A stopped menu is never repainted. */
 int native_live=ck.precision_native_seen && now>=ck.precision_native_ms && now-ck.precision_native_ms<=1500;
 if(native_live || (ck.precision_native_seen && seconds==ck.precision_native_seconds) ||
    (refresh!=ck.precision_refresh_consumed && atomic_read(&ck.precision_refresh_generation)==generation)){
  ck.precision_refresh_consumed=refresh;ck.precision_drawn=1;ck.precision_last_ticks=ticks;clock_apply_to(t,ticks,clock->monotonic_ms,!clock->paused,0,ub_engines.ms());
 }
 return 1;
}

/* The clock thread: the one writer of the media clock. It asks the clock lane
 * while a subtitle is shown and the start-up hint allows it (precision_on: the module option precision), takes
 * the Draw hook's whole seconds, and publishes every change. Lane off: no clock lane client step (a subscription
 * that was active is stopped once); the clock runs on the firmware's whole seconds alone. This thread opens no
 * file. */
void *ub_clock_main(void *unused) {
 struct ub_pc_client client;uint64_t ticks;uint32_t generation,coarse,active,previous_active=0;
 uint32_t observed_wake=0,on;
 (void)unused;
 ub_pc_client_init(&client);ub_precision_wake_init(&cks.precision_wake);
 for(;;){
  ub_precision_wake_drain(&cks.precision_wake);
  uint32_t wake=ub_precision_wake_generation(&cks.precision_wake);
  on=atomic_read(&cks.precision_on);   /* level-triggered, after the wake was read */
  if(wake!=observed_wake){if(on)ub_pc_client_wake(&client);observed_wake=wake;}
  clock_sync(ub_engines.ms());
  active=on && ub_life_live() && ub_ctl_subtitle_live();
  if(!active && previous_active)precision_invalidate();
  if(active!=previous_active){uint32_t ev[2]={active,!on};UB_CLOCK_REC(UB_CREC_LANE_ACTIVE,ev,sizeof ev,ub_engines.ms());}
  previous_active=active;generation=cks.precision_generation;coarse=ub_life_coarse_seconds();
  /* Datagrams carry a whole coherent sample; no unprotected ARM32 64-bit shared load */
  if(on||client.active)(void)ub_pc_client_step(&client,((uint64_t)(uint32_t)getpid()<<32)|generation,active,coarse,&ticks);
  clock_sync(ub_engines.ms());   /* what was asked and what moved during the socket wait */
  if(on)precision_commit(&client.state,generation);
  clock_draw();
  clock_publish(ub_engines.ms(),0);   /* FRESH ends when samples stop */
  if(ub_precision_wake_generation(&cks.precision_wake)!=wake)continue;
  struct pollfd fds[2];unsigned count=0;int local_fd=ub_precision_wake_fd(&cks.precision_wake);
  if(local_fd>=0)fds[count++]=(struct pollfd){local_fd,POLLIN,0};
  if(active && client.fd>=0)fds[count++]=(struct pollfd){client.fd,POLLIN,0};
  /* Off and explicit pause have no periodic wake when event delivery exists.
   * A lifecycle action increments the generation and wakes local_fd; the
   * source's state/seek notifications wake client.fd; the Draw hook wakes
   * local_fd. No pause interpolation. */
  int timeout=local_fd>=0 && (!active || client.paused)?-1:(int)UB_PC_PERIOD_MS;
  if(count)(void)poll(fds,count,timeout);
  else usleep(20000);
 }
 return 0;
}

/* the Draw hook (the stock Draw caller): its whole second into the mailbox */
void ub_clock_draw_post(uint32_t play_gen,uint32_t seconds,uint32_t mono_lo){ub_mc_draw_post(play_gen,seconds,mono_lo);}
/* any thread: the clock thread looks again (a lifecycle action, a display change, a new D) */
void ub_clock_wake(void){ub_precision_wake_signal(&cks.precision_wake);}
/* any thread (the controller at an engine switch): the lane's samples so far are not used (a post) */
void ub_clock_invalidate(void){__sync_add_and_fetch(&cks.invalidate_asked,1);ub_clock_wake();}
/* the controller, from each start-up hint it takes: the clock lane allowed or not; a change wakes the thread */
void ub_clock_precision(int on){
 uint32_t v=on!=0;
 if(atomic_read(&cks.precision_on)==v)return;
 atomic_write(&cks.precision_on,v);ub_clock_wake();
}
#ifdef UB_HOST_TEST
/* the clock thread's step for the Draw hook's mailbox, inline (it runs on the thread in the payload) */
void ub_test_clock_pump(void){clock_sync(ub_engines.ms());clock_draw();clock_publish(ub_engines.ms(),0);}
/* every test starts from the unit's initial state: the context, the start values, the clock's published snapshot
 * and Draw mailbox */
/* the seam test (separate units): the Draw mailbox's last post (0 none) and the clock thread's wake count */
int ub_clock_test_draw(uint32_t out[3]) UB_BD_LOCAL;
int ub_clock_test_draw(uint32_t out[3]){return ub_seq_read(&ub_mc_draw_box.seq,ub_mc_draw_box.w,out,3,0)?-1:0;}
uint32_t ub_clock_test_wakes(void) UB_BD_LOCAL;
uint32_t ub_clock_test_wakes(void){return ub_precision_wake_generation(&cks.precision_wake);}
void ub_clock_test_reset(void) UB_BD_LOCAL;
void ub_clock_test_reset(void){
 ck=(struct ub_clock_ctx){0};cks=(struct ub_clock_start){1,{-1,0},0,0};
 memset(&ub_mc_pub,0,sizeof ub_mc_pub);memset(&ub_mc_draw_box,0,sizeof ub_mc_draw_box);
}
#endif
