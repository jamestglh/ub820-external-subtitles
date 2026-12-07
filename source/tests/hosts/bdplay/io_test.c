/* bdplay's io thread (with Helper, host and qemu only):
 * the engines' probes and the stick's listings off the controller, through the real units over a fake libufs
 * tree and the store's real lock file. Stepped (the test runs ub_io_step itself, on the test's clock) or
 * threaded (ub_io_main on its own thread, gates in the fakes): no wall-clock margin decides an outcome.
 *   LT21  a probe waits at most one directory slice, also while the listing waits for the lock; no hold
 *         between slices (a store LOCK_EX attempt during the probe succeeds)
 *   IO4   the legacy header names the previous request until the listing's answer is published with it
 *   IO5   a newer request supersedes a running listing (cancelled before its next slice and on its last one,
 *         its descriptor closed, its receipt STALE); a READY cell nobody claims is freed on the next pass
 *   IO6   START's lock attempts end 10 s after the first, checked after a probe too
 *   IO9   bootstrap: io before the controller, a failed start tried again, concurrent callers, no eventfd
 *   IO10  per-slice hold and bracket: a stick change between slices, the busy budget (probe time never
 *         charged), the restart from the first slice under new holds
 *   IO1   stale probe results (overtaken, the playback ended, across a reset) start nothing
 *   IO2   one candidate: overtaken at admission (STALE, its engine stopped, a committed file never), the previous
 *         file and its D back after a refusal (REFUSED, back = 1), a read file committed first
 *   IO3   visibility: the intent within the firmware's switch (fw_allowed) at every bind and refusal
 *   IO7   the natural Open: decided before the hint, a result past the job's deadline; a missing or broken
 *         remembered file (before or after the decision, or late): its notice, no subtitles, never sub.srt
 *         (the owner's rule); a disc without one still opens sub.srt
 *   IO8   the retry and the return through the probe, deadlines before outcomes, the committed retry's latch; the
 *         probe's one transient re-probe per file (D7), within the deadline */
#define _GNU_SOURCE
#define UB_HOST_TEST 1
#include <assert.h>
#include <dirent.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/file.h>
#include "platform/os/payload_time.h"
static volatile uint64_t virt_ms=5000000u;   /* the units' clock (ms); stepped cases move it */
static int io_now_ms(uint64_t *ms){*ms=__atomic_load_n(&virt_ms,__ATOMIC_ACQUIRE);return 0;}
static int io_usleep(useconds_t us){__atomic_add_fetch(&virt_ms,us/1000u,__ATOMIC_ACQ_REL);return 0;}
static int io_flock(int fd,int op);
#define ub_payload_now_ms io_now_ms
#define usleep io_usleep
#define flock io_flock
#include "tests/hosts/bdplay/bdplay_units.h"
#undef flock
#undef usleep
#undef ub_payload_now_ms
#include "tests/hosts/bdplay/picker_world.h"
#include "tests/hosts/bdplay/hint_fixture.h"
#include "fake_engine.h"

/* ---- the fake libufs tree and the call log (one mutex: the io thread and the test both touch them) ---- */
static pthread_mutex_t fk=PTHREAD_MUTEX_INITIALIZER;
#define TREE_MAX 400
static char tree[TREE_MAX][UB_PATH_BYTES];static unsigned tree_n;
static char reading[8][UB_PATH_BYTES];static unsigned cursor[8];
static unsigned opendirs,sh_ok,sh_busy;
static int fail_code;static unsigned fail_at,fail_times,readdirs;
static unsigned replug_at_open;
static int exit_at_readdir;   /* G7b: the process exit's E1 (the gate closes) during this listing's first folder read */
static char logbuf[16384];
static char gate_dir[UB_PATH_BYTES];static int gate_held,gate_entered;static pthread_cond_t gate_cv=PTHREAD_COND_INITIALIZER;
static void logf_(const char *tag,const char *s){
 size_t n=strlen(logbuf);snprintf(logbuf+n,sizeof logbuf-n,"%s%s;",tag,s?s:"");
}
static void lg(const char *tag,const char *s){pthread_mutex_lock(&fk);logf_(tag,s);pthread_mutex_unlock(&fk);}
static void add(const char *p){assert(tree_n<TREE_MAX);snprintf(tree[tree_n++],UB_PATH_BYTES,"%s",p);}
static void world_clear(void){
 pthread_mutex_lock(&fk);
 tree_n=0;opendirs=sh_ok=sh_busy=0;fail_code=0;fail_at=fail_times=readdirs=0;replug_at_open=0;exit_at_readdir=0;logbuf[0]=0;gate_dir[0]=0;gate_held=gate_entered=0;
 for(unsigned i=0;i<8;i++)reading[i][0]=0;
 pthread_mutex_unlock(&fk);
 picker_disk(0);picker_media_rc=0;
}
int UFS_OpenDir(const char *path,uint32_t *handle){
 unsigned h;int found;char want[UB_PATH_BYTES+1];
 pthread_mutex_lock(&fk);
 opendirs++;logf_("O",path);
 if(replug_at_open&&opendirs==replug_at_open)picker_disk(9);
 found=!strcmp(path,"/mnt/usb");snprintf(want,sizeof want,"%s/",path);
 for(unsigned i=0;!found&&i<tree_n;i++)found=!strcmp(tree[i],want);
 if(!found){pthread_mutex_unlock(&fk);return (int)0xffffd886u;}
 for(h=0;h<8&&reading[h][0];h++){}
 assert(h<8);snprintf(reading[h],UB_PATH_BYTES,"%s",path);cursor[h]=0;*handle=h+1;
 pthread_mutex_unlock(&fk);
 return 0;
}
static int child(const char *p,const char *dir,size_t n,char *name){
 char nm[UB_PATH_BYTES];size_t k;int folder;
 if(strncmp(p,dir,n)||p[n]!='/'||!p[n+1])return 0;
 snprintf(nm,sizeof nm,"%s",p+n+1);k=strlen(nm);folder=nm[k-1]=='/';if(folder)nm[--k]=0;
 if(!k||strchr(nm,'/'))return 0;
 if(name)snprintf(name,UB_PATH_BYTES,"%s",nm);
 return folder?2:1;
}
int UFS_ReadDir(uint32_t handle,void *record,void **result){
 unsigned char *r=record;char dir[UB_PATH_BYTES];size_t n;unsigned k;
 pthread_mutex_lock(&fk);
 snprintf(dir,sizeof dir,"%s",reading[handle-1]);n=strlen(dir);k=++readdirs;
 /* LT21: the folder named by gate_dir holds its first read until the test lets it go */
 if(gate_dir[0]&&!strcmp(dir,gate_dir)&&!gate_entered){gate_entered=1;pthread_cond_broadcast(&gate_cv);while(gate_held)pthread_cond_wait(&gate_cv,&fk);}
 if(fail_code&&k>=fail_at&&k<fail_at+fail_times){pthread_mutex_unlock(&fk);return fail_code;}
 if(exit_at_readdir){exit_at_readdir=0;ub_bd_ufs_close_gate();}
 while(cursor[handle-1]<tree_n){
  char name[UB_PATH_BYTES];int folder=child(tree[cursor[handle-1]++],dir,n,name);
  if(!folder)continue;
  r[10]=folder==2?4:8;snprintf((char *)r+11,0x120-11,"%s",name);*result=record;pthread_mutex_unlock(&fk);return 0;
 }
 *result=0;pthread_mutex_unlock(&fk);return 0;
}
int UFS_CloseDir(uint32_t handle){pthread_mutex_lock(&fk);logf_("C",reading[handle-1]);reading[handle-1][0]=0;pthread_mutex_unlock(&fk);return 0;}
/* the units' flock: the SH attempts logged ("L" had, "B" busy) and the releases ("U") */
static int io_flock(int fd,int op){
 int rc=flock(fd,op);
 pthread_mutex_lock(&fk);
 if(op&LOCK_SH){if(rc){sh_busy++;logf_("B",0);}else{sh_ok++;logf_("L",0);}}
 if(op==LOCK_UN)logf_("U",0);
 pthread_mutex_unlock(&fk);
 return rc;
}
/* a store job holding usb_owner.lock (LOCK_EX) */
static int holder_fd=-1;
static void holder_take(void){holder_fd=open(UB_UFS_LOCK_PATH,O_RDWR);assert(holder_fd>=0&&!flock(holder_fd,LOCK_EX|LOCK_NB));}
static void holder_release(void){if(holder_fd>=0)close(holder_fd);holder_fd=-1;}
/* a store's LOCK_EX|LOCK_NB attempt (its own description): 1 had (then released) */
static int store_try(void){int fd=open(UB_UFS_LOCK_PATH,O_RDWR),ok;assert(fd>=0);ok=!flock(fd,LOCK_EX|LOCK_NB);close(fd);return ok;}
static int fds(void){int n=0;DIR *d=opendir("/proc/self/fd");struct dirent *e;if(!d)return -1;while((e=readdir(d)))n++;closedir(d);return n;}
/* the probe's callback: the call log, a store attempt (no hold may be held by the io thread), the clock */
static int probe_store_ok=-1;static uint64_t probe_advance;
static int probe_release;static void holder_release(void);
static void on_probe(const char *p){lg("P",p);probe_store_ok=store_try();if(probe_advance)io_usleep((useconds_t)probe_advance*1000u);if(probe_release){probe_release=0;holder_release();}}

