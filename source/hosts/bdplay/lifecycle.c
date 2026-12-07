/* The playback lifecycle of apl_meda_bdplay with Helper: the
 * hooks that start and end a playback's subtitle session (ESL_Open, ESL_Close, the stock session end), the one
 * life record under life_lock (lifecycle.h), the stock globals Helper reads and writes, and the composition root
 * that starts every Helper thread of the process.
 *
 * Stock (1.82 and 1.85, identical bytes): ESL_Open 0x1cd94 runs only on the detached Open
 * thread that 0x18b84 starts; the session end 0x18a90 (event 0xb234 and the process exit, main thread)
 * waits up to 60 x 1 s for that thread, then calls ESL_Close 0x1cfc8 (its only caller) synchronously while
 * the loaded byte 0x434e8 is set.
 *
 * With Helper: the hooks never run controller code. Open admits a new generation, posts the
 * natural Open's job and waits (bounded) for the controller's decision; SessionEnd and Close move the record to
 * ENDING, fence the presenter and wait (bounded) for its END; every move wakes the controller, which settles
 * what it holds of an ended generation on its own thread. life_lock is a short RAM mutex: never held
 * across USB, X, MOC, a socket, a sleep, a wait, a log line or any other lock.
 *
 * The teardown evidence: channel "life" of the one RAM log, each line's fields copied
 * under life_lock and the line written after the unlock (no lock held). Each line begins "#<n>": the record's
 * event number, taken in the critical section of the transition it reports (or, for a line without one, in a
 * short section of its own), so a reader recovers the record's order even where two threads' appends interleave
 * (an Open refused while a SessionEnd's enter line is being written). Each line is also written before the
 * transition that would let the next one happen where the hook owns it (the SessionEnd's exit before IDLE admits
 * the next Open). Bound: 2 per Open, at most 4 per ending plus the END timeout line. */
#define _GNU_SOURCE
#include <poll.h>
#include <pthread.h>
#include <unistd.h>
#ifdef UB_HOST_TEST
#include <string.h>
#endif
#include "hosts/bdplay/bdplay.h"
#pragma GCC visibility push(hidden)   /* the frozen header's functions: bdplay's own, no dynamic symbol */
#include "hosts/bdplay/lifecycle.h"
#pragma GCC visibility pop
#include "hosts/bdplay/present/present.h"
#include "hosts/bdplay/present/present_rt.h"
#include "hosts/bdplay/ufs_gate.h"
#include "platform/os/payload_thread.h"
#include "platform/os/payload_time.h"
#include "platform/os/precision_wake.h"
#include "platform/log/log.h"
#include "generated/build_info.h"

/* the stock entries the manifest fills (backend_hooks.json); the ESL originals are never called */
int (*ub_original_open)(const char *);
int (*ub_original_close)(void);
int (*ub_original_session_end)(int);

/* The life record, every field under life_lock. pub_gen, pub_live and pub_live_gen are its
 * copies for readers that take no lock (the clock thread, the hooks' records, Draw, TEXT's completion of a choice),
 * written in the same critical sections. The threads' start flags: 0 none, 2 running (written only under bootstrap_lock); bootstrapped: all
 * of them run (the lock-free fast path). */
static struct ub_life_ctx {
 uint32_t state,gen,ended_gen,depth,settled,quiesce;
 uint32_t end_ok;   /* the ending's END wait (C2 or E3) saw the presenter confirm: for its exit line */
 uint32_t end_facts;   /* the same wait's outcome for the facts for engage (enum life_facts): for its exit line */
 uint32_t ending;   /* the newest ending's number (lifecycle.h ub_life_view.ending) */
 uint32_t admitted_end,admit_failed_end;   /* the newest ending whose facts engage admitted / never can */
 uint32_t admitted_at,admit_failed_at;     /* each report's own time (life_ms): it counts only before the wait's deadline */
 uint32_t ev;       /* the last event number a life line took (lifecycle.c's lines, "#<n>") */
 struct { uint32_t gen,phase,rc,deadline_ms; char path[UB_LIFE_PATH_BYTES]; } open;
 volatile uint32_t pub_gen,pub_live,pub_live_gen;   /* pub_live_gen: gen while OPENING or ACTIVE, else 0 */
 volatile uint32_t controller_started,observer_started,presenter_started,clock_started,io_started,bootstrapped;
 uint32_t identity_said;   /* the payload's identity line, once per process (atomic) */
} life;
/* The fields whose start value is not zero: life_lock, bootstrap_lock and the natural Open's wake (the hook
 * polls its eventfd for the decision; fd -1 until bootstrap opens it: a 10 ms polling fallback).
 * bootstrap_lock is outermost: taken only by ub_life_bootstrap, never under another lock; under it only the
 * one-time starts (the presenter's ub_pres_start takes pres_q_lock inside: order bootstrap_lock -> pres_q_lock,
 * never the reverse; no X call, present.c). */
