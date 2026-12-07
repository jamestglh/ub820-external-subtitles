/* The picker's listing requests and the one USB lock (B1-B9; with Helper,
 * host only). The real backend runs its requests against a fake libufs tree that encodes the stock facts
 * the picker relies on: UFS_ReadDir's *result is the entry or NULL at the end and
 * is not written on an error; a child past the path limit fails 0xffffd88b, a single-reference reader's
 * cursor already past it, a shared one stuck on it. Busy locks are held by a real flock() holder: another
 * open description of the lock file in this process (flock excludes descriptions, not processes).
 * Deterministic: the backend runs on the test's clock, which moves only by the backend's own
 * usleep() calls (a poll sleeps 10 ms of it), and its LOCK_SH polls pass through picker_flock(), which
 * counts them, checks the gate is free at each, and lets the holder go at a chosen poll. No wall-clock
 * margin decides an outcome. */
#define _GNU_SOURCE
#define UB_HOST_TEST 1
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/file.h>
#include "platform/os/payload_time.h"
/* the backend's clock, sleeps and LOCK_SH polls (declared here, after the system headers, so only the
 * backend's own calls are renamed) */
static uint64_t virt_ms=1000000u;   /* the test's clock (ms); never 0: 0 means "unset" in the backend */
static int picker_now_ms(uint64_t *ms){*ms=virt_ms;return 0;}
static int picker_usleep(useconds_t us){virt_ms+=us/1000u;return 0;}
static int picker_flock(int fd,int op);
#define ub_payload_now_ms picker_now_ms
#define usleep picker_usleep
#define flock picker_flock
#include "tests/hosts/bdplay/bdplay_units.h"
#undef flock
#undef usleep
#undef ub_payload_now_ms
#include "tests/hosts/bdplay/picker_world.h"

#define TREE_MAX 400
static char tree[TREE_MAX][UB_PATH_BYTES];static unsigned tree_n;
static char reading[8][UB_PATH_BYTES];static unsigned cursor[8],open_dirs;
static unsigned opendirs,readdirs;
static int fail_code;              /* the code UFS_ReadDir returns at its fail_at-th call (1-based) */
static unsigned fail_at,fail_times;/* ... for this many calls from there */
static int fail_shared;            /* 0xffffd88b keeps the cursor on the failing entry (a shared slot) */
static int closedir_rc;
static char closedir_fail_dir[UB_PATH_BYTES];   /* this folder's close fails */
static unsigned replug_at_open;    /* this OpenDir re-plugs the disk (another host number) */
static void (*on_open)(const char *path);
static void add(const char *p){assert(tree_n<TREE_MAX);snprintf(tree[tree_n++],UB_PATH_BYTES,"%s",p);}
static void clear(void){tree_n=0;open_dirs=opendirs=readdirs=0;fail_code=0;fail_at=fail_times=0;fail_shared=0;closedir_rc=0;closedir_fail_dir[0]=0;replug_at_open=0;on_open=0;
 picker_disk(0);picker_media_rc=0;__atomic_store_n(&picker_media_calls,0,__ATOMIC_RELAXED);}