static unsigned seqn=10;
static uint32_t req_send(unsigned op,const char *path){
 struct ub_sub_req r;memset(&r,0,sizeof r);r.seq=++seqn;r.op=op;r.epoch=0; snprintf(r.path,sizeof r.path,"%s",path);
 ub_test_ctl_lock();(void)process(&r,0);ub_test_ctl_unlock();
 return r.seq;
}
static const struct ub_sub_receipt *rcpt(uint32_t id){static struct ub_sub_state st;ub_test_refresh(&st);return ub_receipt_find(&st,id);}
static void run_steps(void){int w;while(ub_io_step(&w)){}}
static void counts_reset(void){pthread_mutex_lock(&fk);opendirs=sh_ok=sh_busy=0;readdirs=0;logbuf[0]=0;pthread_mutex_unlock(&fk);}
static const char *after(const char *hay,const char *needle){const char *p=strstr(hay,needle);return p?p+strlen(needle):0;}
static void setup(void){
 struct ub_api a;static uint32_t clock_v=1;static unsigned char loaded_v=1;
 memset(&a,0,sizeof a);a.clock=&clock_v;a.loaded=&loaded_v;
 ub_test_bind(&a);ub_test_reset();fe_use();world_clear();holder_release();
 probe_store_ok=-1;probe_advance=0;fe.on_probe=on_probe;
 {unsigned char rec[8]={(unsigned char)-8,0,0,0,0,1,0,0};   /* the stock play_dat record (b5 On) in the job's /tmp */
  int fd=open(UB_PLAY_DAT,O_WRONLY|O_CREAT|O_TRUNC,0600);assert(fd>=0&&write(fd,rec,8)==8);close(fd);}
 ub_test_ctl_lock();bd.first_done=1;ub_test_ctl_unlock();   /* the start-up listing is not under test here */
}

/* ---- LT21 -------------------------------------------------------------------------------------------- */
static void lt21_threaded(unsigned *cases){
 pthread_t t;char p[64];uint32_t id;
 setup();
 for(int i=0;i<63;i++){snprintf(p,sizeof p,"/mnt/usb/d%02d/",i);add(p);}
 add("/mnt/usb/d10/x.srt");add("/mnt/usb/d40/y.srt");
 pthread_mutex_lock(&fk);snprintf(gate_dir,sizeof gate_dir,"/mnt/usb/d05");gate_held=1;pthread_mutex_unlock(&fk);
 ub_test_io_mode(IO_THREADED);assert(!pthread_create(&t,0,ub_io_main,0));ub_test_io_thread(t);
 id=req_send(UB_SUB_Q_LIST_FLAT,"/mnt/usb");
 pthread_mutex_lock(&fk);while(!gate_entered)pthread_cond_wait(&gate_cv,&fk);pthread_mutex_unlock(&fk);
 /* slice k (folder d05) is held: the probe is posted now, and runs after it, before folder d06's lock attempt */
 ub_test_ctl_lock();ub_io_probe(9001,&fake_engine,"/mnt/usb/d10/x.srt");ub_test_ctl_unlock();
 pthread_mutex_lock(&fk);gate_held=0;pthread_cond_broadcast(&gate_cv);pthread_mutex_unlock(&fk);
 for(;;){struct ub_sub_state st;ub_test_refresh(&st);if(ub_receipt_find(&st,id)!=0)break;sched_yield();}   /* the answer published */
 ub_test_io_thread_stop();
 {const char *k=after(logbuf,"O/mnt/usb/d05;"),*pp=k?strstr(k,"P/mnt/usb/d10/x.srt;"):0,*next=k?strstr(k,"O/mnt/usb/d06;"):0;
  assert(k&&pp&&next&&pp<next);
  /* between them: slice k's close and release, the probe, then the next slice's own attempt */
  assert(strstr(k,"C/mnt/usb/d05;")<pp&&strstr(k,"U;")<pp&&strstr(pp,"L;")<next);}
 assert(probe_store_ok==1);   /* no hold between slices: the store's LOCK_EX attempt during the probe succeeds */
 assert(bd.state.result==UB_OK&&bd.state.count==2&&sh_ok==64&&opendirs==64);
 (*cases)++;
}
static void lt21_lock_wait(unsigned *cases){
 int w;uint32_t id;
 setup();add("/mnt/usb/a.srt");
 ub_test_io_mode(IO_STEPPED);holder_take();
 id=req_send(UB_SUB_Q_LIST,"/mnt/usb");
 assert(ub_io_step(&w)&&!ub_io_step(&w)&&w==(int)UB_IO_ATTEMPT_MS&&sh_busy==1);   /* the first attempt: busy */
 ub_test_ctl_lock();ub_io_probe(9002,&fake_engine,"/mnt/usb/a.srt");ub_test_ctl_unlock();
 assert(ub_io_step(&w)&&strstr(logbuf,"P/mnt/usb/a.srt;")&&!opendirs);   /* the probe before any folder, no wait */
 holder_release();io_usleep(UB_IO_ATTEMPT_MS*1000u);run_steps();
 {const struct ub_sub_receipt *r=rcpt(id);assert(r&&r->outcome==UB_BUS_O_APPLIED&&bd.state.count==1&&ub_receipt_find(&bd.state,id)!=0);}
 (*cases)++;
}

/* ---- IO4: the legacy header and its answer ------------------------------------------------------------- */
static void io4(unsigned *cases){
 uint32_t a,b;struct ub_sub_state st;
 setup();add("/mnt/usb/sub/");add("/mnt/usb/sub/a.srt");add("/mnt/usb/b.srt");
 a=req_send(UB_SUB_Q_LIST,"/mnt/usb/sub");assert(ub_receipt_find(&bd.state,a)!=0&&bd.state.count==2);   /* AUTO: answered on the next pass */
 ub_test_io_mode(IO_STEPPED);
 b=req_send(UB_SUB_Q_LIST,"/mnt/usb");
 ub_test_refresh(&st);assert(ub_receipt_find(&st,a)!=0&&!ub_receipt_find(&st,b)&&!strcmp(st.dir,"/mnt/usb/sub"));   /* still a's */
 ub_test_ctl_lock();bd.status_dirty=1;snapshot();ub_test_ctl_unlock();ub_test_refresh(&st);assert(ub_receipt_find(&st,a)!=0);
 run_steps();
 ub_test_refresh(&st);assert(ub_receipt_find(&st,b)!=0&&st.result==UB_OK&&!strcmp(st.dir,"/mnt/usb")&&st.count==2);
 {const struct ub_sub_receipt *r=ub_receipt_find(&st,b);assert(r&&r->outcome==UB_BUS_O_APPLIED);}
 (*cases)++;
}

/* IO4 (b): a candidate's refusal that comes after a LIST's answer: the catalogue's own result stays the LIST's (CATALOGUE
 * topic; the candidate's answer is its receipt) */
static void playing_x(void);static void list_files(const char *a,const char *b,const char *c);
static uint32_t ask(unsigned op,const char *path);static const struct ub_sub_receipt *rc0(uint32_t id);
static void io4b(unsigned *cases){
 uint32_t b,l;struct ub_sub_state st;const struct ub_sub_receipt *r;
 playing_x();list_files("/mnt/usb/B.srt",0,0);fe.ready_at_start=0;
 b=ask(UB_SUB_SELECT,"/mnt/usb/B.srt");ub_test_tick();
 l=req_send(UB_SUB_Q_LIST,"/mnt/usb");
 ub_test_refresh(&st);assert(ub_receipt_find(&st,l)!=0&&st.cat_result==UB_OK);
 fe.failed=1;fe.fail_code=UB_ENGINE_FAIL_PARSE;ub_test_tick();   /* B fails: X comes back */
 fe.ready=1;ub_test_tick();
 r=rc0(b);assert(r&&r->outcome==UB_BUS_O_REFUSED&&r->value==1);
 ub_test_refresh(&st);assert(ub_receipt_find(&st,l)!=0&&st.cat_result==UB_OK);
 (*cases)++;
}
/* ---- IO5: supersession, cancel, the cell ----------------------------------------------------------- */
static uint32_t cancel_ticket;
static void cancel_in_slice(int where,const char *path){(void)path;if(where==2)ub_io_list_cancel(cancel_ticket);}
static void io5(unsigned *cases){
 uint32_t a,b;int w,f0;struct ub_sub_state st;
 setup();add("/mnt/usb/A/");add("/mnt/usb/A/a.srt");add("/mnt/usb/B/");add("/mnt/usb/B/b.srt");add("/mnt/usb/r.srt");
 f0=fds();
 ub_test_io_mode(IO_STEPPED);
 a=req_send(UB_SUB_Q_LIST_FLAT,"/mnt/usb");
 assert(ub_io_step(&w)&&opendirs==1&&fds()==f0+1);   /* slice 1 (the root), its request's descriptor open */
 b=req_send(UB_SUB_Q_LIST,"/mnt/usb/A");                        /* a newer request: a superseded */
 {const struct ub_sub_receipt *r=rcpt(a);assert(r&&r->outcome==UB_BUS_O_STALE);}
 assert(ub_io_step(&w)&&opendirs==1&&fds()==f0);         /* retired before any other slice, its descriptor closed */
 run_steps();
 ub_test_refresh(&st);assert(ub_receipt_find(&st,b)!=0&&!strcmp(st.dir,"/mnt/usb/A")&&st.count==2&&opendirs==2&&fds()==f0);
 /* cancelled while its final slice runs (the controller's cancel, as at a supersede): no READY, nothing
  * published, its descriptor closed */
 a=req_send(UB_SUB_Q_LIST,"/mnt/usb/B");
 cancel_ticket=bd.list_q.ticket;ub_io_test_seam=cancel_in_slice;
 run_steps();ub_io_test_seam=0;
 ub_test_refresh(&st);assert(ub_receipt_find(&st,b)!=0&&strcmp(st.dir,"/mnt/usb/B")&&fds()==f0&&ioq.cell.state==CELL_FREE);
 ub_test_ctl_lock();zero(&bd.list_q,sizeof bd.list_q);ub_test_ctl_unlock();
 /* a malformed request (a newer seq, a wrong magic) cancels nothing */
 a=req_send(UB_SUB_Q_LIST,"/mnt/usb/B");
 /* (6d m1, a malformed request: the bus refuses it before the controller, subtitle_wire.h) */
 /* a READY cell nobody claims (a ticket list_q does not hold): freed on the next pass, a new listing runs */
 ub_test_ctl_lock();ub_io_list(4242,PICK_LIST,"/mnt/usb/B");ub_test_ctl_unlock();
 ub_test_ctl_lock();run_steps();assert(ioq.cell.state==CELL_READY);ub_test_ctl_unlock();   /* READY; the pass after the
                                                         * controller's lock is released drops and frees it */
 assert(ioq.cell.state==CELL_FREE);
 b=req_send(UB_SUB_Q_LIST,"/mnt/usb/B");run_steps();
 ub_test_refresh(&st);assert(ub_receipt_find(&st,b)!=0&&!strcmp(st.dir,"/mnt/usb/B")&&st.count==2);
 (*cases)++;
}