static struct ub_life_start {
 pthread_mutex_t lock;
 struct ub_precision_wake open_wake;
 pthread_mutex_t boot;
 struct ub_precision_wake end_wake;   /* the controller's ub_life_admitted: only the ending's waiting hook polls it */
} lfs={PTHREAD_MUTEX_INITIALIZER,{-1,0},PTHREAD_MUTEX_INITIALIZER,{-1,0}};
/* What Helper reads and writes of the firmware's subtitle session: the play-info seconds (the coarse clock),
 * the loaded flag and the Open thread's running byte (lifecycle.h). Tests bind their own (ub_test_bind). */
#ifndef UB_HOST_TEST
static struct ub_api api={(volatile uint32_t *)0x4440c,(volatile unsigned char *)UB_BDPLAY_LOADED_VA,
                          (volatile unsigned char *)UB_BDPLAY_OPEN_RUNNING_VA};
#define LIFE_OPEN_WAIT_MS UB_OPEN_WAIT_MS
#else
static struct ub_api api;
static uint32_t life_test_open_wait_ms=UB_OPEN_WAIT_MS;   /* LT3: the hook's bound, shortened */
static int life_test_no_controller;                     /* LT14b: the controller could not be created */
/* IO9: the threads' creation in a test (no thread is started: the tests run the controller and the io unit
 * themselves); 0 created, else failed. Default: every start succeeds but the controller's under LT14b. */
static int (*ub_life_test_start)(const char *which);
static uint32_t (*ub_life_test_clock)(void);   /* the lifecycle's clock in a test (0: the monotonic clock) */
static void (*ub_life_test_seam)(int where);            /* 0 Open's entry, 1 Open waits (O2), 2 Close waits (C2), 3 the original (E2), 4 O3 */
#define LIFE_OPEN_WAIT_MS life_test_open_wait_ms
#define LIFE_SEAM(w) do{if(ub_life_test_seam)ub_life_test_seam(w);}while(0)
#endif
#ifndef LIFE_SEAM
#define LIFE_SEAM(w) do{}while(0)
#endif

static void life_lock(void){pthread_mutex_lock(&lfs.lock);}
static void life_unlock(void){pthread_mutex_unlock(&lfs.lock);}
/* the next event number for a life line: in the transition's own critical section, or alone */
static uint32_t life_ev_locked(void){return ++life.ev;}
static uint32_t life_ev(void){uint32_t n;life_lock();n=life_ev_locked();life_unlock();return n;}
static uint32_t life_ms(void){
 uint64_t t=0;
#ifdef UB_HOST_TEST
 if(ub_life_test_clock)return ub_life_test_clock();
#endif
 (void)ub_payload_now_ms(&t);return (uint32_t)t;
}
static int life_due(uint32_t deadline){return (int32_t)(life_ms()-deadline)>=0;}
/* ms left until deadline from one clock sample, 0 once it passed (wrap-safe) */
static uint32_t life_left(uint32_t deadline){int32_t d=(int32_t)(deadline-life_ms());return d>0?(uint32_t)d:0u;}
/* life_lock held: the copies the lock-free readers take */
static void life_publish_locked(void){
 int live=life.state==UB_LIFE_OPENING||life.state==UB_LIFE_ACTIVE;
 atomic_write(&life.pub_gen,life.gen);
 atomic_write(&life.pub_live,(uint32_t)live);
 atomic_write(&life.pub_live_gen,live?life.gen:0u);   /* one word: a reader sees this generation live or not */
}
/* life_lock held: a natural Open still waiting for its decision is not decided any more (an ending or a newer
 * Open); 1 when its hook must be woken (after the lock) */
