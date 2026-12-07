/* bdplay's half of the end-to-end test (tests/integration/dispsrv_bdplay_e2e.c starts it in a child process): the real
 * controller with its loop on a thread of its own serving bdplay.sock (the real bus server) and its engage.sock client,
 * the io thread real, the test engine (tests/hosts/bdplay/fake_engine.h) in TEXT's place, the USB stick a fake folder
 * /mnt/usb/sub with a.srt and b.srt. engage is faked on a real bus server in this process (tests/hosts/bdplay/
 * engage_fake.h): the start-up hint, the facts and the user's sync save, the store's receipts given when the
 * parent says so. The parent drives it over a pipe, one byte per command, one byte of answer. */
#define _GNU_SOURCE
#define UB_HOST_TEST 1
#include <pthread.h>
static char play_path[160],lock_path[160];
#define UB_PLAY_DAT play_path
#define UB_PLAY_LOCK lock_path
#include "tests/hosts/bdplay/bdplay_units.h"
#include "tests/hosts/bdplay/picker_world.h"
#include "tests/hosts/bdplay/fake_engine.h"
#include "tests/hosts/bdplay/engage_fake.h"
#include <sys/stat.h>
void ub_test_srv(int on);
void ub_test_link(int on);

/* the stick: /mnt/usb/sub holds a.srt and b.srt (any folder lists the same two) */
static const char *const dir_names[]={"a.srt","b.srt",0};
static __thread unsigned dir_next;
int UFS_OpenDir(const char *p,uint32_t *h){(void)p;*h=1;dir_next=0;return 0;}
int UFS_ReadDir(uint32_t h,void *rec,void **res){
 unsigned char *r=rec;(void)h;
 if(!dir_names[dir_next]){*res=0;return 0;}
 r[10]=8;snprintf((char *)r+11,0x100,"%s",dir_names[dir_next]);dir_next++;*res=rec;return 0;
}
int UFS_CloseDir(uint32_t h){(void)h;return 0;}