/* ---- IO6: START ---------------------------------------------------------------------------------- */
static void io6(unsigned *cases){
 int w;uint64_t t0;
 setup();add("/mnt/usb/sub/");add("/mnt/usb/sub/s.srt");
 ub_test_io_mode(IO_STEPPED);holder_take();
 ub_test_ctl_lock();bd.hint_start_dir[0]=0;worker_first_listing();ub_test_ctl_unlock();
 t0=virt_ms;
 assert(ub_io_step(&w)&&sh_busy==1&&bd.first_pending);
 io_usleep((UB_FIRST_PENDING_MS-5u)*1000u);
 probe_advance=10;probe_release=1;   /* the probe runs past the deadline; the writer lets go meanwhile */
 ub_test_ctl_lock();ub_io_probe(9003,&fake_engine,"/mnt/usb/sub/s.srt");ub_test_ctl_unlock();
 assert(ub_io_step(&w)&&virt_ms-t0==UB_FIRST_PENDING_MS+5u&&holder_fd<0);   /* the probe */
 assert(ub_io_step(&w)&&sh_busy==1&&sh_ok==0);                 /* the deadline before any attempt: busy, the lock never taken */
 assert(!bd.first_pending&&bd.state.result==UB_STALE&&strstr(bd.state.message,"USB busy")&&!opendirs);
 /* a menu request supersedes a START in flight */
 holder_take();
 ub_test_ctl_lock();worker_first_listing();ub_test_ctl_unlock();
 assert(ub_io_step(&w)&&bd.first_pending);
 holder_release();
 (void)req_send(UB_SUB_Q_LIST,"/mnt/usb/sub");
 assert(!bd.first_pending);run_steps();
 assert(!strcmp(bd.state.dir,"/mnt/usb/sub")&&bd.state.count==2);
 (*cases)++;
}

/* ---- IO9: bootstrap ------------------------------------------------------------------------------ */
static int boot_fail_io,boot_fail_ctl;static unsigned boot_io_starts,boot_ctl_starts;
static pthread_mutex_t bg=PTHREAD_MUTEX_INITIALIZER;static pthread_cond_t bg_cv=PTHREAD_COND_INITIALIZER;static int bg_hold,bg_in;
static int boot_start(const char *which){
 if(!strcmp(which,"io")){
  pthread_mutex_lock(&bg);bg_in=1;pthread_cond_broadcast(&bg_cv);while(bg_hold)pthread_cond_wait(&bg_cv,&bg);pthread_mutex_unlock(&bg);
  __atomic_add_fetch(&boot_io_starts,1,__ATOMIC_ACQ_REL);return boot_fail_io?-1:0;
 }
 if(!strcmp(which,"controller")){__atomic_add_fetch(&boot_ctl_starts,1,__ATOMIC_ACQ_REL);return boot_fail_ctl?-1:0;}
 return 0;
}
static volatile int other_rc=-9;
static void *other_boot(void *u){(void)u;__atomic_store_n(&other_rc,ub_life_bootstrap(),__ATOMIC_RELEASE);return 0;}
static void io9(unsigned *cases){
 pthread_t t;uint32_t id;
 setup();ub_life_test_start=boot_start;boot_io_starts=boot_ctl_starts=0;
 boot_fail_io=1;
 assert(ub_life_bootstrap()==0&&boot_ctl_starts==0&&life.io_started!=2);   /* no io thread: no controller, Open gets 3 */
 boot_fail_io=0;boot_fail_ctl=1;
 assert(ub_life_bootstrap()==0&&life.io_started==2&&boot_ctl_starts==1);   /* io runs; the controller failed */
 boot_fail_ctl=0;
 assert(ub_life_bootstrap()==1&&boot_io_starts==2&&boot_ctl_starts==2);   /* the io thread kept, not started again */
 (*cases)++;
 /* concurrent callers (Draw and Open): the second waits for the first's starts, never sees a half-started set */
 setup();ub_life_test_start=boot_start;boot_io_starts=boot_ctl_starts=0;bg_hold=1;bg_in=0;
 assert(!pthread_create(&t,0,other_boot,0));
 pthread_mutex_lock(&bg);while(!bg_in)pthread_cond_wait(&bg_cv,&bg);pthread_mutex_unlock(&bg);   /* the other caller inside */
 /* the other caller holds bootstrap_lock through its starts and nothing is marked bootstrapped yet: any caller
  * now waits on the lock (no fast path), so it cannot see the io thread starting and return 0 */
 assert(pthread_mutex_trylock(&lfs.boot)!=0&&!atomic_read(&life.bootstrapped));
 pthread_mutex_lock(&bg);bg_hold=0;pthread_cond_broadcast(&bg_cv);pthread_mutex_unlock(&bg);
 pthread_join(t,0);
 assert(__atomic_load_n(&other_rc,__ATOMIC_ACQUIRE)==1&&ub_life_bootstrap()==1&&boot_io_starts==1&&boot_ctl_starts==1&&life.bootstrapped);
 (*cases)++;
 /* no eventfd: the io thread polls every 10 ms (clamped), a post is still handled */
 setup();add("/mnt/usb/n.srt");
 io_test_no_eventfd=1;ub_test_io_mode(IO_THREADED);assert(!pthread_create(&t,0,ub_io_main,0));ub_test_io_thread(t);
 id=req_send(UB_SUB_Q_LIST,"/mnt/usb");
 for(;;){struct ub_sub_state st;ub_test_refresh(&st);if(ub_receipt_find(&st,id)!=0)break;sched_yield();}
 ub_test_io_thread_stop();io_test_no_eventfd=0;
 assert(bd.state.count==1&&ioqs.wake.fd<0);
 (*cases)++;
}

/* ---- IO10: one hold and one bracket per slice --------------------------------------------------- */
static void io10(unsigned *cases){
 int w;unsigned attempts=0;uint32_t id;struct ub_sub_state st;
 /* the stick changes between two slices (both succeed): discarded, the list kept */
 setup();add("/mnt/usb/A/");add("/mnt/usb/A/x.srt");add("/mnt/usb/top.srt");
 id=req_send(UB_SUB_Q_LIST,"/mnt/usb");ub_test_refresh(&st);assert(st.count==2);
 ub_test_io_mode(IO_STEPPED);counts_reset();
 id=req_send(UB_SUB_Q_LIST_FLAT,"/mnt/usb");
 assert(ub_io_step(&w)&&opendirs==1);
 picker_disk(9);run_steps();picker_disk(0);
 ub_test_refresh(&st);assert(ub_receipt_find(&st,id)!=0&&st.result==UB_STALE&&strstr(st.message,"changed")&&st.count==2&&opendirs==1);
 (*cases)++;
 /* busy between slices: the budget is busy attempts only (20 x 10 ms), the list kept */
 counts_reset();id=req_send(UB_SUB_Q_LIST_FLAT,"/mnt/usb");
 assert(ub_io_step(&w)&&opendirs==1);
 holder_take();
 for(;;){if(ub_io_step(&w)){attempts++;if(!bd.list_q.ticket)break;continue;}io_usleep((useconds_t)w*1000u);}
 holder_release();
 ub_test_refresh(&st);assert(ub_receipt_find(&st,id)!=0&&st.result==UB_STALE&&strstr(st.message,"USB busy")&&st.count==2&&attempts==UB_PICK_BUDGET_MS/UB_IO_ATTEMPT_MS+1u);
 /* a probe of 300 ms between two slices, the lock free afterwards: never charged, the listing completes */
 id=req_send(UB_SUB_Q_LIST_FLAT,"/mnt/usb");
 assert(ub_io_step(&w));                                                    /* slice 1 */
 holder_take();probe_advance=300;ub_test_ctl_lock();ub_io_probe(9004,&fake_engine,"/mnt/usb/top.srt");ub_test_ctl_unlock();
 {unsigned busy=sh_busy;assert(ub_io_step(&w)&&ub_io_step(&w)&&sh_busy==busy+1&&bd.list_q.ticket);}   /* the probe, then one busy
                                                                            * attempt: 10 ms charged, not the probe's 300 */
 holder_release();probe_advance=0;io_usleep(UB_IO_ATTEMPT_MS*1000u);run_steps();
 ub_test_refresh(&st);assert(ub_receipt_find(&st,id)!=0&&st.result==UB_OK&&st.count==2);
 (*cases)++;
 /* a transient code in the second slice: the chain once more from its first slice, under new holds */
 world_clear();add("/mnt/usb/A/");add("/mnt/usb/A/x.srt");add("/mnt/usb/top.srt");
 pthread_mutex_lock(&fk);fail_code=(int)0xffffd75cu;fail_at=4;fail_times=1;pthread_mutex_unlock(&fk);
 id=req_send(UB_SUB_Q_LIST_FLAT,"/mnt/usb");run_steps();
 ub_test_refresh(&st);assert(ub_receipt_find(&st,id)!=0&&st.result==UB_OK&&st.count==2&&opendirs==4&&sh_ok==4);
 (*cases)++;
}

