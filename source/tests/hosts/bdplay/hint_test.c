/* bdplay's side of the start-up hint, with Helper: the real controller loop (ub_ctl_main on
 * its thread: its one poll() over the eventfd and engage.sock, the bus client's real code) against a fake engage
 * that serves SYS_BDPLAY_HINT on a real socket (the real bus server on a thread of its own), the io thread real:
 *   H1   the natural Open decided with a hint that comes within 1500 ms of the claim (the remembered file, play_dat's
 *        start bytes, the intent from start_on); without one after 1500 ms (sub.srt, play_dat untouched, the clock
 *        lane off); a hint arriving later switches the lane on and never decides the Open again;
 *   H3   the module switched off (R_UNAVAILABLE): decided at once without a hint;
 *   H4   the 6-byte request with its Open evidence; a second request while one is in flight waits in the pending
 *        slot; an answer for another generation is no hint; the query asked again over a new engage incarnation;
 *   LT28 the play_dat lock held by stock at the decision: decided, play_dat left; the viewer's Off in the hint;
 *   H5   no file to open (no engine, rc 3): the start bytes without b0 and b2, the player's own position and size
 *        staying (its Subtitle Settings show them; the disc's own subtitles are the ones on screen);
 *   X1   no ub_bus_* call with any level-1 lock held (every pthread mutex of the units counted per thread, the
 *        presenter's own counter, at every bus call of the controller through its seam);
 *   X2   the client used from no other thread (the bus's owner check in this test build: a hook's posts make no
 *        bus call; a call from the test thread is caught);
 *   the heartbeat's "link engage" field.
 * Time is real (the controller's and the bus's monotonic clock): the waits are bounded by the hook's own 10 s and
 * the H1 bound is asserted from both sides. */
#define _GNU_SOURCE
#define UB_HOST_TEST 1
#include <pthread.h>
static char play_path[160],lock_path[160];
#define UB_PLAY_DAT play_path
#define UB_PLAY_LOCK lock_path
/* X1: every mutex the units take, counted on the taking thread (the tests' controller mutex aside) */
static __thread int x1_held;
static pthread_mutex_t *x1_skip;
static int x1_lock(pthread_mutex_t *m){int r=pthread_mutex_lock(m);if(!r&&m!=x1_skip)x1_held++;return r;}
static int x1_trylock(pthread_mutex_t *m){int r=pthread_mutex_trylock(m);if(!r&&m!=x1_skip)x1_held++;return r;}
static int x1_unlock(pthread_mutex_t *m){if(m!=x1_skip)x1_held--;return pthread_mutex_unlock(m);}
#define pthread_mutex_lock x1_lock
#define pthread_mutex_trylock x1_trylock
#define pthread_mutex_unlock x1_unlock
#include "tests/hosts/bdplay/bdplay_units.h"
#undef pthread_mutex_lock
#undef pthread_mutex_trylock
#undef pthread_mutex_unlock
#include "tests/hosts/bdplay/picker_world.h"
#include "fake_engine.h"
#include "tests/platform/bus/bus_test.h"
#include "platform/supervisor/system_wire.h"   /* UB_SYS_R_*: the module's refusals */
extern void (*ub_log_test_stall)(const char *bytes, size_t len);   /* line.c: every appended line */
void ub_test_link(int on);
void ub_test_ctl_bus_poke(void);

/* no listing is under test: the USB stick's directories are empty */
int UFS_OpenDir(const char *path,uint32_t *h){(void)path;(void)h;return -1;}
int UFS_ReadDir(uint32_t h,void *p,void **res){(void)h;(void)p;(void)res;return -1;}
int UFS_CloseDir(uint32_t h){(void)h;return 0;}
static uint64_t ms_now(void){uint64_t n=0;(void)ub_payload_now_ms(&n);return n;}
static uint32_t clock_v=1;static unsigned char loaded_v;

