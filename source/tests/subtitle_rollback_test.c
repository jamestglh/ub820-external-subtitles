/* replace_file() when both the new file and the rollback to the previous one
 * fail (corrupt file, USB hiccup). Stock esl_tst_Start (apl_meda_bdplay
 * 0x1de9c) clears its storage before parsing; stock esl_tst_Update (0x20134)
 * stores its display argument, so the Update(0) that hides the empty engine
 * also clears the display flag. The viewer's choice must survive that: the
 * next successful RELOAD shows the subtitles again with the saved style. */
#define UB_HOST_TEST 1
#define UB_PLAY_DAT "/tmp/ub820-rollback-test.play"
#define UB_PLAY_LOCK "/tmp/ub820-rollback-test.lock"
#include "../modules/external_subtitles/backend.c"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>

static pthread_mutex_t mtx=PTHREAD_MUTEX_INITIALIZER;
static uint32_t active=1,parser=0x1000,display=1,coarse=50,parsed=1,fail_starts;
static int32_t attrs[5]={0,3,8,1,0},applied[5];
static unsigned char loaded=1;
static unsigned attr_calls;
static int start(const char *path){(void)path;if(fail_starts){parsed=0;return 7;}parsed=1;return 0;}
static int update(uint32_t on,uint32_t seconds){
 (void)seconds;
 if(!on){display=0;return 1;}
 if(!parsed)return 7;
 display=1;return 0;
}
static int set_display(uint32_t mode){display=mode==0;return 0;}
static int set_attr(const int32_t *a){attr_calls++;memcpy(applied,a,sizeof applied);for(int i=1;i<5;i++)attrs[i]=a[i];return 0;}
static void noop(uint32_t x){(void)x;}
int UFS_OpenDir(const char *p,uint32_t *h){(void)p;(void)h;return -1;}
int UFS_ReadDir(uint32_t h,void *p,uint32_t *n){(void)h;(void)p;(void)n;return -1;}
int UFS_CloseDir(uint32_t h){(void)h;return 0;}

/* The stock srt thread's brief play_dat read: hold the lock, then let go. */
static void *brief_holder(void *fd){usleep(5000);flock(*(int *)fd,LOCK_UN);return 0;}
static int request(uint32_t seq,uint32_t op,const char *path,struct ub_status *out){
 struct ub_request r;memset(&r,0,sizeof r);
 r.magic=UB_MAGIC;r.version=UB_VERSION;r.seq=seq;r.epoch=state.epoch;r.op=op;
 if(path)copy(r.path,path,sizeof r.path);
 return ub_test_process(&r,out);
}
int main(void){
 unsigned char record[8]={(unsigned char)(signed char)-8,0,0,0,0,1,0,0};
 struct ub_api a;struct ub_status st;int fd,rc;
 fd=open(UB_PLAY_DAT,O_WRONLY|O_CREAT|O_TRUNC,0600);assert(fd>=0&&write(fd,record,8)==8);close(fd);
 memset(&a,0,sizeof a);
 a.start=start;a.dirty=noop;a.seek=noop;a.update=update;a.set_attr=set_attr;a.set_display=set_display;
 a.active=&active;a.parser=&parser;a.display=&display;a.clock=&coarse;a.attrs=attrs;a.loaded=&loaded;a.mutex=&mtx;
 ub_test_bind(&a);ub_test_reset();atomic_write(&session,1);
 /* A.srt is loaded and shown; B.srt is listed. */
 copy(current_path,"/mnt/usb/sub/A.srt",sizeof current_path);
 state.count=2;
 state.items[0].kind=UB_KIND_FILE;copy(state.items[0].path,"/mnt/usb/sub/A.srt",UB_PATH_BYTES);
 state.items[1].kind=UB_KIND_FILE;copy(state.items[1].path,"/mnt/usb/sub/B.srt",UB_PATH_BYTES);
 /* B fails to parse, and the rollback to A fails too. */
 fail_starts=1;
 rc=request(1,UB_OP_SELECT,"/mnt/usb/sub/B.srt",&st);
 assert(rc==UB_PARSE_ERROR&&strstr(st.message,"choose another"));
 assert(!display&&restore_pending&&preferred_enabled==1);
 assert(!strcmp(current_path,"/mnt/usb/sub/A.srt")); /* RELOAD retries it */
 /* A status snapshot of the empty engine must not turn that forced Off into
  * the viewer's choice. */
 snapshot();assert(preferred_enabled==1&&restore_pending);
 /* The stick recovers: RELOAD shows A again, with the saved style. */
 /* Nothing is parsed now, but playback did not change (CP-1): On reports
  * the empty engine and keeps the choice for the next successful RELOAD.
  * Off then On proves the On choice itself is retained. */
 {uint32_t stable=atomic_read(&lifecycle);
  rc=request(2,UB_OP_OFF,0,&st);assert(rc==UB_OK&&!display&&!preferred_enabled&&restore_pending);
  rc=request(3,UB_OP_ON,0,&st);
  assert(rc==UB_PARSE_ERROR&&strstr(st.message,"No subtitle loaded")&&!strstr(st.message,"Playback changed"));
  assert(stable==atomic_read(&lifecycle)&&!display&&preferred_enabled==1&&restore_pending&&parse_empty);}
 fail_starts=0;attr_calls=0;
 rc=request(4,UB_OP_RELOAD,0,&st);
 assert(rc==UB_OK&&display==1&&!restore_pending&&!parse_empty&&attr_calls==1);
 assert(applied[1]==3&&applied[2]==8&&applied[3]==1);
 assert(!strstr(st.message,"remains off"));
 /* On/Off waits out a brief stock hold of the play_dat lock; a lock that
  * stays held is reported as busy, with the display unchanged. */
 {int holder=open(UB_PLAY_LOCK,O_RDWR|O_CREAT,0600);pthread_t t;
  assert(holder>=0&&!flock(holder,LOCK_EX));
  rc=request(5,UB_OP_OFF,0,&st);assert(rc==UB_BUSY&&display==1&&strstr(st.message,"busy"));
  assert(!pthread_create(&t,0,brief_holder,&holder));
  rc=request(6,UB_OP_OFF,0,&st);pthread_join(t,0);assert(rc==UB_OK&&display==0);
  close(holder);}
 unlink(UB_PLAY_DAT);unlink(UB_PLAY_LOCK);
 puts("subtitle_rollback_test passed: a failed load and failed rollback keep the display choice for the next RELOAD; On over an empty parser is not a playback change; On/Off waits out a brief play_dat hold");
 return 0;
}