/* ---- the candidate on the io thread --------------------------------------------------------- */
/* a playback with the committed file X (the natural Open of the player's sub.srt, read at its start) */
#define X_PATH "/mnt/usb/sub/sub.srt"
static void playing_x(void){
 setup();fe.ready_at_start=1;fe.cues=3;fe.refuse="bad";
 assert(ub_hook_open(X_PATH)==0);ub_test_tick();
 assert(bd.cur_committed&&eng_now()==&fake_engine&&!strcmp(fe.path,X_PATH)&&fe.starts==1&&!bd.cand.phase);
}
static void list_files(const char *a,const char *b,const char *c){
 const char *p[3]={a,b,c};ub_test_ctl_lock();bd.state.count=0;
 for(unsigned i=0;i<3;i++)if(p[i]){bd.state.items[bd.state.count].kind=UB_KIND_FILE;copy(bd.state.items[bd.state.count].path,p[i],UB_PATH_BYTES);bd.state.count++;}
 ub_test_ctl_unlock();
}
/* a menu request of the current playback (no owner: the legacy mailbox's own test form) */
static uint32_t ask(unsigned op,const char *path){
 struct ub_sub_req r;memset(&r,0,sizeof r);r.seq=++seqn;r.op=op;r.epoch=bd.state.epoch;
 if(path)snprintf(r.path,sizeof r.path,"%s",path);
 ub_test_ctl_lock();(void)process(&r,0);ub_test_ctl_unlock();
 return r.seq;
}
static const struct ub_sub_receipt *rc0(uint32_t id){static struct ub_sub_state st;ub_test_refresh(&st);return ub_receipt_find(&st,id);}
static void set_d(int32_t ms){ub_test_ctl_lock();(void)sync_set(ms);ub_test_ctl_unlock();}
static int shown(void){int v;ub_test_ctl_lock();v=own_display_on();ub_test_ctl_unlock();return v;}
/* the probe of a path containing hold_name waits on the io thread until released */
static pthread_mutex_t ph=PTHREAD_MUTEX_INITIALIZER;static pthread_cond_t ph_cv=PTHREAD_COND_INITIALIZER;
static const char *hold_name;static int ph_hold,ph_in;
static void on_probe_held(const char *p){
 on_probe(p);
 if(hold_name&&strstr(p,hold_name)){pthread_mutex_lock(&ph);ph_in=1;pthread_cond_broadcast(&ph_cv);while(ph_hold)pthread_cond_wait(&ph_cv,&ph);pthread_mutex_unlock(&ph);}
}
static void ph_wait_in(void){pthread_mutex_lock(&ph);while(!ph_in)pthread_cond_wait(&ph_cv,&ph);pthread_mutex_unlock(&ph);}
static void ph_release(void){pthread_mutex_lock(&ph);ph_hold=0;pthread_cond_broadcast(&ph_cv);pthread_mutex_unlock(&ph);}
static void io_thread_on(void){pthread_t t;ub_test_io_mode(IO_THREADED);assert(!pthread_create(&t,0,ub_io_main,0));ub_test_io_thread(t);}
static void until_idle(void){   /* the io thread has nothing queued or running, and its results were taken */
 for(;;){int idle;pthread_mutex_lock(&ioqs.lock);idle=!ioq.probe.ticket&&!ioq.probing&&!ioq.running&&!ioq.list.ticket&&!ioq.probe_done.ticket&&ioq.cell.state!=CELL_READY;
  pthread_mutex_unlock(&ioqs.lock);if(idle)break;sched_yield();}
 ub_test_tick();
}