int UFS_OpenDir(const char *path,uint32_t *handle){
 unsigned h;int found=!strcmp(path,"/mnt/usb");char want[UB_PATH_BYTES+1];
 opendirs++;
 if(on_open)on_open(path);
 if(replug_at_open&&opendirs==replug_at_open)picker_disk(9);
 snprintf(want,sizeof want,"%s/",path);
 for(unsigned i=0;!found&&i<tree_n;i++)found=!strcmp(tree[i],want);
 if(!found)return (int)0xffffd886u;
 for(h=0;h<8&&reading[h][0];h++){}
 assert(h<8);snprintf(reading[h],UB_PATH_BYTES,"%s",path);cursor[h]=0;*handle=h+1;open_dirs++;
 return 0;
}
/* Is p a direct child of dir (n its length)? 0 no, 1 a file, 2 a folder; its name into name. */
static int child(const char *p,const char *dir,size_t n,char *name){
 char nm[UB_PATH_BYTES];size_t k;int folder;
 if(strncmp(p,dir,n)||p[n]!='/'||!p[n+1])return 0;
 snprintf(nm,sizeof nm,"%s",p+n+1);k=strlen(nm);folder=nm[k-1]=='/';if(folder)nm[--k]=0;
 if(!k||strchr(nm,'/'))return 0;
 if(name)snprintf(name,UB_PATH_BYTES,"%s",nm);
 return folder?2:1;
}
int UFS_ReadDir(uint32_t handle,void *record,void **result){
 unsigned char *r=record;const char *dir=reading[handle-1];size_t n=strlen(dir);unsigned k=++readdirs;
 if(fail_code&&k>=fail_at&&k<fail_at+fail_times){
  *result=(void *)0xdeadbeef;                                   /* B9: written before the error: never read */
  if(fail_code==(int)0xffffd88bu&&!fail_shared)                  /* a single reader's cursor moved past it */
   while(cursor[handle-1]<tree_n&&!child(tree[cursor[handle-1]++],dir,n,0)){}
  return fail_code;
 }
 while(cursor[handle-1]<tree_n){
  char name[UB_PATH_BYTES];int folder=child(tree[cursor[handle-1]++],dir,n,name);
  if(!folder)continue;
  r[10]=folder==2?4:8;snprintf((char *)r+11,0x120-11,"%s",name);*result=record;return 0;
 }
 *result=0;return 0;
}
int UFS_CloseDir(uint32_t handle){int rc=closedir_rc||(closedir_fail_dir[0]&&!strcmp(reading[handle-1],closedir_fail_dir))?-1:0;reading[handle-1][0]=0;open_dirs--;return rc;}
static unsigned seq=1;
static int request(unsigned op,const char *path){
 struct ub_sub_req r;int rc;
 memset(&r,0,sizeof r);r.seq=seq++;r.op=op;r.epoch=0;snprintf(r.path,sizeof r.path,"%s",path);
 ub_test_ctl_lock();rc=process(&r,0);ub_test_ctl_unlock();   /* a listing answers when the io result is taken */
 ub_test_ctl_lock();rc=bd.state.result;ub_test_ctl_unlock();return rc;
}
/* a store job holding usb_owner.lock (LOCK_EX) until holder_release(), or until the request's
 * release_at-th LOCK_SH poll */
static int holder_fd=-1;static unsigned release_at;
static void holder_take(void){holder_fd=open(UB_UFS_LOCK_PATH,O_RDWR);assert(holder_fd>=0&&!flock(holder_fd,LOCK_EX|LOCK_NB));}
static void holder_release(void){if(holder_fd>=0)close(holder_fd);holder_fd=-1;release_at=0;}
/* the request's LOCK_SH polls: how many, any blocking one, any with life_lock held (the
 * request waits for the lock with no lock of the lifecycle held) */
static unsigned sh_polls;static int sh_blocking,sh_gate_held;
static void polls_reset(void){sh_polls=0;sh_blocking=sh_gate_held=0;}
static int picker_flock(int fd,int op){
 if(op&LOCK_SH){
  sh_polls++;
  if(!(op&LOCK_NB))sh_blocking=1;
  if(pthread_mutex_trylock(&lfs.lock))sh_gate_held=1;else pthread_mutex_unlock(&lfs.lock);
  if(release_at&&sh_polls==release_at)holder_release();
 }
 return flock(fd,op);
}
/* the published list before a request: a populated one */
static uint32_t before_count;static char before_first[UB_NAME_BYTES];
static void remember(void){before_count=bd.state.count;snprintf(before_first,sizeof before_first,"%s",bd.state.items[0].name);}
static int unchanged(void){return bd.state.count==before_count&&!strcmp(bd.state.items[0].name,before_first);}
static void populate(void){
 clear();add("/mnt/usb/sub/");add("/mnt/usb/sub/a.srt");add("/mnt/usb/sub/b.srt");
 assert(request(UB_SUB_Q_LIST,"/mnt/usb/sub")==UB_OK&&bd.state.count==3);remember();clear();
}
/* B3, B8: nothing of an earlier candidate is published while a later one is scanned */
static int seen_unchanged=1;
static void check_unchanged(const char *path){(void)path;if(!unchanged()||bd.state.result!=UB_OK)seen_unchanged=0;}