static int life_invalidate_open_locked(void){
 if(life.open.phase!=UB_OPEN_POSTED&&life.open.phase!=UB_OPEN_CLAIMED)return 0;
 life.open.phase=UB_OPEN_INVALID;return 1;
}

uint32_t ub_life_play_gen(void){return atomic_read(&life.pub_gen);}
int ub_life_live(void){return atomic_read(&life.pub_live)!=0;}
uint32_t ub_life_live_gen(void){return atomic_read(&life.pub_live_gen);}
uint32_t ub_life_coarse_seconds(void){return api.clock?*api.clock:0;}

/* ---- lifecycle.h: what the controller calls (each takes and releases life_lock inside) ------------------ */
uint32_t ub_life_ending(void){uint32_t e;life_lock();e=life.ending;life_unlock();return e;}
#ifdef UB_HOST_TEST
unsigned ub_life_test_reads;   /* tests: reads of the record by ub_life_view and ub_life_current (the admission's purity) */
__thread unsigned ub_life_test_reads_here;   /* tests: the same, by the calling thread only (the controller's freshness check) */
#define LIFE_TEST_READ() ((void)__atomic_fetch_add(&ub_life_test_reads,1u,__ATOMIC_RELAXED),(void)ub_life_test_reads_here++)   /* any thread */
#else
#define LIFE_TEST_READ() ((void)0)
#endif
void ub_life_view(struct ub_life_view *out){
 LIFE_TEST_READ();
 life_lock();
 out->state=life.state;out->gen=life.gen;out->depth=life.depth;out->settled=life.settled;
 out->open_gen=life.open.gen;out->open_phase=life.open.phase;out->quiesce=life.quiesce;out->ended_gen=life.ended_gen;
 life_unlock();
}
int ub_life_take_open(struct ub_open_job *out){
 int took=0;
 life_lock();
 if(life.state==UB_LIFE_OPENING&&life.open.gen==life.gen&&life.open.phase==UB_OPEN_POSTED){
  unsigned i;
  life.open.phase=UB_OPEN_CLAIMED;out->gen=life.open.gen;out->deadline_ms=life.open.deadline_ms;
  for(i=0;i<UB_LIFE_PATH_BYTES;i++)out->path[i]=life.open.path[i];
  took=1;
 }
 life_unlock();
 return took;
}
int ub_life_decide_open(uint32_t gen,int rc){
 int done=0;
 life_lock();
 if(gen&&life.state==UB_LIFE_OPENING&&life.gen==gen&&life.open.gen==gen&&life.open.phase==UB_OPEN_CLAIMED&&
    !life_due(life.open.deadline_ms)){
  life.state=UB_LIFE_ACTIVE;life.open.phase=UB_OPEN_DECIDED;life.open.rc=rc?3u:0u;
  if(!rc&&api.loaded)__atomic_store_n(api.loaded,1,__ATOMIC_RELEASE);   /* stock sets it too when the hook returns 0 */
  life_publish_locked();done=1;
 }
 life_unlock();
 if(done)ub_precision_wake_signal(&lfs.open_wake);
 return done?0:-1;
}
/* the loaded byte for an engine of playback gen: only while ACTIVE(gen) */
static int life_loaded(uint32_t gen,unsigned char v){
 int done=0;
 life_lock();
 if(gen&&life.state==UB_LIFE_ACTIVE&&life.gen==gen){if(api.loaded)__atomic_store_n(api.loaded,v,__ATOMIC_RELEASE);done=1;}
 life_unlock();
 return done?0:-1;
}
int ub_life_set_loaded(uint32_t gen){return life_loaded(gen,1);}
int ub_life_clear_loaded(uint32_t gen){return life_loaded(gen,0);}
int ub_life_current(uint32_t gen){
 int cur;
 LIFE_TEST_READ();
 life_lock();cur=gen&&life.gen==gen&&(life.state==UB_LIFE_OPENING||life.state==UB_LIFE_ACTIVE);life_unlock();
 return cur;
}

