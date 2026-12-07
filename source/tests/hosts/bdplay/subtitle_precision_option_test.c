/* The clock lane's switch: the start-up hint's precision_on, published by the
 * controller (ub_clock_precision) and read by the clock thread at every pass. Off (no hint yet, or the module
 * option precision=0): the clock thread runs on the firmware's whole seconds with no clock lane client step; a
 * hint that turns it on later starts the client loop on the running thread, without a restart, and one that turns
 * it off again stops it. The thread opens no file. */
#define _GNU_SOURCE
#define UB_HOST_TEST 1
#define UB_PC_SOURCE_PEER "subtitle_precision_option_test"
#define UB_PC_CLIENT_PEER "subtitle_precision_option_test"
static char option_socket[80];
#define UB_PC_SOCKET_NAME option_socket
#include "platform/bus/clock/precision_transport.h"
static int tracked_step(struct ub_pc_client *,uint64_t,int,uint32_t,uint64_t *);
#define ub_pc_client_step tracked_step
#include "tests/hosts/bdplay/bdplay_units.h"
#include "tests/hosts/bdplay/picker_world.h"
#undef ub_pc_client_step
#include "fake_engine.h"
#include <assert.h>

static unsigned iterations;
static uint32_t fake_clock=10;
static unsigned char loaded=1;
static int tracked_step(struct ub_pc_client *c,uint64_t nonce,int active,uint32_t coarse,uint64_t *ticks){
 __atomic_add_fetch(&iterations,1,__ATOMIC_RELEASE);return ub_pc_client_step(c,nonce,active,coarse,ticks);
}
int UFS_OpenDir(const char *path,uint32_t *h){(void)path;(void)h;return -1;}
int UFS_ReadDir(uint32_t h,void *p,void **res){(void)h;(void)p;(void)res;return -1;}
int UFS_CloseDir(uint32_t h){(void)h;return 0;}
static unsigned count(unsigned *p){return __atomic_load_n(p,__ATOMIC_ACQUIRE);}
static void setup(void){
 struct ub_api a={0};a.clock=&fake_clock;a.loaded=&loaded;
 ub_test_bind(&a);ub_test_reset();fe_use();bd.eng=&fake_engine;fe.want=1;bd.pres_shown=1;
 ub_test_playback();__atomic_store_n(&iterations,0,__ATOMIC_RELEASE);
}
/* waits (bounded) until the client loop has stepped at least n times more than base */
static int steps_reach(unsigned base,unsigned n){
 for(unsigned i=0;i<1000&&count(&iterations)<base+n;i++)usleep(2000);
 return count(&iterations)>=base+n;
}
int main(void){
 picker_world();
 pthread_t thread;unsigned cases=0,base;
 snprintf(option_socket,sizeof option_socket,"ub820.option.missing.%u",(unsigned)getpid());
 /* No hint yet (D10): the clock thread runs on the firmware's whole seconds alone, with no client step. */
 setup();assert(!atomic_read(&cks.precision_on));
 assert(!pthread_create(&thread,0,ub_clock_main,0));
 /* The firmware's Draw: the clock thread hands the engine the whole second, with no fractional state. */
 assert(!ub_hook_draw(10));
 for(unsigned i=0;i<1000&&!__atomic_load_n(&fe.coarse_calls,__ATOMIC_ACQUIRE);i++)usleep(2000);
 ub_test_ctl_lock();assert(fe.coarse_calls==1&&fe.ticks==450000u&&!ck.precision_valid);ub_test_ctl_unlock();
 assert(!count(&iterations));cases++;
 {struct ub_clock_snap c={0};assert(!ub_clock_read(&c)&&(c.flags&UB_CLK_VALID)&&!(c.flags&UB_CLK_PRECISE)&&c.ticks_lo==450000u);}
 cases++;
 /* A hint with precision_on 1 arrives later: the same running thread starts its client loop (no restart). */
 ub_clock_precision(1);
 assert(steps_reach(0,3));cases++;
 /* precision_on 0 again (the option changed): the client is stopped once, then no further step. */
 ub_clock_precision(0);
 for(unsigned i=0;i<200&&cks.precision_on;i++)usleep(1000);
 usleep(50000);base=count(&iterations);usleep(100000);
 assert(count(&iterations)<=base+1);cases++;
 assert(!pthread_cancel(thread));assert(!pthread_join(thread,0));
 /* The controller publishes it from every hint it takes (its test seam stands in for engage). */
 setup();
 {struct ub_bdplay_hint h;memset(&h,0,sizeof h);h.start_on=-1;h.precision_on=1;
  void ub_test_hint(const struct ub_bdplay_hint *);ub_test_hint(&h);}
 assert(atomic_read(&cks.precision_on)==1);
 {struct ub_bdplay_hint h;memset(&h,0,sizeof h);h.start_on=-1;h.precision_on=0;
  void ub_test_hint(const struct ub_bdplay_hint *);ub_test_hint(&h);}
 assert(!atomic_read(&cks.precision_on));cases++;
 printf("subtitle_precision_option_test passed: %u cases; the lane is off until a hint allows it, a later hint switches the running clock thread\n",cases);
 return 0;
}