int main(void){
 unsigned cases=0;struct ub_api bindings={0};uint32_t clock_value=1;unsigned char loaded=1;
 bindings.clock=&clock_value;bindings.loaded=&loaded;
 ub_test_bind(&bindings);ub_test_reset();
 picker_world();
 /* B1: the lock held by a store job through the request's 200 ms: busy, the old list kept, no folder
  * opened; one non-blocking poll every 10 ms, from the request's start to its budget, each with the gate
  * free */
 populate();
 {
  uint64_t t0=virt_ms;
  holder_take();polls_reset();
  assert(request(UB_SUB_Q_LIST,"/mnt/usb/sub")==UB_STALE&&strstr(bd.state.message,"USB busy")&&unchanged()&&!opendirs);
  assert(virt_ms-t0==UB_PICK_BUDGET_MS&&sh_polls==UB_PICK_BUDGET_MS/10u+1u&&!sh_blocking&&!sh_gate_held);
  holder_release();cases++;
 }
 /* a lock released within the budget (at the 9th poll, 80 ms in): the request runs */
 {
  holder_take();polls_reset();release_at=9;
  add("/mnt/usb/sub/");add("/mnt/usb/sub/c.srt");
  assert(request(UB_SUB_Q_LIST,"/mnt/usb/sub")==UB_OK&&bd.state.count==2&&sh_polls==9&&holder_fd<0&&!sh_gate_held);cases++;
 }
 /* B2: no lock file (the store has not run): an error, no folder opened; no stick: likewise */
 populate();unlink(UB_UFS_LOCK_PATH);
 assert(request(UB_SUB_Q_LIST,"/mnt/usb/sub")==UB_IO_ERROR&&strstr(bd.state.message,"USB access unavailable")&&!opendirs&&bd.state.count==0);
 {int fd=open(UB_UFS_LOCK_PATH,O_RDWR|O_CREAT,0600);close(fd);}
 populate();picker_media_rc=-1;
 assert(request(UB_SUB_Q_LIST,"/mnt/usb/sub")==UB_IO_ERROR&&strstr(bd.state.message,"No USB stick")&&!opendirs);picker_media_rc=0;cases++;
 /* B3: flat too many -> the fallback folder fails -> the root: one hold and one K0/K1 bracket per slice (one
  * directory each, on the io thread), one publication, the root's list */
 populate();
 for(int i=0;i<70;i++){char p[64];snprintf(p,sizeof p,"/mnt/usb/f%02d.srt",i);add(p);}
 seen_unchanged=1;on_open=check_unchanged;
 assert(request(UB_SUB_Q_LIST_FLAT,"/mnt/usb/Missing")==UB_LIMIT&&!strcmp(bd.state.dir,"/mnt/usb")&&bd.state.count==UB_MAX_ITEMS);
 assert(seen_unchanged&&__atomic_load_n(&picker_media_calls,__ATOMIC_RELAXED)==2u*3u&&opendirs==3);on_open=0;cases++;
 /* B4: start-up: the hint fails, sub/ lists: one publication of sub/ */
 populate();add("/mnt/usb/sub/");add("/mnt/usb/sub/s.srt");
 snprintf(bd.hint_start_dir,sizeof bd.hint_start_dir,"/mnt/usb/Gone");
 seen_unchanged=1;on_open=check_unchanged;
 ub_test_ctl_lock();bd.first_pending=0;worker_first_listing();ub_test_ctl_unlock();
 assert(!bd.first_pending&&bd.state.result==UB_OK&&!strcmp(bd.state.dir,"/mnt/usb/sub")&&bd.state.count==2&&seen_unchanged);on_open=0;
 /* ... a busy lock keeps it pending on the io thread (nothing published, the io thread not asleep in a job):
  * its next attempt 10 ms later lists once the lock is free (stepped io) */
 populate();add("/mnt/usb/sub/");add("/mnt/usb/sub/s.srt");bd.hint_start_dir[0]=0;
 {
  int wait_ms;
  ub_test_io_mode(IO_STEPPED);holder_take();
  ub_test_ctl_lock();bd.first_pending=0;worker_first_listing();ub_test_ctl_unlock();
  assert(ub_io_step(&wait_ms)&&!ub_io_step(&wait_ms)&&wait_ms==(int)UB_IO_ATTEMPT_MS);   /* one busy attempt, then a wait */
  assert(bd.first_pending&&unchanged()&&bd.state.result==UB_OK&&!opendirs);
  holder_release();virt_ms+=UB_IO_ATTEMPT_MS;
  while(ub_io_step(&wait_ms)){}
  assert(!bd.first_pending&&bd.state.count==2&&!strcmp(bd.state.dir,"/mnt/usb/sub"));
  ub_test_io_mode(IO_AUTO);
 }
 /* ... busy past UB_FIRST_PENDING_MS after its first attempt: one busy publication, the old list kept; one
  * non-blocking attempt every 10 ms */
 populate();
 {
  uint64_t t0=virt_ms;
  holder_take();polls_reset();
  ub_test_ctl_lock();bd.first_pending=0;worker_first_listing();ub_test_ctl_unlock();
  assert(!bd.first_pending&&bd.state.result==UB_STALE&&strstr(bd.state.message,"USB busy")&&unchanged()&&!opendirs&&
         virt_ms-t0==UB_FIRST_PENDING_MS&&sh_polls==UB_FIRST_PENDING_MS/UB_IO_ATTEMPT_MS&&!sh_blocking);   /* the deadline checked before an attempt */
  holder_release();
 }
 cases++;
 /* B5: the disk re-plugged between two folders of a flat request (both scans succeed): discarded */
 populate();add("/mnt/usb/A/");add("/mnt/usb/A/x.srt");add("/mnt/usb/top.srt");replug_at_open=2;
 assert(request(UB_SUB_Q_LIST_FLAT,"")==UB_STALE&&strstr(bd.state.message,"USB stick changed")&&unchanged()&&opendirs==2);cases++;
 picker_disk(0);
 /* B6: 0xffffd75c from ReadDir mid-scan: the whole chain once more, then success; twice: an error; a
  * failed close forbids the restart */
 populate();add("/mnt/usb/sub/");add("/mnt/usb/sub/a.srt");add("/mnt/usb/sub/b.srt");
 fail_code=(int)0xffffd75cu;fail_at=2;fail_times=1;
 assert(request(UB_SUB_Q_LIST,"/mnt/usb/sub")==UB_OK&&bd.state.count==3&&opendirs==2);
 populate();add("/mnt/usb/sub/");add("/mnt/usb/sub/a.srt");fail_code=(int)0xffffd75cu;fail_at=2;fail_times=3;
 assert(request(UB_SUB_Q_LIST,"/mnt/usb/sub")==UB_IO_ERROR&&opendirs==2&&bd.state.count==0);
 populate();add("/mnt/usb/sub/");add("/mnt/usb/sub/a.srt");fail_code=(int)0xffffd75fu;fail_at=2;fail_times=1;closedir_rc=-1;
 assert(request(UB_SUB_Q_LIST,"/mnt/usb/sub")==UB_IO_ERROR&&opendirs==1);
 populate();add("/mnt/usb/sub/");add("/mnt/usb/sub/a.srt");fail_code=(int)0xffffd886u;fail_at=2;fail_times=1;   /* not transient */
 assert(request(UB_SUB_Q_LIST,"/mnt/usb/sub")==UB_IO_ERROR&&opendirs==1);
 /* the chain: the start folder's close fails: the request ends there (no further slice, no restart
  * on the io thread), an error */
 populate();add("/mnt/usb/H/");add("/mnt/usb/H/h.srt");add("/mnt/usb/sub/");add("/mnt/usb/sub/s.srt");add("/mnt/usb/r.srt");
 snprintf(bd.hint_start_dir,sizeof bd.hint_start_dir,"/mnt/usb/H");snprintf(closedir_fail_dir,sizeof closedir_fail_dir,"/mnt/usb/H");
 fail_code=(int)0xffffd75cu;fail_at=3;fail_times=1;
 ub_test_ctl_lock();bd.first_pending=0;worker_first_listing();ub_test_ctl_unlock();
 assert(bd.state.result==UB_IO_ERROR&&opendirs==1);bd.hint_start_dir[0]=0;cases++;
 /* B7: a name past the path limit: skipped once by a single reader (the list says so); a shared slot
  * repeats it: 16 skips, then an error */
 populate();add("/mnt/usb/sub/");add("/mnt/usb/sub/long.srt");add("/mnt/usb/sub/a.srt");
 fail_code=(int)0xffffd88bu;fail_at=1;fail_times=1;
 assert(request(UB_SUB_Q_LIST,"/mnt/usb/sub")==UB_LIMIT&&strstr(bd.state.message,"Some entries skipped")&&bd.state.count==2);
 populate();add("/mnt/usb/sub/");add("/mnt/usb/sub/a.srt");fail_code=(int)0xffffd88bu;fail_at=1;fail_times=100;fail_shared=1;
 assert(request(UB_SUB_Q_LIST,"/mnt/usb/sub")==UB_IO_ERROR&&readdirs==17);cases++;
 /* B8: start-up candidates: the first fails, the second lists: one publication of the second; every
  * one fails: one publication of the last error */
 populate();add("/mnt/usb/sub/");add("/mnt/usb/sub/b.srt");snprintf(bd.hint_start_dir,sizeof bd.hint_start_dir,"/mnt/usb/Gone");
 seen_unchanged=1;on_open=check_unchanged;
 ub_test_ctl_lock();bd.first_pending=0;worker_first_listing();ub_test_ctl_unlock();
 assert(bd.state.result==UB_OK&&!strcmp(bd.state.dir,"/mnt/usb/sub")&&seen_unchanged);
 populate();snprintf(bd.hint_start_dir,sizeof bd.hint_start_dir,"/mnt/usb/Gone");   /* the root opens; sub/ and the hint do not */
 fail_code=(int)0xffffd886u;fail_at=1;fail_times=100;seen_unchanged=1;on_open=check_unchanged;
 ub_test_ctl_lock();bd.first_pending=0;worker_first_listing();ub_test_ctl_unlock();
 assert(bd.state.result==UB_IO_ERROR&&!strcmp(bd.state.dir,"/mnt/usb")&&seen_unchanged&&opendirs==3);on_open=0;bd.hint_start_dir[0]=0;cases++;
 /* B9: an error leaves *result as it was (here: garbage written first): never taken for an entry */
 populate();add("/mnt/usb/sub/");add("/mnt/usb/sub/a.srt");fail_code=(int)0xffffd88cu;fail_at=1;fail_times=100;
 assert(request(UB_SUB_Q_LIST,"/mnt/usb/sub")==UB_IO_ERROR&&bd.state.count==0);cases++;
 printf("subtitle_picker_test passed: %u cases; one LOCK_SH per request within %u ms, K0/K1 bracket, one publication, busy and changed keep the list, restart once, skips, *result only after rc 0\n",cases,UB_PICK_BUDGET_MS);
 return 0;
}
