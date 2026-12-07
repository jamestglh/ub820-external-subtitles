/* Drive the actual backend clock worker and real UDS source. Playback events
 * are synthetic; no firmware, media or device is accessed. */
#define _GNU_SOURCE
#define UB_HOST_TEST 1
#define UB_PC_SOURCE_PEER "precision_idle_integration_test"
#define UB_PC_CLIENT_PEER "precision_idle_integration_test"
static char idle_socket[80];
#define UB_PC_SOCKET_NAME idle_socket
#include "platform/bus/clock/precision_transport.h"
static int tracked_step(struct ub_pc_client *,uint64_t,int,uint32_t,uint64_t *);
#define ub_pc_client_step tracked_step
#include "tests/hosts/bdplay/bdplay_units.h"
#include "tests/hosts/bdplay/picker_world.h"
#undef ub_pc_client_step
#include <assert.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/wait.h>

static unsigned iterations;
static uint32_t fake_clock=10;
static unsigned char loaded;
struct idle_shared {unsigned calls;int paused;uint32_t generation;};
static struct idle_shared *shared;
static int event;
static int tracked_step(struct ub_pc_client *c,uint64_t nonce,int active,uint32_t coarse,uint64_t *ticks){
 __atomic_add_fetch(&iterations,1,__ATOMIC_RELEASE);
 return ub_pc_client_step(c,nonce,active,coarse,ticks);
}
static unsigned count(unsigned *p){return __atomic_load_n(p,__ATOMIC_ACQUIRE);}
static int getter(uint32_t words[2]){
 __atomic_add_fetch(&shared->calls,1,__ATOMIC_RELEASE);words[0]=10*45000+12345;words[1]=0;return 0;
}
static int paused(uint32_t *generation){
 *generation=__atomic_load_n(&shared->generation,__ATOMIC_ACQUIRE);
 return __atomic_load_n(&shared->paused,__ATOMIC_ACQUIRE);
}
static void pause_event(int value){
 uint64_t one=1;__atomic_store_n(&shared->paused,value,__ATOMIC_RELEASE);
 __atomic_add_fetch(&shared->generation,1,__ATOMIC_RELEASE);assert(write(event,&one,sizeof one)==sizeof one);
}
int UFS_OpenDir(const char *path,uint32_t *h){(void)path;(void)h;return -1;}
int UFS_ReadDir(uint32_t h,void *p,void **res){(void)h;(void)p;(void)res;return -1;}
int UFS_CloseDir(uint32_t h){(void)h;return 0;}
static void wait_more(unsigned *value,unsigned before){
 for(unsigned i=0;i<500&&count(value)<=before;i++)usleep(2000);
 assert(count(value)>before);
}
static void assert_quiet(void){
 usleep(120000);unsigned loops=count(&iterations),calls=count(&shared->calls);
 usleep(120000);assert(count(&iterations)==loops);assert(count(&shared->calls)==calls);
}
int main(void){
 picker_world();
 pthread_t worker_thread;pid_t server;int status;
 snprintf(idle_socket,sizeof idle_socket,"ub820.idle.integration.%u",(unsigned)getpid());
 shared=mmap(0,sizeof(*shared),PROT_READ|PROT_WRITE,MAP_SHARED|MAP_ANONYMOUS,-1,0);
 assert(shared!=MAP_FAILED);memset(shared,0,sizeof(*shared));event=eventfd(0,EFD_NONBLOCK|EFD_CLOEXEC);assert(event>=0);
 server=fork();assert(server>=0);if(!server){ub_precision_source_serve(getter,paused,event);_exit(2);}
 struct ub_api a={0};a.clock=&fake_clock;a.loaded=&loaded;
 ub_test_bind(&a);ub_test_reset();
 ub_clock_precision(1);   /* the start-up hint allowed the lane (precision=1) */
 assert(!pthread_create(&worker_thread,0,ub_clock_main,0));wait_more(&iterations,0);assert_quiet();assert(!count(&shared->calls));
 /* PGS shows a .sup: the display is the controller's intent for its binding (the PGS worker's flag before
  * the one presenter). The firmware's Set_DisplayMode (OPTIONS) turning it on must wake the precision worker
  * itself, with no Draw in between: while paused no Draw comes
  * at all */
 ub_test_ctl_lock();ub_test_playback();ck.precision_native_seen=1;assert(!ub_payload_now_ms(&ck.precision_native_ms));bd.eng=&ub_engine_pgs;ub_test_ctl_unlock();
 pthread_mutex_lock(&ub_pgs_ctl.lock);ub_pgs_ctl.want=1;pthread_mutex_unlock(&ub_pgs_ctl.lock);bd.pres_shown=0;
 unsigned before=count(&shared->calls);assert(!ub_hook_set_display(0));wait_more(&shared->calls,before);
 pause_event(1);assert_quiet(); /* no heartbeat or periodic query needed */
 before=count(&shared->calls);pause_event(0);wait_more(&shared->calls,before); /* source event alone resumes */
 assert(!ub_hook_set_display(1));assert_quiet();
 for(unsigned i=0;i<4;i++){
  before=count(&shared->calls);assert(!ub_hook_set_display(0));wait_more(&shared->calls,before);
  assert(!ub_hook_set_display(1));assert_quiet();
 }
 assert(!pthread_cancel(worker_thread));pthread_join(worker_thread,0);
 close(ub_precision_wake_fd(&cks.precision_wake));close(event);
 assert(!kill(server,SIGTERM));assert(waitpid(server,&status,0)==server);munmap(shared,sizeof(*shared));
 puts("precision_idle_integration_test passed: actual worker blocks on Off/pause and wakes on display events (PGS display On) and source events");return 0;
}