static void io1(unsigned *cases){
 uint32_t a,b;
 /* A's probe held on the io thread, B overtakes it: A PREEMPTED at B's admission (a SELECT's intent took effect), A's late result (a refusal) is
  * dropped by its ticket: it neither refuses B nor starts anything */
 playing_x();list_files("/mnt/usb/A.srt","/mnt/usb/B.srt",0);fe.refuse="A.srt";
 fe.on_probe=on_probe_held;hold_name="A.srt";ph_hold=1;ph_in=0;
 io_thread_on();
 a=ask(UB_SUB_SELECT,"/mnt/usb/A.srt");ph_wait_in();
 b=ask(UB_SUB_SELECT,"/mnt/usb/B.srt");
 {const struct ub_sub_receipt *r=rc0(a);assert(r&&r->outcome==UB_BUS_O_PREEMPTED&&fe.stops==0);}   /* settled now; X untouched */
 ph_release();until_idle();ub_test_tick();
 ub_test_io_thread_stop();
 {const struct ub_sub_receipt *r=rc0(b);assert(r&&r->outcome==UB_BUS_O_APPLIED&&!strcmp(fe.path,"/mnt/usb/B.srt")&&fe.starts==2);}
 (*cases)++;
 /* SessionEnd while B's probe is held: B dropped (STALE), its late result starts nothing */
 playing_x();list_files("/mnt/usb/B.srt",0,0);
 fe.on_probe=on_probe_held;hold_name="B.srt";ph_hold=1;ph_in=0;
 io_thread_on();
 b=ask(UB_SUB_SELECT,"/mnt/usb/B.srt");ph_wait_in();
 (void)ub_hook_session_end(0);
 ph_release();until_idle();
 ub_test_io_thread_stop();
 {const struct ub_sub_receipt *r=rc0(b);assert(r&&r->outcome==UB_BUS_O_ABORTED&&fe.starts==1&&!eng_now());}   /* R7 */
 (*cases)++;
 /* an unread probe result does not survive the reset */
 setup();ub_test_io_mode(IO_STEPPED);ub_test_ctl_threaded(1);   /* no pass takes it */
 ub_test_ctl_lock();ub_io_probe(1,&fake_engine,"/mnt/usb/n.srt");ub_test_ctl_unlock();run_steps();
 assert(ioq.probe_done.ticket==1);
 setup();assert(!ioq.probe_done.ticket&&!ioq.probe.ticket&&ioq.cell.state==CELL_FREE);
 (*cases)++;
}
static unsigned r37_failed;
static void r37_slow_stop(void){io_usleep((useconds_t)(UB_LOAD_DEADLINE_MS+UB_RESTORE_EXTRA_MS+1000u)*1000u);}   /* a stop that blocks past the due */
static void r37_start(const char *p){fe.start_rc=strstr(p,"A.srt")?-1:0;}   /* A's start fails, X's does not */
static void io2(unsigned *cases){
 uint32_t a,b,c;
 /* (a) X committed, B refused by its probe: X untouched, REFUSED(why, 0) */
 playing_x();list_files("/mnt/usb/bad.srt",0,0);
 b=ask(UB_SUB_SELECT,"/mnt/usb/bad.srt");ub_test_tick();
 {const struct ub_sub_receipt *r=rc0(b);assert(r&&r->outcome==UB_BUS_O_REFUSED&&r->detail==UB_SUBTITLE_WHY_UNREADABLE&&r->value==0);}
 assert(fe.stops==0&&!strcmp(fe.path,X_PATH)&&bd.cur_committed&&!bd.cand.phase);
 (*cases)++;
 /* (b), (f) A PROBING overtaken by B: A PREEMPTED at B's admission (before any io; its intent took effect), A's probe cleared, X untouched */
 playing_x();list_files("/mnt/usb/A.srt","/mnt/usb/B.srt",0);
 ub_test_io_mode(IO_STEPPED);
 a=ask(UB_SUB_SELECT,"/mnt/usb/A.srt");b=ask(UB_SUB_SELECT,"/mnt/usb/B.srt");
 {const struct ub_sub_receipt *r=rc0(a);assert(r&&r->outcome==UB_BUS_O_PREEMPTED&&!rc0(b)&&fe.stops==0&&ioq.probe.ticket==bd.cand.ticket);}
 run_steps();ub_test_tick();
 {const struct ub_sub_receipt *r=rc0(b);assert(r&&r->outcome==UB_BUS_O_APPLIED&&fe.probes==2&&!strcmp(fe.path,"/mnt/usb/B.srt"));}   /* X's and B's: A's never ran */
 (*cases)++;
 /* (c) A LOADING not read yet, overtaken by a B that is refused: A STALE and its engine stopped at B's admission;
  * X comes back with its D; B REFUSED(why, back = 1) once X is read */
 playing_x();list_files("/mnt/usb/A.srt","/mnt/usb/bad.srt",0);set_d(2500);
 fe.ready_at_start=0;
 a=ask(UB_SUB_SELECT,"/mnt/usb/A.srt");ub_test_tick();
 assert(bd.cand.phase==CP_LOADING&&fe.stops==1&&!strcmp(fe.path,"/mnt/usb/A.srt"));
 ub_test_io_mode(IO_STEPPED);
 b=ask(UB_SUB_SELECT,"/mnt/usb/bad.srt");
 {const struct ub_sub_receipt *r=rc0(a);assert(r&&r->outcome==UB_BUS_O_PREEMPTED&&fe.stops==2&&!eng_now());}
 {int w;assert(ub_io_step(&w));assert(bd.cand.phase==CP_PROBING&&!strcmp(bd.cand.path,"/mnt/usb/bad.srt")&&bd.cand.reprobed);   /* B
                                                    * refused (-2, transient: D7): B probed once more */
  assert(ub_io_step(&w));}   /* B's second probe refused (its result taken at once): the return to X posted, not run */
 assert(bd.cand.phase==CP_PROBING&&bd.cand.origin==CAND_RESTORE&&!strcmp(bd.cand.path,X_PATH)&&bd.cand.prev.d==2500);
 /* (e) the RESTORE overtaken by C: REFUSED(why, 0) for B; C inherits X with its exact D */
 list_files("/mnt/usb/C.srt",0,0);
 c=ask(UB_SUB_SELECT,"/mnt/usb/C.srt");
 {const struct ub_sub_receipt *r=rc0(b);assert(r&&r->outcome==UB_BUS_O_REFUSED&&r->value==0);}
 assert(bd.cand.prev.valid&&!strcmp(bd.cand.prev.path,X_PATH)&&bd.cand.prev.d==2500);
 fe.refuse="C.srt";run_steps();   /* C refused, nothing bound: X back with 2500 */
 run_steps();assert(bd.cand.phase==CP_LOADING&&!strcmp(fe.path,X_PATH)&&sync_now()==2500);
 fe.ready=1;ub_test_tick();
 {const struct ub_sub_receipt *r=rc0(c);assert(r&&r->outcome==UB_BUS_O_REFUSED&&r->value==1&&bd.cur_committed);}
 (*cases)++;
 /* (h) A read but past its deadline when B arrives: overtaken, not committed (as the tick would time it out) */
 playing_x();list_files("/mnt/usb/A.srt","/mnt/usb/B.srt",0);
 a=ask(UB_SUB_SELECT,"/mnt/usb/A.srt");assert(bd.cand.phase==CP_LOADING);
 ub_test_ctl_lock();bd.cand.scope.due-=UB_LOAD_DEADLINE_MS+1u;ub_test_ctl_unlock();
 ub_test_io_mode(IO_STEPPED);b=ask(UB_SUB_SELECT,"/mnt/usb/B.srt");
 {const struct ub_sub_receipt *r=rc0(a);assert(r&&r->outcome==UB_BUS_O_PREEMPTED);}
 (*cases)++;
 /* (g) X failed to come back (C4, no engine): a new SELECT does not take X with the failed file's D */
 playing_x();list_files("/mnt/usb/A.srt","/mnt/usb/B.srt",0);set_d(2500);fe.ready_at_start=0;
 a=ask(UB_SUB_SELECT,"/mnt/usb/A.srt");ub_test_tick();
 fe.refuse="sub.srt";fe.failed=1;fe.fail_code=UB_ENGINE_FAIL_PARSE;ub_test_tick();   /* A fails, the return to X refused */
 assert(!bd.cand.phase&&!eng_now()&&!strcmp(bd.committed_path,X_PATH));
 fe.refuse="B.srt";b=ask(UB_SUB_SELECT,"/mnt/usb/B.srt");ub_test_tick();
 {const struct ub_sub_receipt *r=rc0(b);assert(r&&r->outcome==UB_BUS_O_REFUSED&&r->value==0&&!bd.cand.phase&&!eng_now());}
 (*cases)++;
 /* R37: a return or a retry that does not start never replaces the request's own reason */
 {const struct ub_sub_receipt *r;
  /* (i) A not subtitles, the return to X refused by its probe: A's reason, back 0 */
  playing_x();list_files("/mnt/usb/A.srt",0,0);fe.ready_at_start=0;
  a=ask(UB_SUB_SELECT,"/mnt/usb/A.srt");ub_test_tick();
  fe.refuse="sub.srt";fe.failed=1;fe.fail_code=UB_ENGINE_FAIL_PARSE;ub_test_tick();
  r=rc0(a);
  if(!(r&&r->outcome==UB_BUS_O_REFUSED&&r->detail==UB_SUBTITLE_WHY_NOT_SUBTITLES&&r->value==0&&!strcmp(bd.state.message,"Not a subtitle file"))){
   printf("  FAIL R37 (i): detail %d value %d \"%s\"\n",r?(int)r->detail:-9,r?(int)r->value:-9,bd.state.message);r37_failed++;}
  /* (j) A unreadable (a passing code), its retry refused by its probe, X back: A's reason, back 1 */
  playing_x();list_files("/mnt/usb/A.srt",0,0);fe.ready_at_start=0;
  a=ask(UB_SUB_SELECT,"/mnt/usb/A.srt");ub_test_tick();
  fe.refuse="A.srt";fe.ready_at_start=1;fe.failed=1;fe.fail_code=UB_ENGINE_FAIL_FILE;   /* the one silent retry: A probed again */
  ub_test_tick();ub_test_tick();ub_test_tick();
  r=rc0(a);
  if(!(r&&r->outcome==UB_BUS_O_REFUSED&&r->detail==UB_SUBTITLE_WHY_UNREADABLE&&r->value==1&&!strcmp(bd.state.message,"Subtitle file could not be read; previous subtitle back"))){
   printf("  FAIL R37 (j): detail %d value %d \"%s\"\n",r?(int)r->detail:-9,r?(int)r->value:-9,bd.state.message);r37_failed++;}
  /* (k) A out of memory, its retry's start fails, X back: A's reason, back 1 */
  playing_x();list_files("/mnt/usb/A.srt",0,0);fe.ready_at_start=0;
  a=ask(UB_SUB_SELECT,"/mnt/usb/A.srt");ub_test_tick();
  fe.on_start=r37_start;fe.ready_at_start=1;fe.failed=1;fe.fail_code=UB_ENGINE_FAIL_MEMORY;
  ub_test_tick();ub_test_tick();ub_test_tick();fe.on_start=0;
  r=rc0(a);
  if(!(r&&r->outcome==UB_BUS_O_REFUSED&&r->detail==UB_SUBTITLE_WHY_MEMORY&&r->value==1&&!strcmp(bd.state.message,"Not enough memory for this subtitle file; previous subtitle back"))){
   printf("  FAIL R37 (k): detail %d value %d \"%s\"\n",r?(int)r->detail:-9,r?(int)r->value:-9,bd.state.message);r37_failed++;}
  /* (l) A not subtitles, and the stop of its engine blocks past the deadline before the return is probed: A's reason,
   * not the late return's TIMEOUT (back 0) */
  playing_x();list_files("/mnt/usb/A.srt",0,0);fe.ready_at_start=0;
  a=ask(UB_SUB_SELECT,"/mnt/usb/A.srt");ub_test_tick();
  fe.on_stop=r37_slow_stop;fe.failed=1;fe.fail_code=UB_ENGINE_FAIL_PARSE;ub_test_tick();fe.on_stop=0;
  r=rc0(a);
  if(!(r&&r->outcome==UB_BUS_O_REFUSED&&r->detail==UB_SUBTITLE_WHY_NOT_SUBTITLES&&r->value==0)){
   printf("  FAIL R37 (l): detail %d value %d \"%s\"\n",r?(int)r->detail:-9,r?(int)r->value:-9,bd.state.message);r37_failed++;}
  fflush(stdout);fe.refuse="bad";fe.start_rc=0;assert(!r37_failed);
  (*cases)++;}
 /* (d) A LOADING already read: committed first (APPLIED), then B over A */
 playing_x();list_files("/mnt/usb/A.srt","/mnt/usb/B.srt",0);
 a=ask(UB_SUB_SELECT,"/mnt/usb/A.srt");   /* read at its start, not yet ticked */
 assert(bd.cand.phase==CP_LOADING);
 ub_test_io_mode(IO_STEPPED);
 b=ask(UB_SUB_SELECT,"/mnt/usb/B.srt");
 {const struct ub_sub_receipt *r=rc0(a);assert(r&&r->outcome==UB_BUS_O_APPLIED&&!strcmp(bd.cand.prev.path,"/mnt/usb/A.srt"));}
 (*cases)++;
}
static void io3(unsigned *cases){
 uint32_t b;
 /* (a) a refused RELOAD while the firmware hid the subtitles: stays hidden */
 playing_x();assert(!ub_hook_set_display(0u));assert(shown());
 assert(!ub_hook_set_display(1u));assert(!shown());   /* the firmware's STOP */
 fe.probe_rc=-2;b=ask(UB_SUB_RELOAD,0);ub_test_tick();fe.probe_rc=0;
 {const struct ub_sub_receipt *r=rc0(b);assert(r&&r->outcome==UB_BUS_O_REFUSED&&!shown());}
 (*cases)++;
 /* (b) the firmware's STOP during a SELECT's probe: the new file binds hidden */
 playing_x();list_files("/mnt/usb/B.srt",0,0);ub_test_io_mode(IO_STEPPED);
 b=ask(UB_SUB_SELECT,"/mnt/usb/B.srt");
 assert(!ub_hook_set_display(1u));
 run_steps();ub_test_tick();
 assert(!strcmp(fe.path,"/mnt/usb/B.srt")&&!shown()&&display_intent());
 (*cases)++;
 /* (c) a SELECT refused while Off: the intent is On (R6), X shows */
 playing_x();list_files("/mnt/usb/bad.srt",0,0);
 (void)ask(UB_SUB_OFF,0);assert(!shown());
 b=ask(UB_SUB_SELECT,"/mnt/usb/bad.srt");ub_test_tick();
 {const struct ub_sub_receipt *r=rc0(b);assert(r&&r->outcome==UB_BUS_O_REFUSED&&shown()&&!strcmp(fe.path,X_PATH));}
 (*cases)++;
 /* (e) OFF while a refused SELECT's return is probed (no engine bound): accepted, X returns hidden */
 playing_x();list_files("/mnt/usb/A.srt","/mnt/usb/bad.srt",0);fe.ready_at_start=0;
 (void)ask(UB_SUB_SELECT,"/mnt/usb/A.srt");ub_test_tick();
 ub_test_io_mode(IO_STEPPED);
 b=ask(UB_SUB_SELECT,"/mnt/usb/bad.srt");{int w;assert(ub_io_step(&w)&&ub_io_step(&w));}   /* refused twice (D7): X's return posted */
 assert(bd.cand.origin==CAND_RESTORE&&bd.cand.phase==CP_PROBING&&!eng_now());
 {uint32_t off=ask(UB_SUB_OFF,0);const struct ub_sub_receipt *r=rc0(off);assert(r&&r->outcome==UB_BUS_O_APPLIED);}
 run_steps();ub_test_tick();
 assert(!strcmp(fe.path,X_PATH)&&!shown()&&!display_intent());
 (*cases)++;
 /* (d) OFF during the first SELECT with no engine (an Open without one): accepted, the file binds hidden */
 setup();fe.ready_at_start=1;fe.cues=3;fe.refuse="sub.srt";
 assert(ub_hook_open(X_PATH)==3&&!eng_now());
 list_files("/mnt/usb/B.srt",0,0);fe.refuse=0;ub_test_io_mode(IO_STEPPED);
 b=ask(UB_SUB_SELECT,"/mnt/usb/B.srt");
 {uint32_t off=ask(UB_SUB_OFF,0);const struct ub_sub_receipt *r=rc0(off);assert(r&&r->outcome==UB_BUS_O_APPLIED);}
 run_steps();ub_test_tick();
 assert(!strcmp(fe.path,"/mnt/usb/B.srt")&&!shown()&&!display_intent());
 (*cases)++;
}
/* ---- IO7: the natural Open on the io thread ------------------------------------------------------ */
static volatile int open_rc=-9;static const char *open_path;
static void *open_thread(void *u){(void)u;__atomic_store_n(&open_rc,ub_hook_open(open_path),__ATOMIC_RELEASE);return 0;}
static pthread_mutex_t o3m=PTHREAD_MUTEX_INITIALIZER;static pthread_cond_t o3cv=PTHREAD_COND_INITIALIZER;static int o3_hold,o3_in;
static void o3_seam(int where){if(where!=4)return;pthread_mutex_lock(&o3m);o3_in=1;pthread_cond_broadcast(&o3cv);while(o3_hold)pthread_cond_wait(&o3cv,&o3m);pthread_mutex_unlock(&o3m);}
static void io7(unsigned *cases){
 pthread_t t;unsigned turns;
 /* (a) an Open before the start-up listing (no hint yet): probed, started and decided on the controller's own
  * turns, without the hint wait */
 setup();fe.ready_at_start=1;fe.cues=3;
 ub_test_ctl_lock();bd.first_done=0;bd.hint.held=0;bd.started_ms=0;ub_test_ctl_unlock();
 ub_test_ctl_threaded(1);   /* posts only wake: the turns below are the controller */
 open_path=X_PATH;assert(!pthread_create(&t,0,open_thread,0));
 for(;;){struct ub_life_view v;ub_life_view(&v);if(v.state==UB_LIFE_OPENING)break;sched_yield();}   /* admitted */
 for(turns=0;turns<10000&&__atomic_load_n(&open_rc,__ATOMIC_ACQUIRE)==-9;turns++){ub_test_ctl_turn();sched_yield();}
 assert(__atomic_load_n(&open_rc,__ATOMIC_ACQUIRE)!=-9);   /* decided within the turns (the hook's 10 s are the test's clock: never) */
 pthread_join(t,0);ub_test_ctl_threaded(0);
 assert(open_rc==0&&!bd.first_done&&fe.starts==1);
 ub_test_ctl_threaded(1);ub_test_ctl_turn();ub_test_ctl_threaded(0);   /* read at its start: committed on the next turn */
 assert(!bd.cand.phase&&!(bd.sm.pend&UB_SUBMEM_SEL)&&!bd.first_done);   /* committed before the start-up listing; sub.srt is no disc fact */
 (*cases)++;
 /* (b) the remembered file missing (its probe refused): the notice, no subtitles, sub.srt never probed (the owner's
  * rule), decided before the job's deadline */
 setup();fe.ready_at_start=1;fe.cues=3;fe.refuse="remembered";
 hint_fixture(UB_HINT_D_AUTOLOAD,0,"/mnt/usb/remembered.srt",0);   /* the disc's remembered file, in its hint */
 assert(ub_hook_open(UB_DEFAULT_SRT)==3&&!eng_now()&&fe.starts==0&&bd.hint_failed&&!bd.hint_autoload[0]);
 assert(fe.probes==2&&!strcmp(bd.state.message,UB_REMEMBERED_MISSING));   /* the remembered file twice (-2: D7), nothing else */
 assert(bd.state.subtitle_state==UB_SUBTITLE_UNAVAILABLE);   /* published: no subtitles */
 /* the notice ends with its playback: the next playback (a disc without a remembered file) shows none */
 copy(bd.state.cat_message,UB_REMEMBERED_MISSING,sizeof bd.state.cat_message);   /* as a listing after it said */
 assert(!ub_hook_close());fe.refuse=0;hint_fixture(UB_HINT_D_MEMORY,0,0,0);
 assert(ub_hook_open(UB_DEFAULT_SRT)==0&&!strcmp(fe.path,UB_DEFAULT_SRT)&&!bd.hint_failed);
 assert(strcmp(bd.state.message,UB_REMEMBERED_MISSING)&&strcmp(bd.state.cat_message,UB_REMEMBERED_MISSING));
 (*cases)++;
 /* (c) the remembered file's result after the job's deadline, before the hook's O3: nothing started, the hint
  * not changed (J6) */
 setup();fe.ready_at_start=1;fe.cues=3;fe.refuse="remembered";
 hint_fixture(UB_HINT_D_AUTOLOAD,0,"/mnt/usb/remembered.srt",0);   /* the disc's remembered file, in its hint */
 ub_test_io_mode(IO_STEPPED);ub_life_test_open_wait(60);o3_hold=1;o3_in=0;ub_life_test_seam=o3_seam;
 open_rc=-9;open_path=UB_DEFAULT_SRT;assert(!pthread_create(&t,0,open_thread,0));
 for(;;){struct ub_life_view v;ub_life_view(&v);if(v.open_phase==UB_OPEN_CLAIMED)break;sched_yield();}
 for(;;){int ph;ub_test_ctl_lock();ph=bd.cand.phase;ub_test_ctl_unlock();if(ph==CP_PROBING)break;sched_yield();}   /* decided (H1: the hint
                                                    * answered at the claim), its probe posted, before the clock moves */
 io_usleep(100000);   /* past the job's deadline */
 pthread_mutex_lock(&o3m);while(!o3_in)pthread_cond_wait(&o3cv,&o3m);pthread_mutex_unlock(&o3m);   /* the hook before O3 */
 run_steps();ub_test_tick();
 assert(fe.starts==0&&!bd.hint_failed&&bd.hint_autoload[0]&&!bd.cand.phase);
 pthread_mutex_lock(&o3m);o3_hold=0;pthread_cond_broadcast(&o3cv);pthread_mutex_unlock(&o3m);
 pthread_join(t,0);ub_life_test_seam=0;
 assert(open_rc==3&&!eng_now());
 (*cases)++;
 /* R40b (the owner's rule): the remembered file passed its probe and started (the Open decided, rc 0),
  * then failed: its notice, no subtitles, sub.srt never tried (it is there: fe.refuse names nothing) */
 /* (d) not a subtitle file */
 setup();fe.ready_at_start=0;fe.cues=3;
 hint_fixture(UB_HINT_D_AUTOLOAD,0,"/mnt/usb/remembered.srt",2250);
 assert(ub_hook_open(UB_DEFAULT_SRT)==0&&!strcmp(fe.path,"/mnt/usb/remembered.srt")&&fe.sync_ms==2250);
 assert(bd.cand.phase==CP_LOADING&&bd.cand.origin==CAND_NATURAL&&!bd.cand.scope.job);   /* decided */
 {int probes=fe.probes;
  fe.failed=1;fe.fail_code=UB_ENGINE_FAIL_PARSE;ub_test_tick();ub_test_tick();
  assert(fe.starts==1&&fe.probes==probes&&!eng_now()&&!bd.cand.phase&&bd.state.subtitle_state==UB_SUBTITLE_UNAVAILABLE);}
 assert(bd.hint_failed&&!bd.hint_autoload[0]&&!strcmp(bd.state.message,UB_REMEMBERED_MISSING));
 (*cases)++;
 /* (e) unreadable twice (its one silent retry first): the same */
 setup();fe.ready_at_start=0;fe.cues=3;
 hint_fixture(UB_HINT_D_AUTOLOAD,0,"/mnt/usb/remembered.srt",2250);
 assert(ub_hook_open(UB_DEFAULT_SRT)==0);
 fe.failed=1;fe.fail_code=UB_ENGINE_FAIL_FILE;ub_test_tick();ub_test_tick();
 assert(fe.starts==2&&!strcmp(fe.path,"/mnt/usb/remembered.srt")&&bd.cand.retried);   /* the remembered file's retry */
 fe.failed=1;fe.fail_code=UB_ENGINE_FAIL_FILE;ub_test_tick();ub_test_tick();
 assert(fe.starts==2&&!eng_now()&&!bd.cand.phase&&bd.hint_failed&&!strcmp(bd.state.message,UB_REMEMBERED_MISSING));
 (*cases)++;
 /* (f) never read by its due (T1): the same notice, no subtitles */
 setup();fe.ready_at_start=0;fe.cues=3;
 hint_fixture(UB_HINT_D_AUTOLOAD,0,"/mnt/usb/remembered.srt",0);
 assert(ub_hook_open(UB_DEFAULT_SRT)==0&&bd.cand.phase==CP_LOADING);
 io_usleep((UB_LOAD_DEADLINE_MS+1000u)*1000u);ub_test_tick();ub_test_tick();
 assert(fe.starts==1&&!bd.cand.phase&&!eng_now()&&bd.hint_failed&&bd.state.subtitle_state==UB_SUBTITLE_UNAVAILABLE);
 assert(!strcmp(bd.state.message,UB_REMEMBERED_MISSING));
 (*cases)++;
 /* (g) a disc without a remembered file: the player's own sub.srt, read and committed, no notice */
 setup();fe.ready_at_start=1;fe.cues=3;
 hint_fixture(UB_HINT_D_MEMORY,0,0,0);
 assert(ub_hook_open(UB_DEFAULT_SRT)==0&&!strcmp(fe.path,UB_DEFAULT_SRT)&&!bd.hint_failed);
 ub_test_tick();assert(bd.cur_committed&&!strcmp(bd.committed_path,UB_DEFAULT_SRT)&&strcmp(bd.state.message,UB_REMEMBERED_MISSING));
 (*cases)++;
}
/* ---- IO8: the retry and the return through the probe; deadlines before outcomes; the retry latch -------- */
/* D7: a probe that fails until the flaky_until-th probe (fe.probes counts every probe), then passes */
static int flaky_until;
static void flaky_probe(const char *p){on_probe(p);if(fe.probes>=flaky_until){fe.refuse=0;fe.probe_rc=0;}}
/* (l): from seq_from, the 1st probe (B) and the 3rd (the return's first of X) refused, every other passes */
static int seq_from;
static void seq_probe(const char *p){int k=fe.probes-seq_from;on_probe(p);fe.refuse=k==1?"B.srt":k==3?"sub.srt":0;}
/* the probes of path since counts_reset (on_probe's "P" entries) */
static unsigned probes_of(const char *path){
 char needle[UB_PATH_BYTES+4];unsigned n=0;const char *s;
 snprintf(needle,sizeof needle,"P%s;",path);
 pthread_mutex_lock(&fk);for(s=logbuf;(s=strstr(s,needle));s+=strlen(needle))n++;pthread_mutex_unlock(&fk);
 return n;
}
static void io8(unsigned *cases){
 uint32_t b;int starts;
 /* (a) a SELECT's transient failure: one silent retry through the probe, APPLIED once read */
 playing_x();list_files("/mnt/usb/B.srt",0,0);fe.ready_at_start=0;
 b=ask(UB_SUB_SELECT,"/mnt/usb/B.srt");ub_test_tick();
 fe.failed=1;fe.fail_code=UB_ENGINE_FAIL_FILE;ub_test_tick();   /* the retry probed and started */
 assert(bd.cand.phase==CP_LOADING&&bd.cand.retried&&bd.cand.origin==CAND_USER&&fe.starts==3);
 fe.ready=1;ub_test_tick();
 {const struct ub_sub_receipt *r=rc0(b);assert(r&&r->outcome==UB_BUS_O_APPLIED&&bd.explicit_selection&&(bd.sm.pend&UB_SUBMEM_LAST_DIR));}
 (*cases)++;
 /* (b) the retry refused by its probe: X back, REFUSED(the file's own reason, back = 1; R37: not START) */
 playing_x();list_files("/mnt/usb/B.srt",0,0);fe.ready_at_start=0;
 b=ask(UB_SUB_SELECT,"/mnt/usb/B.srt");ub_test_tick();
 fe.refuse="B.srt";fe.failed=1;fe.fail_code=UB_ENGINE_FAIL_FILE;ub_test_tick();
 assert(bd.cand.origin==CAND_RESTORE&&!strcmp(fe.path,X_PATH));
 fe.ready=1;ub_test_tick();
 {const struct ub_sub_receipt *r=rc0(b);assert(r&&r->outcome==UB_BUS_O_REFUSED&&r->detail==UB_SUBTITLE_WHY_UNREADABLE&&r->value==1);}
 (*cases)++;
 /* (c) a RESTORE that never reads (+ 4 s): recovery, REFUSED(why, 0) */
 playing_x();list_files("/mnt/usb/B.srt",0,0);fe.ready_at_start=0;
 b=ask(UB_SUB_SELECT,"/mnt/usb/B.srt");ub_test_tick();
 fe.failed=1;fe.fail_code=UB_ENGINE_FAIL_PARSE;ub_test_tick();   /* not transient: X back as a RESTORE */
 assert(bd.cand.origin==CAND_RESTORE&&bd.cand.phase==CP_LOADING);
 io_usleep((UB_LOAD_DEADLINE_MS+UB_RESTORE_EXTRA_MS-1000u)*1000u);ub_test_tick();assert(bd.cand.phase);   /* within 14 s */
 io_usleep(2000u*1000u);ub_test_tick();
 {const struct ub_sub_receipt *r=rc0(b);assert(r&&r->outcome==UB_BUS_O_REFUSED&&r->value==0&&bd.recovery.held&&!bd.cand.phase);}
 (*cases)++;
 /* (d) a probe result after the deadline: the deadline first (TIMEOUT), X never stopped */
 playing_x();list_files("/mnt/usb/B.srt",0,0);ub_test_io_mode(IO_STEPPED);
 b=ask(UB_SUB_SELECT,"/mnt/usb/B.srt");
 io_usleep((UB_LOAD_DEADLINE_MS+1000u)*1000u);run_steps();
 {const struct ub_sub_receipt *r=rc0(b);assert(r&&r->outcome==UB_BUS_O_REFUSED&&r->detail==UB_SUBTITLE_WHY_TIMEOUT&&fe.stops==0&&fe.starts==1);}
 (*cases)++;
 /* (f) a decided natural Open's transient failure: its retry starts (loaded, not a second decision) and its READY
  * publishes the natural selection */
 setup();fe.ready_at_start=0;fe.cues=3;
 assert(ub_hook_open(X_PATH)==0&&bd.cand.phase==CP_LOADING&&bd.cand.origin==CAND_NATURAL);
 fe.failed=1;fe.fail_code=UB_ENGINE_FAIL_FILE;ub_test_tick();
 assert(fe.starts==2&&eng_now()==&fake_engine&&bd.cand.phase==CP_LOADING&&bd.cand.retried);
 fe.ready=1;ub_test_tick();
 assert(!bd.cand.phase&&bd.cur_committed&&!strcmp(bd.committed_path,X_PATH)&&eng_now()==&fake_engine);
 (*cases)++;
 /* (e) the committed engine's retry: its new session latched, a failure of it after READY retries no more */
 playing_x();
 fe.failed=1;fe.fail_code=UB_ENGINE_FAIL_FILE;ub_test_tick();ub_test_tick();
 assert(fe.starts==2&&bd.retry_session==fe.session&&!bd.cand.phase);
 starts=fe.starts;fe.failed=1;fe.fail_code=UB_ENGINE_FAIL_FILE;ub_test_tick();ub_test_tick();
 assert(fe.starts==starts&&bd.recovery.held);
 (*cases)++;
 /* D7: a transient USB error at the probe (TEXT's -2 open, -3 read) gets the same probe once more,
  * silently, within the candidate's one deadline (J5) */
 /* (g) -2 once: probed again, APPLIED */
 playing_x();list_files("/mnt/usb/flaky.srt",0,0);counts_reset();
 fe.refuse="flaky";flaky_until=fe.probes+2;fe.on_probe=flaky_probe;
 b=ask(UB_SUB_SELECT,"/mnt/usb/flaky.srt");ub_test_tick();ub_test_tick();ub_test_tick();
 {const struct ub_sub_receipt *r=rc0(b);assert(r&&r->outcome==UB_BUS_O_APPLIED&&probes_of("/mnt/usb/flaky.srt")==2&&!strcmp(fe.path,"/mnt/usb/flaky.srt"));}
 fe.on_probe=on_probe;fe.refuse="bad";
 (*cases)++;
 /* (h) -2 every time: probed twice, never more; X back, REFUSED(UNREADABLE, back = 1) */
 playing_x();list_files("/mnt/usb/gone.srt",0,0);counts_reset();fe.refuse="gone";
 b=ask(UB_SUB_SELECT,"/mnt/usb/gone.srt");ub_test_tick();ub_test_tick();ub_test_tick();ub_test_tick();
 {const struct ub_sub_receipt *r=rc0(b);assert(r&&r->outcome==UB_BUS_O_REFUSED&&r->detail==UB_SUBTITLE_WHY_UNREADABLE&&probes_of("/mnt/usb/gone.srt")==2);}
 fe.refuse="bad";
 (*cases)++;
 /* (i) TEXT's -3 (not read) once: probed again, APPLIED */
 playing_x();list_files("/mnt/usb/C.srt",0,0);counts_reset();
 fe.probe_rc=-3;flaky_until=fe.probes+2;fe.on_probe=flaky_probe;
 b=ask(UB_SUB_SELECT,"/mnt/usb/C.srt");ub_test_tick();ub_test_tick();ub_test_tick();
 {const struct ub_sub_receipt *r=rc0(b);assert(r&&r->outcome==UB_BUS_O_APPLIED&&probes_of("/mnt/usb/C.srt")==2);}
 fe.on_probe=on_probe;fe.probe_rc=0;
 (*cases)++;
 /* (j) which refusals are transient: PGS's -3 is "not a PGS stream" (no second probe), -1 a build without its platform */
 assert(probe_transient(&fake_engine,-2)&&probe_transient(&fake_engine,-3)&&probe_transient(&ub_engine_pgs,-2));
 assert(!probe_transient(&ub_engine_pgs,-3)&&!probe_transient(&fake_engine,-1)&&!probe_transient(&ub_engine_pgs,-1));
 (*cases)++;
 /* (l) one re-probe per file: B refused once (its re-probe passes), started, not subtitles; the return's first probe of X
  * refused once: X probed again (its own re-probe), X back, REFUSED(B's reason, back = 1) */
 playing_x();list_files("/mnt/usb/B.srt",0,0);counts_reset();fe.ready_at_start=0;
 seq_from=fe.probes;fe.on_probe=seq_probe;
 b=ask(UB_SUB_SELECT,"/mnt/usb/B.srt");ub_test_tick();ub_test_tick();ub_test_tick();
 assert(bd.cand.phase==CP_LOADING&&!strcmp(fe.path,"/mnt/usb/B.srt")&&probes_of("/mnt/usb/B.srt")==2);
 fe.ready_at_start=1;fe.failed=1;fe.fail_code=UB_ENGINE_FAIL_PARSE;ub_test_tick();ub_test_tick();ub_test_tick();ub_test_tick();
 {const struct ub_sub_receipt *r=rc0(b);
  assert(r&&r->outcome==UB_BUS_O_REFUSED&&r->detail==UB_SUBTITLE_WHY_NOT_SUBTITLES&&r->value==1&&probes_of(X_PATH)==2&&!strcmp(fe.path,X_PATH));}
 fe.on_probe=on_probe;fe.refuse="bad";
 (*cases)++;
 /* (m) a transient refusal read after the due: TIMEOUT, never a second probe (the re-probe follows the scope's check) */
 playing_x();list_files("/mnt/usb/gone.srt",0,0);counts_reset();ub_test_io_mode(IO_STEPPED);fe.refuse="gone";
 b=ask(UB_SUB_SELECT,"/mnt/usb/gone.srt");
 io_usleep((UB_LOAD_DEADLINE_MS+1000u)*1000u);run_steps();ub_test_tick();run_steps();
 {const struct ub_sub_receipt *r=rc0(b);assert(r&&r->outcome==UB_BUS_O_REFUSED&&r->detail==UB_SUBTITLE_WHY_TIMEOUT&&probes_of("/mnt/usb/gone.srt")==1);}
 fe.refuse="bad";
 (*cases)++;
 /* (k) the second probe's result after the due: TIMEOUT (the retry never moves J5), X never stopped */
 playing_x();list_files("/mnt/usb/flaky.srt",0,0);counts_reset();ub_test_io_mode(IO_STEPPED);
 fe.refuse="flaky";flaky_until=fe.probes+2;fe.on_probe=flaky_probe;
 b=ask(UB_SUB_SELECT,"/mnt/usb/flaky.srt");
 {int w;assert(ub_io_step(&w));}   /* the first probe refused: the second posted, not run */
 io_usleep((UB_LOAD_DEADLINE_MS+1000u)*1000u);run_steps();ub_test_tick();
 {const struct ub_sub_receipt *r=rc0(b);assert(r&&r->outcome==UB_BUS_O_REFUSED&&r->detail==UB_SUBTITLE_WHY_TIMEOUT&&fe.stops==0&&fe.starts==1&&probes_of("/mnt/usb/flaky.srt")==2);}
 fe.on_probe=on_probe;fe.refuse="bad";
 (*cases)++;
}