/* Once per process, from the first hook (Draw too, for a process whose first hook is Draw):
 * TEXT's environment when TEXT is configured, then under bootstrap_lock the presenter (its own thread,
 * present.c), the observer, the io thread, the controller once the io thread runs (nothing could probe or list
 * without it), and the clock thread. A start that failed is tried again by the next hook; a running thread is
 * kept (a failed controller start leaves the io thread for the next try). A concurrent caller waits for the lock,
 * so it never sees a half-started set: 1 when the controller runs (the Open hook does not wait for a decision
 * nothing could make). */
#ifndef UB_HOST_TEST
static void boot_mark(volatile uint32_t *flag,pthread_t tid){pthread_detach(tid);atomic_write(flag,2);}
#else
static void boot_test(volatile uint32_t *flag,const char *name){
 int rc=ub_life_test_start?ub_life_test_start(name):(!strcmp(name,"controller")&&life_test_no_controller?-1:0);
 if(!rc)atomic_write(flag,2);
}
#endif
int ub_life_bootstrap(void) {
 int rc;
#ifndef UB_HOST_TEST
 pthread_t tid;
#endif
 /* the process's first Helper code path: what runs, before any thread or line of it (no lock held) */
 if(!atomic_read(&life.identity_said)&&!__atomic_exchange_n(&life.identity_said,1,__ATOMIC_ACQ_REL))
  (void)ub_log_payload_identity("bdplay","external_subtitles_engine",UB_HELPER_VERSION,(unsigned)UB_BUILD_ID);
 ub_engines.text_env_start();   /* the room's view of this engine (ROOM_ENGINE), when TEXT is configured */
 if(atomic_read(&life.bootstrapped))return 1;
 pthread_mutex_lock(&lfs.boot);
 if(atomic_read(&life.presenter_started)!=2){
#ifndef UB_HOST_TEST
  ub_hrt_init_payload();
  if(!ub_pres_start())atomic_write(&life.presenter_started,2);
#else
  boot_test(&life.presenter_started,"presenter");
#endif
 }
 if(atomic_read(&life.observer_started)!=2){
#ifndef UB_HOST_TEST
  ub_hrt_observer_reset();
  if(!ub_payload_thread_start(&tid,ub_hrt_observer_main,0))boot_mark(&life.observer_started,tid);
#else
  boot_test(&life.observer_started,"observer");
#endif
 }
 if(atomic_read(&life.io_started)!=2){   /* before the controller: nothing could probe or list without it */
#ifndef UB_HOST_TEST
  if(!ub_payload_thread_start(&tid,ub_io_main,0))boot_mark(&life.io_started,tid);
#else
  boot_test(&life.io_started,"io");
#endif
 }
 if(atomic_read(&life.controller_started)!=2&&atomic_read(&life.io_started)==2){
  if(ub_precision_wake_fd(&lfs.open_wake)<0)ub_precision_wake_init(&lfs.open_wake);   /* before any Open waits */
  if(ub_precision_wake_fd(&lfs.end_wake)<0)ub_precision_wake_init(&lfs.end_wake);     /* ... and any ending */
  ub_bd_ufs_wake_init();                                                                /* ... and the exit's drain */
#ifndef UB_HOST_TEST
  if(!ub_payload_thread_start(&tid,ub_ctl_main,0))boot_mark(&life.controller_started,tid);
#else
  boot_test(&life.controller_started,"controller");
#endif
 }
 if(atomic_read(&life.clock_started)!=2){
#ifndef UB_HOST_TEST
  if(!ub_payload_thread_start(&tid,ub_clock_main,0))boot_mark(&life.clock_started,tid);
#else
  boot_test(&life.clock_started,"clock");
#endif
 }
 rc=atomic_read(&life.controller_started)==2;
 if(rc&&atomic_read(&life.presenter_started)==2&&atomic_read(&life.observer_started)==2&&atomic_read(&life.io_started)==2&&
    atomic_read(&life.clock_started)==2)atomic_write(&life.bootstrapped,1);
 pthread_mutex_unlock(&lfs.boot);
 return rc;
}

/* The controller's report, stamped with the clock the ending's deadline is on, in the same critical section: the
 * waiter may read it after its deadline (scheduled late, or the presenter's wait took the budget) and must still tell
 * a report made in time from one made too late. A newer ending's report replaces the time: an older waiter can only
 * read "not admitted" from it, never the reverse. */