/* ---- the fake engage: the real bus server, SYS_BDPLAY_HINT only ---------------------------------------------- */
enum { S_ANSWER, S_HOLD, S_UNAVAILABLE, S_STALE };
static struct ub_bus_server srv;
static pthread_mutex_t sm=PTHREAD_MUTEX_INITIALIZER;
static struct { int mode,reopen,stop; struct ub_bdplay_hint h; unsigned n,asked; struct { uint32_t gen,flags; } log[64]; } S;
static const struct ub_bus_op srv_ops[]={
 {UB_SYS_BDPLAY_HINT,UB_BUS_K_QUERY,0,UB_BDPLAY_HINT_REQ_BYTES,UB_BDPLAY_HINT_REQ_BYTES,UB_BUS_ROLE_BIT(UB_BUS_ROLE_BDPLAY)|UB_BUS_ROLE_BIT(UB_BUS_ROLE_CTL),0},
};
static int srv_open(void){
 struct ub_bus_server_cfg cfg;memset(&cfg,0,sizeof cfg);
 cfg.service=UB_BUS_SVC_ENGAGE;cfg.role=UB_BUS_ROLE_ENGAGE;cfg.sessions_max=4;cfg.ops=srv_ops;cfg.op_count=1;
 return ub_bus_server_open(&srv,&cfg);
}
static void srv_request(struct ub_bus_call *c){
 uint16_t len=0;const uint8_t *b=ub_bus_call_body(c,&len);struct ub_bdplay_hint_req q;struct ub_bdplay_hint h;uint8_t out[UB_BDPLAY_HINT_BYTES];int mode;
 CHECK(ub_bus_call_op(c)->op==UB_SYS_BDPLAY_HINT&&len==UB_BDPLAY_HINT_REQ_BYTES&&ub_bus_call_peer(c)->role==UB_BUS_ROLE_BDPLAY);
 if(ub_bdplay_hint_req_get(b,len,&q)){(void)ub_bus_answer(c,UB_SYS_R_VALUE,0,0,0);return;}
 pthread_mutex_lock(&sm);
 S.asked++;
 if(!S.n||S.log[S.n-1].gen!=q.life_gen||S.log[S.n-1].flags!=q.flags){if(S.n<64){S.log[S.n].gen=q.life_gen;S.log[S.n].flags=q.flags;}S.n++;}
 mode=S.mode;h=S.h;
 pthread_mutex_unlock(&sm);
 if(mode==S_HOLD){(void)ub_bus_busy(c,20);return;}
 if(mode==S_UNAVAILABLE){(void)ub_bus_answer(c,UB_SYS_R_UNAVAILABLE,0,0,0);return;}
 h.life_gen=mode==S_STALE?q.life_gen+1:q.life_gen;
 ub_bdplay_hint_put(out,&h);
 (void)ub_bus_answer(c,UB_BUS_OK,0,out,sizeof out);
}
static void *srv_main(void *u){
 (void)u;
 CHECK(!srv_open());   /* on this thread: the server's one owner */
 for(;;){
  struct ub_bus_watch w[UB_BUS_WATCH_MAX];struct pollfd p[UB_BUS_WATCH_MAX];struct ub_bus_server_event ev;unsigned n,i;uint64_t dl,now;int timeout=20,reopen,stop;
  pthread_mutex_lock(&sm);reopen=S.reopen;S.reopen=0;stop=S.stop;pthread_mutex_unlock(&sm);
  if(stop)break;
  if(reopen){ub_bus_server_close(&srv);CHECK(!srv_open());}   /* a new engage incarnation */
  n=ub_bus_server_watch(&srv,w,UB_BUS_WATCH_MAX);
  for(i=0;i<n;i++)p[i]=(struct pollfd){w[i].fd,w[i].events,0};
  dl=ub_bus_server_deadline(&srv);now=ub_bus_mono_ms();
  if(dl!=UINT64_MAX&&dl<=now+20)timeout=dl>now?(int)(dl-now):0;
  (void)poll(p,n,timeout);
  for(i=0;i<n;i++)if(p[i].revents)ub_bus_server_dispatch(&srv,p[i].fd,p[i].revents);
  if(ub_bus_server_deadline(&srv)<=ub_bus_mono_ms())ub_bus_server_tick(&srv);
  while(ub_bus_server_next(&srv,&ev))if(ev.kind==UB_BUS_SEV_REQUEST)srv_request(ev.call);
 }
 ub_bus_server_close(&srv);
 return 0;
}
static void srv_mode(int mode){pthread_mutex_lock(&sm);S.mode=mode;pthread_mutex_unlock(&sm);}
static unsigned srv_n(void){unsigned n;pthread_mutex_lock(&sm);n=S.n;pthread_mutex_unlock(&sm);return n;}
static void srv_clear(void){pthread_mutex_lock(&sm);S.n=S.asked=0;pthread_mutex_unlock(&sm);}