/* ---- D5: an APPLIED SELECT's value: content | lost << 8 from the snapshot that
 * commits; a NORMAL load with nothing lost 0 ---------------------------------------------------------------------------- */
static void io_d5(unsigned *cases){
 static const uint32_t bits[]={UB_LOST_SKIPPED,UB_LOST_CUT,UB_LOST_REPLACED,UB_LOST_NOFONT,UB_LOST_RTL,UB_LOST_SKIPPED|UB_LOST_RTL};
 uint32_t b,a;
 /* (a) nothing lost: 0, as before D5 */
 playing_x();list_files("/mnt/usb/B.srt",0,0);fe.lost=0;
 b=ask(UB_SUB_SELECT,"/mnt/usb/B.srt");ub_test_tick();ub_test_tick();
 {const struct ub_sub_receipt *r=rc0(b);assert(r&&r->outcome==UB_BUS_O_APPLIED&&r->detail==UB_SUBTITLE_NORMAL&&r->value==0);}
 (*cases)++;
 /* (b) each loss, and two: PARTIAL with the bits */
 for(unsigned i=0;i<sizeof bits/sizeof *bits;i++){
  playing_x();list_files("/mnt/usb/B.srt",0,0);
  fe.content_set=1;fe.content=UB_CONTENT_PARTIAL;fe.usable=3;fe.lost=bits[i];
  b=ask(UB_SUB_SELECT,"/mnt/usb/B.srt");ub_test_tick();ub_test_tick();
  {const struct ub_sub_receipt *r=rc0(b);
   assert(r&&r->outcome==UB_BUS_O_APPLIED&&r->detail==UB_SUBTITLE_NORMAL&&r->value==UB_SUB_LOADED(UB_CONTENT_PARTIAL,bits[i]));
   assert(UB_SUB_LOADED_CONTENT(r->value)==UB_CONTENT_PARTIAL&&UB_SUB_LOADED_LOST(r->value)==bits[i]&&!UB_SUB_LOADED_RESERVED(r->value));}
  fe.content_set=0;fe.lost=0;
 }
 (*cases)++;
 /* (c) nothing usable, blocks that could not be read: EMPTY, its content and SKIPPED */
 playing_x();list_files("/mnt/usb/B.srt",0,0);
 fe.cues=0;fe.content_set=1;fe.content=UB_CONTENT_EMPTY;fe.usable=0;fe.lost=UB_LOST_SKIPPED;
 b=ask(UB_SUB_SELECT,"/mnt/usb/B.srt");ub_test_tick();ub_test_tick();
 {const struct ub_sub_receipt *r=rc0(b);
  assert(r&&r->outcome==UB_BUS_O_APPLIED&&r->detail==UB_SUBTITLE_EMPTY&&r->value==UB_SUB_LOADED(UB_CONTENT_EMPTY,UB_LOST_SKIPPED));}
 fe.content_set=0;fe.lost=0;fe.cues=3;
 (*cases)++;
 /* (d) A1: a read candidate committed by a newer SELECT's admission carries its own value */
 playing_x();list_files("/mnt/usb/A.srt","/mnt/usb/B.srt",0);
 fe.content_set=1;fe.content=UB_CONTENT_PARTIAL;fe.usable=3;fe.lost=UB_LOST_RTL;
 a=ask(UB_SUB_SELECT,"/mnt/usb/A.srt");assert(bd.cand.phase==CP_LOADING);   /* read at its start, not yet ticked */
 ub_test_io_mode(IO_STEPPED);
 b=ask(UB_SUB_SELECT,"/mnt/usb/B.srt");   /* A1 reads A's snapshot at this admission */
 fe.lost=0;fe.content_set=0;
 {const struct ub_sub_receipt *r=rc0(a);assert(r&&r->outcome==UB_BUS_O_APPLIED&&r->value==UB_SUB_LOADED(UB_CONTENT_PARTIAL,UB_LOST_RTL));}
 run_steps();ub_test_tick();ub_test_tick();
 {const struct ub_sub_receipt *r=rc0(b);assert(r&&r->outcome==UB_BUS_O_APPLIED&&r->value==0);}   /* B: its own, nothing lost */
 (*cases)++;
}