static uint32_t clock_v=1;static unsigned char loaded_v;
static pthread_t ctl_t,io_t;
static unsigned stages_at_restart;
static uint8_t saved_kept;   /* 'b' / 'B': STATUS's save code while it is rendered undecodable */
static void play_reset(void){
 unsigned char rec[8]={(unsigned char)-8,0,0,0,0,1,0,0};int fd=open(play_path,O_WRONLY|O_CREAT|O_TRUNC,0600);
 if(fd>=0){if(write(fd,rec,8)!=8)perror("play_dat");close(fd);}
}
static void paths(void){
 char d[96];snprintf(d,sizeof d,"/tmp/ub820-e2e-bdplay-%d",(int)getpid());mkdir(d,0700);
 snprintf(play_path,sizeof play_path,"%s/play",d);snprintf(lock_path,sizeof lock_path,"%s/lock",d);
}
/* the store's receipt of the COMMIT engage holds deferred: 'y' settled, 'n' none pending */
static char settle(int32_t saved,int32_t reason,int32_t gen){
 if(!ef_pending())return 'n';
 ef_settle(saved,reason,gen);
 for(int i=0;i<200&&ef_pending();i++)usleep(5000);
 return ef_pending()?'n':'y';
}
/* the newest encoding fact engage admitted: its encoding as a digit, '0' none, 'k' another file's key */
static char enc_staged(void){
 char r='0';
 ef_lock();
 if(ef->enc_stages){const struct ub_enc_delta *d=&ef->enc_log[(ef->enc_stages-1)%EF_LOG];r=d->key[0]!=0x5a||d->key[31]!=0x5a?'k':(char)('0'+d->enc);}
 ef_unlock();
 return r;
}
/* the facts engage holds for the disc after its restart: 'y' a stage with the chosen file, the display and the folder */
static char restaged(void){
 char r='n';
 ef_lock();
 for(unsigned k=stages_at_restart;k<ef->stages;k++){
  const struct ub_submem_delta *d=&ef->stage_log[k%EF_LOG];
  if((d->set&(UB_SUBMEM_SEL|UB_SUBMEM_DISPLAY|UB_SUBMEM_LAST_DIR))==(UB_SUBMEM_SEL|UB_SUBMEM_DISPLAY|UB_SUBMEM_LAST_DIR)&&
     !strcmp(d->file,"/mnt/usb/sub/b.srt")&&!strcmp(d->last_dir,"/mnt/usb/sub"))r='y';
 }
 ef_unlock();
 return r;
}
int e2e_bdplay_main(int cmd_fd,int ack_fd);
void e2e_engage_in_child(void);
int e2e_bdplay_main(int cmd_fd,int ack_fd){
 struct ub_api a;struct ub_bdplay_hint h;char c,r;
 paths();picker_world();
 memset(&a,0,sizeof a);a.clock=&clock_v;a.loaded=&loaded_v;
 ub_test_bind(&a);ub_test_reset();fe_use();fe.ready_at_start=1;fe.cues=4;fe.line_ready=1;memset(fe.key,0x5a,32);loaded_v=0;
 play_reset();
 memset(&h,0,sizeof h);h.known=UB_HINT_K_DISC|UB_HINT_K_SUBMEM;h.disc_flags=UB_HINT_D_START_DIR|UB_HINT_D_MEMORY;
 memcpy(h.disc_id,"0123456789abcdef0123456789abcdef",33);strcpy(h.start_dir,"/mnt/usb/sub");h.start_on=-1;h.start_position=-8;h.precision_on=1;
 h.known|=UB_HINT_K_BRIGHTNESS;h.brightness_percent=100;   /* GREEN offered: the level engage keeps (4.2 bit3) */
 ef_on_birth=e2e_engage_in_child;ef_start(&h);   /* engage: a process of its own, before this one's threads */
 ub_test_link(1);ub_test_srv(1);
 ub_test_io_mode(IO_THREADED);if(pthread_create(&io_t,0,ub_io_main,0))return 2;ub_test_io_thread(io_t);
 if(pthread_create(&ctl_t,0,ub_ctl_main,0))return 2;
 for(;;){
  if(read(cmd_fd,&c,1)!=1)return 3;
  r='y';
  switch(c){
  case 'O':r=ub_hook_open("/mnt/usb/sub/a.srt")==0?'y':'n';break;   /* the player's natural Open (its own file) */
  case 'H':ub_test_ctl_lock();fe.ready_at_start=0;ub_test_ctl_unlock();break;   /* files from now on stay loading */
  case 'L':ub_test_ctl_lock();r=bd.first_done&&bd.state.cat_rev?'y':'n';ub_test_ctl_unlock();break;   /* a catalogue published */
  case 'D':r=ef_pending()?'y':'n';break;                                     /* engage holds a COMMIT deferred */
  case 'U':{uint64_t now=0;   /* P3's seam: the sync COMMIT staged longer ago than UB_SYNC_COMMIT_WAIT_MS (no store answer) */
   if(ub_payload_now_ms(&now)){r='n';break;}
   ub_test_ctl_lock();r=bd.brightness.phase==UB_SUB_PHASE_COMMIT&&bd.brightness.param==UB_LIVE_SYNC?'y':'n';
   if(r=='y'){bd.sm.commit.scope.due=(uint32_t)now-1u;}
   ub_test_ctl_unlock();ub_ctl_wake();break;}
  case 'e':ub_test_ctl_lock();r=(char)('0'+bd.brightness.phase);ub_test_ctl_unlock();break;   /* the controller's live edit: its phase */
  /* STATUS rendered with a save code past the reader's range (a drift of either end's grammar), and back */
  case 'b':ub_test_ctl_lock();saved_kept=bd.state.sync_saved.saved;bd.state.sync_saved.saved=(uint8_t)UB_SYNC_SAVE_END;bd.status_dirty=1;ub_test_ctl_unlock();ub_ctl_wake();break;
  /* the controller's loop held (it takes this lock every turn: the bus server writes and reads nothing), and freed;
   * no other command may come between the two */
  case 'z':ub_test_ctl_lock();break;
  case 'Z':ub_test_ctl_unlock();break;
  case 'B':ub_test_ctl_lock();bd.state.sync_saved.saved=saved_kept;bd.status_dirty=1;ub_test_ctl_unlock();ub_ctl_wake();break;
  case 'S':r=settle(UB_STORE_SAVED,UB_STORE_W_NONE,5);break;                 /* the store: SAVED on media_gen 5 */
  case 'N':r=settle(UB_STORE_NOT_SAVED,UB_STORE_W_IO,0);break;               /* NOT_SAVED (a USB error) */
  case 'P':r=settle(UB_STORE_NOT_SAVED,UB_STORE_W_SUPERSEDED,0);break;       /* superseded at the freeze */
  case 'E':   /* TEXT's record for the running file: the offer (its session, a new seq, the file's key) */
   ub_test_ctl_lock();snapshot();
   bd.enc_rec.session=bd.state.text_session;bd.enc_rec.seq++;memcpy(bd.enc_rec.key,fe.key,32);
   snprintf(bd.enc_rec.path,sizeof bd.enc_rec.path,"%s",bd.state.current);bd.enc_rec.count=2;bd.enc_rec.asked=2;bd.enc_rec.flags=UB_ENC_ASK;
   bd.enc_rec.cand[0].enc=4;bd.enc_rec.cand[1].enc=6;r=bd.enc_rec.session?'y':'n';
   ub_test_ctl_unlock();ub_ctl_wake();break;
  case 'C':ub_test_ctl_lock();fe.enc_outcome=1;ub_test_ctl_unlock();ub_ctl_wake();break;   /* TEXT read the file that way */
  case 'R':r=enc_staged();break;
  case 'X':stages_at_restart=ef_count(&ef->stages);ef_restart();break;   /* a new engage incarnation (another process) */
  case 'F':r=restaged();break;
  case 'g':{struct ub_style_green g;ef_lock();g=ef->green_last;r=ef->greens&&ef->green_pending&&g.percent==90&&!g.is_text&&!g.scope?'y':'n';ef_unlock();break;}   /* GREEN deferred at engage */
  case 'G':if(!ef_green_pending()){r='n';break;}ef_green_settle(UB_STORE_SAVED,UB_STORE_W_NONE,5);for(int i=0;i<200&&ef_green_pending();i++)usleep(5000);r=ef_green_pending()?'n':'y';break;
  case 'V':{struct ub_text_room_facts f;memset(&f,0,sizeof f);f.profile=UB_SUB_RP_SDR;f.subtitles=UB_SUB_RS_TEXT;f.canvas=1;   /* TEXT's env step's view */
   ub_test_ctl_lock();test_room_engine=f;test_room_engine_on=1;ub_test_ctl_unlock();ub_ctl_wake();break;}   /* published by the controller's turn */
  case 'p':   /* the room's request TEXT holds: its seq as a digit, 'n' none, 'x' another look than the parent's */
   pthread_mutex_lock(&ub_text_room_in.lock);
   r=!ub_text_room_in.live?'n':ub_text_room_in.n!=16u||memcmp(ub_text_room_in.look,"preset = yellow\n",16)||ub_text_room_in.plate!=4||
     ub_text_room_in.frame!=2||ub_text_room_in.sample!=1?'x':(char)('0'+(ub_text_room_in.seq%10u));
   pthread_mutex_unlock(&ub_text_room_in.lock);break;
  case 'o':   /* another session's connection ends */
   ub_test_ctl_lock();r=bd.room.live?'y':'n';sv_session(bd.room.session+7u,UB_BUS_END_DETACHED);ub_test_ctl_unlock();break;
  case 'w':   /* TEXT drew the room's picture (as its presenter records it): posted to the controller */
   pthread_mutex_lock(&ub_text_room_in.lock);
   if(ub_text_room_in.live){ub_text_room_in.shown_count++;ub_text_room_in.shown_req=ub_text_room_in.req;ub_text_room_in.shown_owner=ub_text_room_in.owner;ub_text_room_in.shown_seq=ub_text_room_in.seq;ub_text_room_in.shown_us=1234;}
   else r='n';
   pthread_mutex_unlock(&ub_text_room_in.lock);
   ub_text_post();break;
  case 'Q':return write(ack_fd,&r,1)==1?0:4;   /* answered, then the process ends (its threads with it) */
  default:r='?';
  }
  if(write(ack_fd,&r,1)!=1)return 4;
 }
}