void ub_life_admitted(uint32_t ending,int failed){
 life_lock();
 if(failed){if(!life.admit_failed_end||(int32_t)(ending-life.admit_failed_end)>0){life.admit_failed_end=ending;life.admit_failed_at=life_ms();}}
 else if(!life.admitted_end||(int32_t)(ending-life.admitted_end)>0){life.admitted_end=ending;life.admitted_at=life_ms();}
 life_unlock();
 ub_precision_wake_signal(&lfs.end_wake);
}
/* the ending's facts for engage, as its exit line says them */
enum life_facts { LIFE_FACTS_ADMITTED, LIFE_FACTS_REFUSED, LIFE_FACTS_LATE, LIFE_FACTS_NONE };
static const char *const life_facts_name[]={"admitted","refused","not admitted (engage down or busy)","not waited for"};
/* The ending's second wait, after the presenter's END and under the same deadline (5.4: one budget per ending): the
 * controller's report for ending number e, counted only when it was made before the deadline (its own time; the
 * same rule as life_left: at the deadline is late). The reports and the clock are read in one life_lock section, so
 * expiry is decided on the same snapshot: a report stamped before the deadline was made before that section and is
 * in it; one made after it is stamped at or past the deadline. No wait at all when no controller runs (cold teardown)
 * or no playback was (gen 0). A report after the predicate is seen by the wake's generation. */
static uint32_t life_wait_admitted(uint32_t gen,uint32_t e,uint32_t deadline){
 if(!gen||atomic_read(&life.controller_started)!=2)return LIFE_FACTS_NONE;
 for(;;){
  uint32_t left,seen=ub_precision_wake_generation(&lfs.end_wake);int done,failed,fd;
  life_lock();
  done=life.admitted_end&&(int32_t)(life.admitted_end-e)>=0&&(int32_t)(life.admitted_at-deadline)<0;
  failed=life.admit_failed_end&&(int32_t)(life.admit_failed_end-e)>=0&&(int32_t)(life.admit_failed_at-deadline)<0;
  left=life_left(deadline);
  life_unlock();
  if(done)return LIFE_FACTS_ADMITTED;
  if(failed)return LIFE_FACTS_REFUSED;
  if(!left)return LIFE_FACTS_LATE;
  if(ub_precision_wake_generation(&lfs.end_wake)!=seen)continue;
  fd=ub_precision_wake_fd(&lfs.end_wake);
  if(fd>=0){struct pollfd p={fd,POLLIN,0};(void)poll(&p,1,(int)left);ub_precision_wake_drain(&lfs.end_wake);}
  else usleep(left<10u?left*1000u:10000u);
 }
}
/* the presenter's END of a playback, waited for at most until deadline (one budget per ending): 1 confirmed */
static int pres_wait_end(uint32_t seq,uint32_t deadline){
 if(!ub_pres_wait(seq,life_left(deadline)))return 1;
 ub_log_line("life","#%u END %u not confirmed within %u ms: the presenter's fault is set until it is",life_ev(),seq,(unsigned)UB_LIFE_QUIESCE_WAIT_MS);
 return 0;
}
/* O0: the creator of the Open thread stores 0x4350d = 1 after pthread_create returned, unconditionally;
 * a hook that returned before it would leave the byte set for good (C4). No bound: the store follows. */