/* ---- G7b: the process exit (SessionEnd(0) closes the libufs gate) while a listing's folder is being read ---- */
/* the slice's next read is refused (UB_BD_UFS_EXITING, no restart), its folder still closed (a release is always
 * admitted), nothing left open; the result says nothing about the stick: STALE "Playback changed", not the K1
 * bracket's "USB stick changed" (pick_publish's closing check) */
static uint32_t g7b_now(void){return 0;}
static void g7b(unsigned *cases){
 uint32_t id;struct ub_sub_state st;struct ub_bd_ufs_counts c;
 setup();add("/mnt/usb/sub/");add("/mnt/usb/sub/a.srt");add("/mnt/usb/sub/b.srt");add("/mnt/usb/sub/c.srt");
 ub_test_io_mode(IO_STEPPED);
 id=req_send(UB_SUB_Q_LIST,"/mnt/usb/sub");
 pthread_mutex_lock(&fk);exit_at_readdir=1;pthread_mutex_unlock(&fk);
 run_steps();
 ub_test_refresh(&st);assert(ub_receipt_find(&st,id)!=0);
 assert(ub_bd_ufs_closing()&&opendirs==1&&readdirs==1&&sh_ok==1);           /* one folder read, then refused; no restart */
 assert(strstr(logbuf,"C/mnt/usb/sub;")!=0);                                /* its folder closed */
 assert(!ub_bd_ufs_quiesce(g7b_now,0,&c)&&!c.inflight&&!c.files&&!c.dirs);  /* nothing in flight, nothing open */
 assert(st.cat_result==UB_STALE&&!strcmp(st.cat_message,"Playback changed; refresh the menu"));
 (*cases)++;
}

int main(void){
 unsigned cases=0;
 picker_world();
 lt21_threaded(&cases);lt21_lock_wait(&cases);
 io4(&cases);io5(&cases);io6(&cases);io9(&cases);io10(&cases);
 io1(&cases);io2(&cases);io3(&cases);io4b(&cases);io7(&cases);io8(&cases);io_d5(&cases);g7b(&cases);
 ub_test_reset();
 printf("io_test passed: %u cases; LT21 (a probe waits one slice, also in a lock wait; no hold between slices), IO4 (the header with its answer), IO5 (supersede, cancel, the cell), IO6 (START's deadline), IO9 (bootstrap), IO10 (per-slice hold and bracket), G7b (a listing at the process exit: refused, closed, STALE)\n",cases);
 return 0;
}
