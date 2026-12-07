/* The STYLE pair, with Helper, host only:
 * the real controller loop (ub_ctl_main on its thread, its engage.sock client's real code, subscribed to the STYLE
 * topic) against engage faked in a process of its own on the real bus server (tests/hosts/bdplay/engage_fake.h),
 * which publishes STYLE snapshots whose look is a blob of its own. What the controller hands TEXT is read
 * in TEXT's inbox (text_mode.h ub_text_style_in), as TEXT's producer adopts it. Cases:
 *   P1  a snapshot with a look: read from engage's blob and handed as one pair (epoch, generation, Classic's size and
 *       height, the look's bytes)
 *   P2  an all-zero look ref: handed as no look (Classic)
 *   P3  a snapshot whose blob is gone (replaced meanwhile): nothing handed, the pair TEXT has stays, the controller
 *       waits (dump "waiting"), logged once; the newer snapshot is handed
 *   P4  the same (epoch, generation) seen again (a resumed link sends the snapshot again): not handed twice
 *   P5  a new engage incarnation: its epoch, generation 1 again, handed (another key)
 *   P6  TEXT installs the newest pair at its producer's step, Classic's size with it (never one generation's look
 *       with another's size)
 * Time is real; every wait is a predicate with a bound. */
#define _GNU_SOURCE
#define UB_HOST_TEST 1
#include <pthread.h>
static char play_path[160],lock_path[160];
#define UB_PLAY_DAT play_path
#define UB_PLAY_LOCK lock_path
#include "tests/hosts/bdplay/bdplay_units.h"
#include "tests/hosts/bdplay/picker_world.h"
#include "fake_engine.h"
#include "tests/platform/bus/bus_test.h"
#include "tests/hosts/bdplay/engage_fake.h"
#include "tests/platform/log/log_demux.h"
void ub_test_link(int on);

int UFS_OpenDir(const char *path,uint32_t *h){(void)path;(void)h;return -1;}
int UFS_ReadDir(uint32_t h,void *p,void **res){(void)h;(void)p;(void)res;return -1;}
int UFS_CloseDir(uint32_t h){(void)h;return 0;}
static uint64_t ms_now(void){uint64_t n=0;(void)ub_payload_now_ms(&n);return n;}
static uint32_t clock_v=1;static unsigned char loaded_v;
static void engage_born(void){bus_write_engage_lock(getpid());}
static pthread_t ctl_t;
static int wait_until(int (*pred)(void),unsigned ms){uint64_t end=ms_now()+ms;while(ms_now()<end){if(pred())return 1;usleep(2000);}return pred();}
static int link_ready(void){int r;ub_test_ctl_lock();r=bd.link_state==UB_BUS_LINK_READY;ub_test_ctl_unlock();return r;}
/* TEXT's inbox: what the controller handed last */
static uint32_t in_seq(void){uint32_t s;pthread_mutex_lock(&ub_text_style_in.lock);s=ub_text_style_in.seq;pthread_mutex_unlock(&ub_text_style_in.lock);return s;}
static uint32_t want_gen,want_epoch_hi;
static int handed(void){
 int r;pthread_mutex_lock(&ub_text_style_in.lock);
 r=ub_text_style_in.generation==want_gen&&(ub_text_style_in.epoch&0xf0000000u)==want_epoch_hi;
 pthread_mutex_unlock(&ub_text_style_in.lock);return r;
}
static uint32_t seen_gen;
static int style_seen(void){int r;ub_test_ctl_lock();r=bd.style.t.generation==seen_gen;ub_test_ctl_unlock();return r;}
static int waiting(void){int r;ub_test_ctl_lock();r=(int)bd.style.want;ub_test_ctl_unlock();return r;}
static int log_has(const char *what){
 static char log[1<<18];
 (void)ub_test_log_channel(UB_LOG_FILE,"life",log,sizeof log);
 return strstr(log,what)!=0;
}
static void start(void){
 struct ub_api a={0};a.clock=&clock_v;a.loaded=&loaded_v;
 ub_test_bind(&a);ub_test_reset();fe_use();loaded_v=0;
 ub_test_ctl_lock();bd.first_done=1;ub_test_ctl_unlock();
 ef_init();ef_lock();ef->hint_mode=EF_OK;ef_unlock();
 ef_on_birth=engage_born;ef_spawn();
 ub_test_link(1);
 CHECK(!pthread_create(&ctl_t,0,ub_ctl_main,0));
 CHECK(wait_until(link_ready,5000));
}
static void stop(void){ub_test_ctl_thread_stop(ctl_t);ub_test_ctl_threaded(0);ef_end();}