static void open_guard(void){
 volatile unsigned char *running=api.open_running;
 uint32_t since;int said=0;
 if(!running||__atomic_load_n(running,__ATOMIC_ACQUIRE))return;
 since=life_ms();
 while(!__atomic_load_n(running,__ATOMIC_ACQUIRE)){
  usleep(1000);
  if(!said&&life_ms()-since>=UB_OPEN_GUARD_LOG_MS){said=1;ub_log_line("life","#%u Open waits for the stock creator's mark (0x4350d) for %u ms",life_ev(),(unsigned)UB_OPEN_GUARD_LOG_MS);}
 }
}
/* O2: the job of mine is terminal (DECIDED, ABANDONED, INVALID, or a newer job replaced it) */
static int open_terminal_locked(uint32_t mine){
 return life.open.gen!=mine||life.open.phase==UB_OPEN_DECIDED||life.open.phase==UB_OPEN_ABANDONED||life.open.phase==UB_OPEN_INVALID;
}
static void open_wait(uint32_t mine,uint32_t deadline){
 for(;;){
  uint32_t g=ub_precision_wake_generation(&lfs.open_wake),left;int done,fd;
  life_lock();done=open_terminal_locked(mine);life_unlock();
  left=life_left(deadline);
  if(done||!left)return;
  if(ub_precision_wake_generation(&lfs.open_wake)!=g)continue;   /* a wake between the predicate and the sleep */
  fd=ub_precision_wake_fd(&lfs.open_wake);
  if(fd>=0){
   struct pollfd p={fd,POLLIN,0};
   (void)poll(&p,1,left>1000u?1000:(int)left);   /* EINTR or a wake: the predicate and the absolute deadline again */
   ub_precision_wake_drain(&lfs.open_wake);
  }else usleep(left<10u?left*1000u:10000u);
 }
}

/* ESL_Open 0x1cd94 on the stock Open thread (after engage's load event or the player's own autostart of
 * sub.srt): the start of a playback's subtitle session. 0 when an engine took the file
 * (the firmware marks the subtitle loaded and its Set_Attr, Set_DisplayMode, Draw and Close follow), 3 when
 * none did, as stock does without a file. A failed Open keeps the playback ACTIVE with no engine: the menu can
 * still open a chosen file during it; SessionEnd ends it. */
int ub_hook_open(const char *path) {
 uint32_t mine,deadline,started,ev;int rc,woke_old,abandoned=0;unsigned i;const char *how;
 LIFE_SEAM(0);
 open_guard();                                    /* O0 */
 if(!ub_life_bootstrap()){                        /* the threads first; no controller, no wait */
  ub_log_line("life","#%u Open refused (no controller)",life_ev());return 3;
 }
 life_lock();                                     /* O1 */
 if(life.state==UB_LIFE_ENDING){
  uint32_t ending=life.gen;
  ev=life_ev_locked();
  life_unlock();ub_log_line("life","#%u Open gen %u refused (ENDING)",ev,ending);return 3;
 }
 woke_old=life_invalidate_open_locked();
 mine=life.gen+1;if(!mine)mine=1;
 started=life_ms();deadline=started+LIFE_OPEN_WAIT_MS;
 life.gen=mine;life.state=UB_LIFE_OPENING;
 life.open.gen=mine;life.open.phase=UB_OPEN_POSTED;life.open.rc=3;life.open.deadline_ms=deadline;
 for(i=0;path&&i+1<UB_LIFE_PATH_BYTES&&path[i];i++)life.open.path[i]=path[i];
 life.open.path[i]=0;
 life_publish_locked();ev=life_ev_locked();
 life_unlock();
 ub_log_line("life","#%u Open gen %u admitted",ev,mine);   /* before this hook wakes the controller */
 if(woke_old)ub_precision_wake_signal(&lfs.open_wake);
 ub_clock_wake();ub_ctl_wake();
 LIFE_SEAM(1);
 open_wait(mine,deadline);                        /* O2 */
 LIFE_SEAM(4);
 life_lock();                                     /* O3 */
 if(life.open.gen==mine&&life.open.phase==UB_OPEN_DECIDED){rc=(int)life.open.rc;how="decided";}
 else{
  rc=3;how="invalid";   /* an ending or a newer Open made it so */
  if(life.open.gen==mine&&(life.open.phase==UB_OPEN_POSTED||life.open.phase==UB_OPEN_CLAIMED)){
   life.open.phase=UB_OPEN_ABANDONED;abandoned=1;how="deadline";
   if(life.state==UB_LIFE_OPENING&&life.gen==mine){life.state=UB_LIFE_ACTIVE;life_publish_locked();}
  }
 }
 ev=life_ev_locked();
 life_unlock();
 /* the playback goes on without a subtitle after a deadline: the controller settles the abandoned job */
 ub_log_line("life","#%u Open gen %u -> rc %d in %u ms (%s)",ev,mine,rc,(unsigned)(life_ms()-started),how);
 if(abandoned)ub_ctl_wake();
 return rc;
}
/* ESL_Close 0x1cfc8: the firmware calls it only nested in SessionEnd, while loaded: this ending's
 * END is waited for once, here (C1-C3). A Close not nested (unreachable on 1.82/1.85) is an ending of its
 * own. 0 always: a nonzero Close would leave loaded set and stock would refuse every later Open (C3). */