/* ---- the controller, the io thread, the hooks ------------------------------------------------------------- */
static pthread_t ctl_t,io_t;
static unsigned x1_calls,x1_bad;
static void x1_check(void){x1_calls++;if(x1_held||ub_pres_locks_held())x1_bad++;}
static void play_reset(void){
 unsigned char rec[8]={(unsigned char)-8,0,0,0,0,1,0,0};int fd=open(play_path,O_WRONLY|O_CREAT|O_TRUNC,0600);
 CHECK(fd>=0&&write(fd,rec,8)==8);close(fd);
}
static void play_read(unsigned char rec[8]){int fd=open(play_path,O_RDONLY);CHECK(fd>=0&&read(fd,rec,8)==8);close(fd);}
static void (*start_pre)(void);   /* the seams a case sets before the loop's thread exists (never while it runs) */
static void start(void){
 struct ub_api a={0};a.clock=&clock_v;a.loaded=&loaded_v;
 ub_test_bind(&a);ub_test_reset();fe_use();fe.ready_at_start=1;fe.cues=3;loaded_v=0;
 play_reset();
 ub_test_ctl_lock();bd.first_done=1;bd.brightness.seed_ok=1;ub_test_ctl_unlock();   /* the start-up listing is not under test */
 x1_skip=&test_ctl_mu;ub_test_bus_seam=x1_check;
 ub_test_link(1);
 ub_test_io_mode(IO_THREADED);CHECK(!pthread_create(&io_t,0,ub_io_main,0));ub_test_io_thread(io_t);
 if(start_pre){start_pre();start_pre=0;}
 CHECK(!pthread_create(&ctl_t,0,ub_ctl_main,0));
}
static void stop(void){
 ub_test_ctl_thread_stop(ctl_t);ub_test_ctl_threaded(0);ub_test_io_thread_stop();ub_test_io_mode(IO_AUTO);
}
static int link_ready(void){int r;ub_test_ctl_lock();r=bd.link_state==UB_BUS_LINK_READY;ub_test_ctl_unlock();return r;}
static int wait_until(int (*pred)(void),unsigned ms){uint64_t end=ms_now()+ms;while(ms_now()<end){if(pred())return 1;usleep(2000);}return pred();}
static int open_at(const char *path,uint64_t *took){uint64_t t0=ms_now();int rc=ub_hook_open(path);*took=ms_now()-t0;return rc;}
static int committed(void){int r;ub_test_ctl_lock();r=bd.cur_committed&&!bd.cand.phase;ub_test_ctl_unlock();return r;}
static int lane_on(void){return atomic_read(&cks.precision_on)==1;}
static struct ub_bdplay_hint hint_of(const char *autoload,int start_on,int precision){
 struct ub_bdplay_hint h;memset(&h,0,sizeof h);
 h.known=UB_HINT_K_DISC|UB_HINT_K_SUBMEM|UB_HINT_K_CONFIG;h.disc_flags=UB_HINT_D_MEMORY|UB_HINT_D_START_DIR;
 memcpy(h.disc_id,"0123456789abcdef0123456789abcdef",33);strcpy(h.start_dir,"/mnt/usb/sub");
 if(autoload){h.disc_flags|=UB_HINT_D_AUTOLOAD;snprintf(h.autoload,sizeof h.autoload,"%s",autoload);h.sync_ms=2250;h.start_sync=2;}
 h.start_on=start_on;h.start_position=-5;h.start_size=1;h.start_code=0;h.precision_on=(uint32_t)precision;
 return h;
}
static void srv_hint(struct ub_bdplay_hint h){pthread_mutex_lock(&sm);S.h=h;pthread_mutex_unlock(&sm);}
static void session_end(void){CHECK(ub_hook_session_end(0)==0);}