static const char L1[]="# a look\npreset = yellow\n",L2[]="preset = cinema-box\n[style]\ntext.brightness = 70%\n";
int main(void){
 char dir[]="/tmp/ub820-style-pair-XXXXXX";uint32_t s0,g;
 picker_world();
 CHECK(mkdtemp(dir)!=0);
 snprintf(play_path,sizeof play_path,"%s/play",dir);snprintf(lock_path,sizeof lock_path,"%s/lock",dir);
 bus_test_setup();
 start();
 /* P1: a look, read from engage's blob, handed as one pair */
 CASE("P1");
 want_epoch_hi=0xe0000000u;want_gen=ef_style_set(L1,125,6,0);CHECK(want_gen);
 CHECK(wait_until(handed,3000));
 pthread_mutex_lock(&ub_text_style_in.lock);
 CHECK(ub_text_style_in.n==sizeof L1-1&&!memcmp(ub_text_style_in.look,L1,sizeof L1-1)&&ub_text_style_in.font_percent==125);
 pthread_mutex_unlock(&ub_text_style_in.lock);
 ub_test_ctl_lock();CHECK(bd.style.have&&bd.style.pos==6&&!bd.style.want);ub_test_ctl_unlock();
 /* P2: no look document (all-zero ref): Classic */
 CASE("P2");
 want_gen=ef_style_set(0,122,-8,0);CHECK(want_gen&&wait_until(handed,3000));
 pthread_mutex_lock(&ub_text_style_in.lock);CHECK(ub_text_style_in.n==0&&ub_text_style_in.font_percent==122);pthread_mutex_unlock(&ub_text_style_in.lock);
 /* P3: the blob of a snapshot replaced meanwhile is gone: nothing handed, the controller waits; the newer one is handed */
 CASE("P3");
 want_gen=ef_style_set(L2,122,-8,0);CHECK(want_gen&&wait_until(handed,3000));
 s0=in_seq();
 g=ef_style_set(L1,130,0,1);CHECK(g);
 CHECK(wait_until(waiting,3000));
 {uint64_t now=0;(void)ub_payload_now_ms(&now);   /* its retry due now (the throttle's time passed): read again, gone again */
  ub_test_ctl_lock();CHECK(bd.style.retry_at);bd.style.retry_at=(uint32_t)now-1u;style_step();CHECK(bd.style.retry_at&&bd.style.want);ub_test_ctl_unlock();}
 CHECK(in_seq()==s0&&waiting());
 pthread_mutex_lock(&ub_text_style_in.lock);CHECK(ub_text_style_in.generation==want_gen&&ub_text_style_in.n==sizeof L2-1);pthread_mutex_unlock(&ub_text_style_in.lock);
 CHECK(log_has("not readable (replaced meanwhile?); the look TEXT has stays"));
 want_gen=ef_style_set(L1,130,0,0);CHECK(want_gen==g+1u&&wait_until(handed,3000)&&in_seq()==s0+1u&&!waiting());
 /* P4: the same snapshot again (a resumed link resends it): not handed twice */
 CASE("P4");
 s0=in_seq();
 {uint8_t b[UB_STYLE_TOPIC_BYTES];ub_test_ctl_lock();ub_style_topic_put(b,&bd.style.t);style_event(UB_STYLE_TOPIC,b,sizeof b);style_step();ub_test_ctl_unlock();}
 CHECK(in_seq()==s0&&!waiting());
 /* P5: a new engage incarnation: generation 1 of another epoch, handed */
 CASE("P5");
 ef_restart();CHECK(wait_until(link_ready,5000));
 want_epoch_hi=0xe0000000u;want_gen=ef_style_set(L2,140,3,0);CHECK(want_gen==1u&&wait_until(handed,5000));
 pthread_mutex_lock(&ub_text_style_in.lock);CHECK(ub_text_style_in.epoch==(0xe0000000u|1u));pthread_mutex_unlock(&ub_text_style_in.lock);
 /* P5b: the same generation number of another epoch is another pair (the key is both) */
 s0=in_seq();
 {struct ub_style_topic t;uint8_t b[UB_STYLE_TOPIC_BYTES];
  ub_test_ctl_lock();t=bd.style.t;t.epoch^=0x00010000u;memset(&t.look,0,sizeof t.look);t.known|=1u;ub_style_topic_put(b,&t);style_event(UB_STYLE_TOPIC,b,sizeof b);style_step();ub_test_ctl_unlock();}
 CHECK(in_seq()==s0+1u);
 want_gen=ef_style_set(L2,140,3,0);CHECK(want_gen==2u&&wait_until(handed,5000));   /* engage's own next one */
 /* P7: a new engage's snapshot before its view of the stick (look not read, no ref) is not "no look": the pair TEXT
  * has stays; its first snapshot with the look read is handed */
 CASE("P7");
 s0=in_seq();
 ef_lock();ef->style_unknown=1;ef_unlock();
 g=ef_style_set(0,122,-8,0);CHECK(g);
 seen_gen=g;CHECK(wait_until(style_seen,3000));   /* the snapshot arrived */
 ub_test_ctl_lock();CHECK(bd.style.t.generation==g&&!bd.style.want);ub_test_ctl_unlock();
 CHECK(in_seq()==s0);
 ef_lock();ef->style_unknown=0;ef_unlock();
 want_gen=ef_style_set(0,122,-8,0);CHECK(want_gen==g+1u&&wait_until(handed,3000)&&in_seq()==s0+1u);
 want_gen=ef_style_set(L2,140,3,0);CHECK(wait_until(handed,3000));
 /* P8: a pending snapshot is read from the engage that published it, even after another READY named another server
  * (white box: a newer generation naming the same document, the link's server changed meanwhile) */
 CASE("P8");
 s0=in_seq();
 {struct ub_bus_peer real;
  ub_test_ctl_lock();
  real=bd.link_server;bd.style.t.generation+=1000u;bd.style.want=1;bd.style.retry_at=0;bd.style.peer=real;
  bd.link_server.pid+=1u;style_step();bd.link_server=real;
  CHECK(!bd.style.want);
  ub_test_ctl_unlock();}
 CHECK(in_seq()==s0+1u);
 want_gen=ef_style_set(L2,140,3,0);CHECK(wait_until(handed,3000));
 /* P6: the producer installs the newest pair, the look and Classic's size of one generation */
 CASE("P6");
 ub_text_look_adopt();
 CHECK(ub_text_p.look_generation==6u&&ub_text_p.look_n==sizeof L2-1&&ub_text_p.look_fp==140&&!memcmp(ub_text_p.look,L2,sizeof L2-1));
 CHECK(ub_text_ctl.look_generation==6u&&ub_text_ctl.look_epoch==(0xe0000000u|1u));
 stop();
 CASE("X2");CHECK(!bus_defects);
 unlink(play_path);unlink(lock_path);rmdir(dir);
 return bus_test_end("text_style_pair_test","P1 a look read from engage's blob and handed as one pair, P2 no look (Classic), P3 a replaced "
                     "snapshot's blob gone: the pair TEXT has stays and the newer one is handed, P4 the same key not handed twice, P5 a new "
                     "engage incarnation's generation 1 handed, P6 the producer installs the newest pair whole, P7 a new engage's snapshot before its look was read keeps the pair, P8 a pending snapshot read from its own publisher");
}
