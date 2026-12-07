/* The real controller thread: Draw never waits for its UFS I/O; a natural Open waits for its decision (the
 * scan is the io thread's); the controller publishes nothing through files (bdplay.sock). */
#define _GNU_SOURCE
#define UB_HOST_TEST 1
#include <stdio.h>
#define usleep test_usleep
#include "tests/hosts/bdplay/bdplay_units.h"
#include "tests/hosts/bdplay/picker_world.h"
#include "tests/hosts/bdplay/hint_fixture.h"
#undef usleep
#include "fake_engine.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <errno.h>

static pthread_mutex_t sync_mutex=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed=PTHREAD_COND_INITIALIZER;
static int ufs_entered,ufs_release,stop_worker,draw_done,draw_rc;
static uint32_t clock_value=1;
static unsigned char loaded_value=1;

static void wait_for(int *flag) {
 struct timespec deadline;clock_gettime(CLOCK_REALTIME,&deadline);deadline.tv_sec+=3;
 pthread_mutex_lock(&sync_mutex);
 while(!*flag){int rc=pthread_cond_timedwait(&changed,&sync_mutex,&deadline);assert(!rc);}
 pthread_mutex_unlock(&sync_mutex);
}
static void set_flag(int *flag) {
 pthread_mutex_lock(&sync_mutex);*flag=1;pthread_cond_broadcast(&changed);pthread_mutex_unlock(&sync_mutex);
}
int test_usleep(unsigned int usec) {
 if(usec==200000||usec==20000){   /* the worker's tick (20 ms while a file is read) */
  pthread_mutex_lock(&sync_mutex);int stop=stop_worker;pthread_mutex_unlock(&sync_mutex);
  if(stop)pthread_exit(0);
 }
 struct timespec delay={usec/1000000,(long)(usec%1000000)*1000};nanosleep(&delay,0);return 0;
}
int UFS_OpenDir(const char *path,uint32_t *handle){(void)path;*handle=1;return 0;}
int UFS_ReadDir(uint32_t handle,void *record,void **result){
 (void)handle;(void)record;pthread_mutex_lock(&sync_mutex);ufs_entered=1;pthread_cond_broadcast(&changed);
 while(!ufs_release)pthread_cond_wait(&changed,&sync_mutex);
 pthread_mutex_unlock(&sync_mutex);*result=0;return 0;
}
int UFS_CloseDir(uint32_t handle){(void)handle;return 0;}
static void *draw(void *unused){(void)unused;draw_rc=ub_hook_draw(1);set_flag(&draw_done);return 0;}

/* the controller's sleep (a poll on its eventfd): the end of the test stops it there */
static void worker_sleeps(int started,int timeout_ms){
 (void)started;(void)timeout_ms;
 pthread_mutex_lock(&sync_mutex);int stop=stop_worker;pthread_mutex_unlock(&sync_mutex);
 if(stop)pthread_exit(0);
}
static int open_rc=-1;static int open_done;
static void *open_hook(void *path){open_rc=ub_hook_open((const char *)path);set_flag(&open_done);return 0;}
int main(void){
 picker_world();
 struct ub_api bindings={0};struct ub_sub_state published;pthread_t worker_tid,draw_tid,open_tid;
 bindings.clock=&clock_value;bindings.loaded=&loaded_value;
 ub_test_bind(&bindings);ub_test_reset();fe_use();loaded_value=0;
 /* engage's start-up hint for this process: nothing to hand over (flags 0) */
 hint_fixture(0,0,0,0);
 /* The startup scan blocks in UFS while Draw finishes normally: Draw never waits for the controller. */
 ub_test_ctl_slept=worker_sleeps;
 assert(!pthread_create(&worker_tid,0,ub_ctl_main,0));wait_for(&ufs_entered);
 assert(!pthread_create(&draw_tid,0,draw,0));wait_for(&draw_done);pthread_join(draw_tid,0);
 assert(draw_rc==3);   /* no engine yet: as stock without a file */
 /* A natural Open while the scan blocks (on the io thread):
  * the hook waits for the decision, bounded; the scan's result belongs to another playback. */
 uint32_t old_epoch=bd.state.epoch,epoch=old_epoch;
 assert(!pthread_create(&open_tid,0,open_hook,"/mnt/usb/sub/new.srt"));
 for(unsigned i=0;i<3000&&ub_life_play_gen()==0;i++){struct timespec d={0,1000000};nanosleep(&d,0);}
 assert(ub_life_play_gen()==1&&!open_done);   /* admitted, waiting */
 set_flag(&ufs_release);wait_for(&open_done);pthread_join(open_tid,0);
 assert(open_rc==0);
 draw_done=0;assert(!pthread_create(&draw_tid,0,draw,0));wait_for(&draw_done);pthread_join(draw_tid,0);
 ub_test_clock_pump();   /* the clock thread takes the Draw's second */
 assert(draw_rc==0 && fe.coarse_calls==1);   /* the engine's coarse clock */
 /* the scan's list was not published into the new playback; its epoch is the new one's */
 for(unsigned i=0;i<3000;i++){ub_test_refresh(&published);if(published.cat_result==UB_STALE)break;struct timespec d={0,1000000};nanosleep(&d,0);}
 epoch=published.epoch;
 assert(published.cat_result==UB_STALE && published.count==0 && !published.cat_rev && epoch!=old_epoch);
 set_flag(&stop_worker);ub_ctl_wake();pthread_join(worker_tid,0);
 /* Invalid requests do not replace the last published directory. */
 char before[UB_PATH_BYTES];copy(before,bd.state.dir,sizeof before);
 ub_test_ctl_lock();assert(catalogue("/etc")==UB_BAD_PATH);assert(equal(before,bd.state.dir));ub_test_ctl_unlock();
 puts("subtitle_backend_test passed: Draw during UFS I/O; a natural Open decided after it; stale scan discarded");
 return 0;
}