/* H1 (in time), H4 (the request), LT28 (the viewer's Off), the heartbeat */
static char alive_line[400];static volatile int alive_seen;
static void alive_capture(const char *b,size_t n){
 if(n<sizeof alive_line&&memmem(b,n," life: alive",12)&&!__atomic_load_n(&alive_seen,__ATOMIC_ACQUIRE)){memcpy(alive_line,b,n);alive_line[n]=0;__atomic_store_n(&alive_seen,1,__ATOMIC_RELEASE);}
}
static uint64_t alive_clock;static uint64_t alive_fake(void){return __atomic_load_n(&alive_clock,__ATOMIC_ACQUIRE);}
static int alive_got(void){return __atomic_load_n(&alive_seen,__ATOMIC_ACQUIRE);}
static void alive_seams(void){__atomic_store_n(&alive_seen,0,__ATOMIC_RELEASE);__atomic_store_n(&alive_clock,1000,__ATOMIC_RELEASE);ub_log_test_stall=alive_capture;ub_test_ctl_now=alive_fake;}
static void h1_in_time(void){
 unsigned char rec[8];uint64_t took;
 CASE("H1 in time");
 srv_mode(S_ANSWER);srv_hint(hint_of("/mnt/usb/sub/mem.srt",0,1));srv_clear();
 start_pre=alive_seams;start();CHECK(wait_until(link_ready,3000));
 CHECK(open_at(UB_DEFAULT_SRT,&took)==0&&took<1500);
 CHECK(!strcmp(fe.path,"/mnt/usb/sub/mem.srt")&&fe.sync_ms==2250);          /* the remembered file with its D */
 play_read(rec);
 CHECK((signed char)rec[0]==-5&&rec[2]==1&&rec[3]==2&&rec[4]==0&&rec[5]==0);   /* the start bytes; b5: the viewer's Off */
 ub_test_ctl_lock();CHECK(!display_intent()&&atomic_read(&bd.display_known));ub_test_ctl_unlock();
 CHECK(lane_on());
 pthread_mutex_lock(&sm);
 CHECK(S.n>=1&&S.log[S.n-1].gen==1&&S.log[S.n-1].flags==UB_BDPLAY_HINT_F_OPEN);   /* the claim: Open evidence for gen 1 */
 for(unsigned i=0;i+1<S.n&&i<64;i++)CHECK(S.log[i].gen==0&&!S.log[i].flags);      /* before it only READY's refresh (gen 0) */
 pthread_mutex_unlock(&sm);
 /* the heartbeat names the link */
 CHECK(wait_until(committed,3000));   /* the live turns anchored the period at the fake 1000 */
 __atomic_store_n(&alive_clock,1000+UB_CTL_ALIVE_MS,__ATOMIC_RELEASE);ub_ctl_wake();
 CHECK(wait_until(alive_got,3000)&&strstr(alive_line,", link engage ready, log lost "));
 session_end();stop();ub_log_test_stall=0;ub_test_ctl_now=0;
}
/* H1 (late): decided without the hint at 1500 ms; the late hint switches the lane, never the Open */
static void h1_late(void){
 unsigned char before[8],rec[8];uint64_t took;int starts;
 CASE("H1 late");
 srv_mode(S_HOLD);srv_hint(hint_of("/mnt/usb/sub/mem.srt",0,1));srv_clear();
 start();CHECK(wait_until(link_ready,3000));
 play_read(before);
 CHECK(open_at(UB_DEFAULT_SRT,&took)==0&&took>=1450&&took<5000);   /* the H1 bound, from both sides */
 CHECK(!strcmp(fe.path,UB_DEFAULT_SRT));                          /* no autoload */
 play_read(rec);CHECK(!memcmp(rec,before,8));                     /* play_dat untouched */
 CHECK(!lane_on());                                               /* D10: off until a hint */
 ub_test_ctl_lock();CHECK(display_intent()&&!bd.hint_autoload[0]&&!bd.sync_memory.active);ub_test_ctl_unlock();   /* b5 as stock left it */
 CHECK(wait_until(committed,3000));starts=fe.starts;
 srv_mode(S_ANSWER);                                              /* the hint arrives late */
 CHECK(wait_until(lane_on,3000));
 usleep(100000);
 CHECK(fe.starts==starts&&!strcmp(fe.path,UB_DEFAULT_SRT));       /* the decided Open stays */
 play_read(rec);CHECK(!memcmp(rec,before,8));
 session_end();stop();
}
/* An Open with its hint whose probe outlasts the hook's wait: given up before its decision, so its start bytes
 * never reach play_dat (they are written only at the decision) */