int ub_hook_close(void) {
 uint32_t g=0,q=0,e,ev,deadline=life_ms()+UB_LIFE_QUIESCE_WAIT_MS,facts=LIFE_FACTS_NONE;int need,own=0,woke=0,ok=0;
 life_lock();                                     /* C1 */
 if(life.state==UB_LIFE_ENDING){life.depth=2;need=!life.settled;life.settled=1;q=life.quiesce;g=life.gen;}
 else{
  own=need=1;g=life.gen;woke=life_invalidate_open_locked();life.ending=life.ending+1u?life.ending+1u:1u;
  life.state=UB_LIFE_ENDING;life.ended_gen=g;life.depth=2;life.settled=1;life.quiesce=0;
  life_publish_locked();
 }
 e=life.ending;ev=life_ev_locked();
 life_unlock();
 if(own){
  ub_log_line("life","#%u Close outside a session end gen %u",ev,g);
  if(woke)ub_precision_wake_signal(&lfs.open_wake);
  q=ub_pres_end(g);
  life_lock();life.quiesce=q;life_unlock();
  ub_clock_wake();ub_ctl_wake();
 }else ub_log_line("life","#%u Close nested gen %u",ev,g);
 if(need){LIFE_SEAM(2);ok=pres_wait_end(q,deadline);facts=life_wait_admitted(g,e,deadline);}   /* C2, no lock held */
 life_lock();                                     /* C3 */
 if(need){life.end_ok=(uint32_t)ok;life.end_facts=facts;}
 if(own){life.depth=0;life.state=UB_LIFE_IDLE;life_publish_locked();}
 else life.depth=1;
 life_unlock();
 ub_ctl_wake();
 return 0;
}
/* Stock subtitle session end (event 0xb234 notify 1, the process exit notify 0; 0x18a90 in 1.82
 * and 1.85): the playback ends here (E1-E3), from any state, before the original samples loaded; the outer
 * SessionEnd alone returns to IDLE. The original's r0 is passed through unchanged. */
int ub_hook_session_end(int notify) {
 uint32_t g,q,e,ev,deadline,entered=life_ms(),called,facts;int rc,need,woke,confirmed;
 life_lock();                                     /* E1 */
 g=life.gen;woke=life_invalidate_open_locked();
 life.state=UB_LIFE_ENDING;life.ended_gen=g;life.depth=1;life.settled=0;life.quiesce=0;life.end_ok=0;life.end_facts=LIFE_FACTS_NONE;
 life.ending=life.ending+1u?life.ending+1u:1u;   /* this ending's number: its report is for it alone */
 e=life.ending;
 life_publish_locked();ev=life_ev_locked();
 life_unlock();
 ub_log_line("life","#%u SessionEnd(%d) enter gen %u",ev,notify,g);   /* before anything of the ending can stall */
 /* the process exit (notify 0: stock _exit follows at once): no Helper libufs call starts from here */
 if(!notify)ub_bd_ufs_close_gate();
 if(woke)ub_precision_wake_signal(&lfs.open_wake);
 /* the playback ends at the presenter before the original runs: every attach or visibility for it is
  * refused from here on, whatever the controller believed */
 q=ub_pres_end(g);
 life_lock();life.quiesce=q;life_unlock();
 ub_clock_wake();ub_ctl_wake();
 LIFE_SEAM(3);
 called=life_ms();
 rc=ub_original_session_end?ub_original_session_end(notify):0;   /* E2: may call Close (nested) */
 called=life_ms()-called;deadline=life_ms()+UB_LIFE_QUIESCE_WAIT_MS;   /* E3: the budget starts before the line */
 ub_log_line("life","#%u SessionEnd original returned in %u ms",life_ev(),(unsigned)called);
 life_lock();need=!life.settled;life.settled=1;q=life.quiesce;confirmed=(int)life.end_ok;facts=life.end_facts;life_unlock();
 if(need){confirmed=pres_wait_end(q,deadline);facts=life_wait_admitted(g,e,deadline);}   /* else the nested Close waited
                                                                                          * (C2): its outcomes */
 /* the process exit: Helper's libufs calls and handles drain before stock's _exit (ufs_gate.h), on their own
  * budget; the line before the exit line, which stays the last one while ENDING */
 if(!notify){
  struct ub_bd_ufs_counts c;uint32_t w0=life_ms();
  if(!ub_bd_ufs_quiesce(life_ms,w0+UB_LIFE_USB_EXIT_WAIT_MS,&c))
   ub_log_line("life","#%u USB released at exit in %u ms (calls 0, files 0, dirs 0)",life_ev(),(unsigned)(life_ms()-w0));
  else ub_log_line("life","#%u USB not released at exit after %u ms (calls %u, files %u, dirs %u, close failures %u)",life_ev(),
                   (unsigned)(life_ms()-w0),(unsigned)c.inflight,(unsigned)c.files,(unsigned)c.dirs,(unsigned)c.close_failed);
 }
 /* before IDLE: the next Open's admission cannot come first */
 ub_log_line("life","#%u SessionEnd exit in %u ms (END %s, facts %s)",life_ev(),(unsigned)(life_ms()-entered),
             confirmed?"confirmed":"not confirmed",life_facts_name[facts<=LIFE_FACTS_NONE?facts:LIFE_FACTS_NONE]);
 life_lock();life.depth=0;life.state=UB_LIFE_IDLE;life_publish_locked();life_unlock();
 ub_clock_wake();ub_ctl_wake();
 return rc;   /* the original's result, unchanged */
}