static void slow_probe(const char *p){(void)p;usleep(400000);}
static void slow_seams(void){fe.on_probe=slow_probe;ub_life_test_open_wait(200);}
static void h1_abandoned(void){
 unsigned char before[8],rec[8];uint64_t took;
 CASE("H1 abandoned");
 srv_mode(S_ANSWER);srv_hint(hint_of(0,0,1));srv_clear();
 start_pre=slow_seams;start();CHECK(wait_until(link_ready,3000));
 play_read(before);
 CHECK(open_at(UB_DEFAULT_SRT,&took)==3);
 usleep(600000);                                          /* the probe's late result dropped */
 play_read(rec);CHECK(!memcmp(rec,before,8)&&!fe.starts);
 session_end();stop();fe.on_probe=0;ub_life_test_open_wait(0);
}
/* H5: the hint in time but no file to open (sub.srt unreadable): decided "no engine"; play_dat keeps the player's own
 * position and size (the hint's -5 and 1 would be a height no file uses), the other start bytes are written */
static void h5_no_file(void){
 unsigned char rec[8]={0,0,2,0,0,1,0,0};uint64_t took;int fd;
 CASE("H5 no file");
 srv_mode(S_ANSWER);srv_hint(hint_of(0,0,1));srv_clear();
 start();CHECK(wait_until(link_ready,3000));
 fd=open(play_path,O_WRONLY|O_TRUNC);CHECK(fd>=0&&write(fd,rec,8)==8);close(fd);   /* the player's own: position 0, Large */
 fe.refuse="sub.srt";
 CHECK(open_at(UB_DEFAULT_SRT,&took)==3&&took<1500&&!fe.starts);
 play_read(rec);
 CHECK(rec[0]==0&&rec[2]==2);                                     /* the player's position and size */
 CHECK(rec[3]==0&&rec[4]==0&&rec[5]==0);                          /* the hint's sync and code; b5: the viewer's Off */
 fe.refuse=0;session_end();stop();play_reset();
}
/* H3: the module switched off: decided at once without the hint */
static void h3_off(void){
 uint64_t took;
 CASE("H3 off");
 srv_mode(S_UNAVAILABLE);srv_hint(hint_of("/mnt/usb/sub/mem.srt",1,1));srv_clear();
 start();CHECK(wait_until(link_ready,3000));
 CHECK(open_at(UB_DEFAULT_SRT,&took)==0&&took<1000&&!strcmp(fe.path,UB_DEFAULT_SRT)&&!lane_on());
 session_end();stop();
}
/* H4: the pending slot (a newer Open's claim while the older one's query is in flight), an answer of another
 * generation, the query over a new engage incarnation */
static int open_rc2;static uint64_t open_took2;
static void *open2(void *u){(void)u;open_rc2=open_at("/mnt/usb/sub/sub.srt",&open_took2);return 0;}
static int pend1(void){int r;ub_test_ctl_lock();r=bd.hint.pend&&bd.hint.pend_gen==1&&bd.hint.ticket&&bd.hint.flight_gen==0;ub_test_ctl_unlock();return r;}
static int gen1_claimed(void){int r=0;pthread_mutex_lock(&sm);for(unsigned k=0;k<S.n&&k<64;k++)if(S.log[k].gen==1&&S.log[k].flags)r=1;pthread_mutex_unlock(&sm);return r;}
static int gen2_asked(void){int r=0;pthread_mutex_lock(&sm);for(unsigned k=0;k<S.n&&k<64;k++)if(S.log[k].gen==2&&S.log[k].flags)r=1;pthread_mutex_unlock(&sm);return r;}
static void h4(void){
 uint64_t took;pthread_t t;unsigned i;
 CASE("H4 pending");
 srv_mode(S_HOLD);srv_hint(hint_of("/mnt/usb/sub/mem.srt",1,1));srv_clear();
 start();CHECK(wait_until(link_ready,3000));              /* READY's refresh (gen 0) is the flight, held by BUSY */
 for(i=0;i<300&&!srv_n();i++)usleep(2000);
 ub_life_test_open_wait(4000);
 CHECK(!pthread_create(&t,0,open2,0));                    /* gen 1's claim waits in the pending slot */
 CHECK(wait_until(pend1,3000));
 CHECK(open_at("/mnt/usb/sub/sub.srt",&took)==0&&took>=1450);   /* gen 2's claim replaces it; decided without a hint */
 pthread_join(t,0);CHECK(open_rc2==3);                    /* the older Open invalidated */
 pthread_mutex_lock(&sm);
 for(i=0;i<S.n&&i<64;i++)CHECK(S.log[i].gen==0&&!S.log[i].flags);   /* only the flight went out */
 pthread_mutex_unlock(&sm);
 srv_mode(S_ANSWER);
 CHECK(wait_until(gen2_asked,3000));                      /* the flight answered, then the pending request */
 pthread_mutex_lock(&sm);
 for(i=0;i<S.n&&i<64;i++)CHECK(S.log[i].gen!=1);          /* the replaced one never */
 CHECK(S.n>=2&&S.n<=64&&S.log[S.n-1].gen==2&&S.log[S.n-1].flags==UB_BDPLAY_HINT_F_OPEN);
 pthread_mutex_unlock(&sm);
 ub_life_test_open_wait(0);
 session_end();stop();
 /* an answer that echoes another generation is no hint: decided at once without it */
 CASE("H4 stale");
 srv_mode(S_STALE);srv_clear();
 start();CHECK(wait_until(link_ready,3000));
 CHECK(open_at(UB_DEFAULT_SRT,&took)==0&&took<1000&&!strcmp(fe.path,UB_DEFAULT_SRT));
 session_end();stop();
 /* a new engage incarnation while the claim's query is held: the bus asks it again there, answered in time */
 CASE("H4 reconnect");
 srv_mode(S_HOLD);srv_hint(hint_of("/mnt/usb/sub/mem.srt",1,1));srv_clear();
 start();CHECK(wait_until(link_ready,3000));
 CHECK(!pthread_create(&t,0,open2,0));
 for(i=0;i<300&&!srv_n();i++)usleep(2000);
 pthread_mutex_lock(&sm);S.reopen=1;S.mode=S_ANSWER;pthread_mutex_unlock(&sm);
 pthread_join(t,0);
 CHECK(open_rc2==0&&open_took2<1500&&!strcmp(fe.path,"/mnt/usb/sub/mem.srt"));
 CHECK(gen1_claimed());                                    /* the replacement saw the gen-1 claim (re-issued or pending) */
 session_end();stop();
}
/* LT28: stock holds play_dat's lock at the decision: the Open is decided, play_dat left as it was, the intent from
 * the hint (visibility does not depend on play_dat) */
static void lt28_flock(void){
 unsigned char before[8],rec[8];uint64_t took;int lf;
 CASE("LT28 flock");
 srv_mode(S_ANSWER);srv_hint(hint_of(0,0,1));srv_clear();   /* the viewer left this disc Off; play_dat b5 is 1 */
 start();CHECK(wait_until(link_ready,3000));
 play_read(before);
 lf=open(lock_path,O_RDWR|O_CREAT,0600);CHECK(lf>=0&&!flock(lf,LOCK_EX));
 CHECK(open_at(UB_DEFAULT_SRT,&took)==0&&took<1500);
 play_read(rec);CHECK(!memcmp(rec,before,8));
 ub_test_ctl_lock();CHECK(!display_intent()&&atomic_read(&bd.display_known));ub_test_ctl_unlock();   /* the hint's Off */
 flock(lf,LOCK_UN);close(lf);
 session_end();stop();
}
int main(void){
 picker_world();
 char dir[]="/tmp/ub820-hint-XXXXXX";
 CHECK(mkdtemp(dir)!=0);
 snprintf(play_path,sizeof play_path,"%s/play",dir);snprintf(lock_path,sizeof lock_path,"%s/lock",dir);
 bus_test_setup();
 {pthread_t st;CHECK(!pthread_create(&st,0,srv_main,0));
  h1_in_time();h1_late();h1_abandoned();h5_no_file();h3_off();h4();lt28_flock();
  /* X1: every bus call the controller made, none with a lock held */
  CASE("X1");CHECK(x1_calls>100&&!x1_bad);
  /* X2: no bus call came from another thread (hooks, the io thread, the presenter's) ... */
  CASE("X2");CHECK(!bus_defects);
  /* ... and the owner check is live: a call from the test thread is caught */
  start();CHECK(wait_until(link_ready,3000));ub_test_ctl_bus_poke();CHECK(bus_defects==1);bus_defects=0;stop();
  pthread_mutex_lock(&sm);S.stop=1;pthread_mutex_unlock(&sm);pthread_join(st,0);}
 unlink(play_path);unlink(lock_path);rmdir(dir);
 return bus_test_end("hint_test","H1 in time, late and abandoned, H5 no file, H3 off, H4 pending, stale and reconnect, LT28 flock, the heartbeat's link, X1 no bus call under a lock, X2 one owner thread");
}