#ifdef UB_HOST_TEST
void ub_test_bind(const struct ub_api *a) {api=*a;}
/* tests: the hook's bound for the decision (LT3), and a controller that could not start (LT14b) */
void ub_life_test_open_wait(uint32_t ms){life_test_open_wait_ms=ms?ms:UB_OPEN_WAIT_MS;}
void ub_life_test_no_controller(int on){life_test_no_controller=on;}
/* tests: a playback in progress without a natural Open (a menu SELECT after an Open that failed is the stock
 * case): ACTIVE(gen + 1), and the controller wakes to it */
void ub_test_playback(void){
 life_lock();life.gen++;if(!life.gen)life.gen=1;life.state=UB_LIFE_ACTIVE;life_publish_locked();life_unlock();
 ub_ctl_wake();
}
void ub_hooks_test_reset(void) UB_BD_LOCAL;
void ub_clock_test_reset(void) UB_BD_LOCAL;
void ub_io_test_reset(void) UB_BD_LOCAL;
void ub_ctl_test_reset(void) UB_BD_LOCAL;
void ub_hrt_test_reset(void) UB_BD_LOCAL;
/* Every test starts from the initial state of every unit: the host tests start no thread
 * of these units (bootstrap starts them only in the payload; a test that runs the controller on its own thread
 * joins it first) and step the presenter inline, so nothing runs that could hold a lock or a field being reset.
 * The stock addresses the test bound stay. */
void ub_test_reset(void) {
 ub_io_test_reset();   /* first: its thread joined, so no completion runs the tests' pump during the resets */
 ub_bd_ufs_test_reset();
 if(lfs.open_wake.fd>=0)close(lfs.open_wake.fd);
 if(lfs.end_wake.fd>=0)close(lfs.end_wake.fd);
 life=(struct ub_life_ctx){0};lfs=(struct ub_life_start){PTHREAD_MUTEX_INITIALIZER,{-1,0},PTHREAD_MUTEX_INITIALIZER,{-1,0}};
 life_test_open_wait_ms=UB_OPEN_WAIT_MS;life_test_no_controller=0;ub_life_test_seam=0;ub_life_test_start=0;ub_life_test_clock=0;
 ub_precision_wake_init(&lfs.open_wake);ub_precision_wake_init(&lfs.end_wake);
 ub_hooks_test_reset();ub_clock_test_reset();ub_hrt_test_reset();
 ub_ctl_test_reset();   /* last: the controller initializes on what the others reset */
}
#endif
