/* UB820 1.82 in-process subtitle controller.  Workspace build only.
 * The supervisor verifies firmware bytes, relocates this PIC object, fills
 * the four original trampolines, then installs hooks.  No ELF constructors.
 */
#define _GNU_SOURCE
#include "protocol.h"
#include <stddef.h>
#include <stdio.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/file.h>
#include <pthread.h>
#include <poll.h>
#include <signal.h>
#include "../../core/payload_thread.h"
#include "precision_render.h"
#include "precision_transport.h"
#include "precision_wake.h"
#include "luminance.h"
#include "brightness_io.h"
#include "sub_memory_protocol.h"
extern int UFS_OpenDir(const char *, uint32_t *);
extern int UFS_ReadDir(uint32_t, void *, uint32_t *);
extern int UFS_CloseDir(uint32_t);
extern int TiSetForeground(void *,void *,uint32_t);

#ifndef UB_PLAY_DAT
#define UB_PLAY_DAT "/tmp/apl_play3dlib_play_dat.dat"
#define UB_PLAY_LOCK "/tmp/apl_play3dlib_3ddynamic_lock"
#endif

int (*ub_original_open)(const char *);
int (*ub_original_draw)(uint32_t);
int (*ub_original_close)(void);
int (*ub_original_update)(uint32_t,uint32_t);

struct ub_api {
 int (*start)(const char *);
 void (*dirty)(uint32_t);
 void (*seek)(uint32_t);
 int (*update)(uint32_t, uint32_t);
 int (*set_attr)(const int32_t *);
 int (*set_display)(uint32_t);
 volatile uint32_t *active, *parser, *display, *clock;
 volatile int32_t *attrs;
 volatile unsigned char *loaded;
 void *mutex;
 const char *native_path;
 int (*set_foreground)(void *,void *,uint32_t);
 void *volatile *ti_display;
 void *volatile *text_gc;
};

#ifndef UB_HOST_TEST
static struct ub_api api = {
 (int (*)(const char *))0x1de9d,
 (void (*)(uint32_t))0x1d7a9,
 (void (*)(uint32_t))0x1d731,
 (int (*)(uint32_t,uint32_t))0x20135,
 (int (*)(const int32_t *))0x1d2ad,
 (int (*)(uint32_t))0x1d4e1,
 (volatile uint32_t *)0x45728, (volatile uint32_t *)0x459fc,
 (volatile uint32_t *)0x45e30, (volatile uint32_t *)0x4440c,
 (volatile int32_t *)0x4623c, (volatile unsigned char *)0x434e8,
 (void *)0x45710, (const char *)0x45e38,
 TiSetForeground,(void *volatile *)0x45734,(void *volatile *)0x45748
};
#else
static struct ub_api api;
#endif

static struct ub_status state;
static volatile uint32_t gate, started, closing, lifecycle, session;
static unsigned session_ended; /* gate held: only a subsequent Open starts another session */
static uint32_t initialized, last_seq, preferred_enabled, saved_attrs_valid, status_dirty, explicit_selection;
/* 1 while saved_attrs/preferred_enabled hold a style and display that an Open
 * accepted but that are not yet in effect: snapshots keep them, and the next
 * selection applies them again instead of taking the engine's fields. */
static uint32_t restore_pending;
/* gate held. 1 after a failed load whose rollback also failed: the engine and
 * parser pointer live on, but no file is parsed (native Update cannot draw).
 * Cleared by any successful parse and when the engine is gone. */
static uint32_t parse_empty;
static int32_t saved_attrs[5];
static unsigned text_level=UB_TEXT_LEVEL_DEFAULT;
static struct {
 struct ub_brightness_seed seed;
 unsigned seed_ok,seed_pending,fault;
 uint64_t born;
 uint32_t phase,id,epoch,owner;
 uint64_t owner_born;
 uint32_t base_color,base_level,base_desired,cancel_failures;
 uint32_t commit_seq,commit_epoch,commit_percent,commit_level;
} brightness;
/* Stock ESL_Open (apl_meda_bdplay FUN_0001d764) copies a fixed 0x400 bytes
 * from its path argument, whatever the string length. Every buffer this file
 * hands to native Open/Start must therefore be readable for that many bytes. */
#define UB_NATIVE_OPEN_BYTES 1024u
static char current_path[UB_NATIVE_OPEN_BYTES];
static char candidate_path[UB_NATIVE_OPEN_BYTES], rollback_path[UB_NATIVE_OPEN_BYTES];
/* First folder of the browser in this process (helper hint), else /mnt/usb/sub. */
static char hint_start_dir[UB_SUB_PATH_BYTES];
/* Disc memory (helper hint): the file remembered for this disc replaces the
 * player's own sub.srt Open; its sync/charcode are already in play_dat.
 * Cleared after the first failed Open, so a missing file costs one try. */
static char hint_autoload[UB_NATIVE_OPEN_BYTES]; /* holds <=UB_SUB_PATH_BYTES, passed to native Open */
_Static_assert(sizeof current_path>=UB_NATIVE_OPEN_BYTES&&sizeof candidate_path>=UB_NATIVE_OPEN_BYTES&&
 sizeof rollback_path>=UB_NATIVE_OPEN_BYTES&&sizeof hint_autoload>=UB_NATIVE_OPEN_BYTES,"native Open reads 0x400 bytes");
static int8_t hint_sync,hint_code;
static uint32_t hint_applied;
/* The remembered file failed to open in this process. Open runs before the
 * worker's first listing, whose message would hide why sub.srt is shown. */
static uint32_t hint_failed;
#define UB_REMEMBERED_MISSING "Remembered subtitle file could not be opened"
static uint32_t selection_seq,selection_pending;
static struct ub_sub_selection selection_out;
/* All clock snapshots and generation changes are protected by gate. A separate
 * clock worker does no catalogue/status I/O and never holds gate while querying
 * the other process. Fractions belong only to its synchronous native Draw call;
 * unrelated native Update callers retain the original seconds ABI. */
static volatile uint32_t precision_started,precision_call_active;
static pthread_t precision_call_owner;
static uint32_t precision_call_seconds,precision_call_cc;
static uint32_t precision_call_backward,precision_refresh_requested,precision_refresh_consumed,precision_refresh_generation,precision_refresh_ms;
static uint32_t precision_generation=1,precision_valid,precision_seconds,precision_cc;
static uint32_t precision_native_seen,precision_native_seconds,precision_drawn;
static uint32_t precision_render_failed,precision_force_seek;
static uint64_t precision_stamp,precision_last_ticks,precision_native_ms;
static struct ub_precision_wake precision_wake={-1,0};
static uint32_t precision_observed_display;
static uint32_t atomic_read(volatile uint32_t *p) {return __atomic_load_n(p,__ATOMIC_ACQUIRE);}
static void atomic_write(volatile uint32_t *p,uint32_t v) {__atomic_store_n(p,v,__ATOMIC_RELEASE);}

static void zero(void *v, unsigned long n) {
 unsigned char *p=(unsigned char *)v; while(n--) *p++=0;
}
static unsigned long length(const char *p, unsigned long cap) {
 unsigned long n=0; while(n<cap && p[n]) n++; return n;
}
static void copy(char *d, const char *s, unsigned long cap) {
 unsigned long i=0; if(!cap)return;
 while(i+1<cap && s[i]) {d[i]=s[i];i++;} d[i]=0;
}
/* A cut label must not end inside a UTF-8 character: the native CTK drops
 * such a label. Bytes that are not UTF-8 are copied as they are. */
static void copy_label(char *d, const char *s, unsigned long cap) {
 unsigned long n,i;unsigned char lead;
 copy(d,s,cap);n=length(d,cap);if(!s[n])return;
 for(i=n;i && n-i<3 && ((unsigned char)d[i-1]&0xc0)==0x80;i--);
 if(!i)return;
 lead=(unsigned char)d[i-1];
 if(lead>=0xc0 && n-(i-1)<(unsigned long)(lead>=0xf0?4:lead>=0xe0?3:2))d[i-1]=0;
}
static int equal(const char *a,const char *b) {
 while(*a && *a==*b) {a++;b++;} return *a==*b;
}
static unsigned char lower(unsigned char c) {
 return c>='A'&&c<='Z' ? (unsigned char)(c+32):c;
}
static int name_compare(const char *a,const char *b) {
 while(*a && lower((unsigned char)*a)==lower((unsigned char)*b)){a++;b++;}
 return (int)lower((unsigned char)*a)-(int)lower((unsigned char)*b);
}
static int srt_name(const char *s) {
 unsigned long n=length(s,UB_PATH_BYTES);
 return n>4 && n<UB_PATH_BYTES && s[n-4]=='.' && lower(s[n-3])=='s' &&
        lower(s[n-2])=='r' && lower(s[n-1])=='t';
}
static int valid_name(const char *s, unsigned long cap) {
 unsigned long i,n=length(s,cap);
 if(!n || n==cap || equal(s,".") || equal(s,".."))return 0;
 for(i=0;i<n;i++)if((unsigned char)s[i]<32 || (unsigned char)s[i]==127 || s[i]=='/' || s[i]=='\\')return 0;
 return 1;
}
static int valid_path(const char *s) {
 static const char root[]="/mnt/usb";
 unsigned long i,n=length(s,UB_PATH_BYTES),begin=1;
 if(n<8 || n>UB_PATH_LIMIT)return 0;
 for(i=0;i<8;i++)if(s[i]!=root[i])return 0;
 if(n>8 && s[8]!='/')return 0;
 if(n>8 && s[n-1]=='/')return 0;
 for(i=0;i<=n;i++) {
  unsigned char c=(unsigned char)s[i];
  if(i<n && (c<32 || c==127 || c=='\\'))return 0;
  if(i>0 && (c=='/' || c==0)) {
   unsigned long size=i-begin;
   if(!size || (size==1 && s[begin]=='.') || (size==2 && s[begin]=='.' && s[begin+1]=='.'))return 0;
   begin=i+1;
  }
 }
 return 1;
}
static int join(char *out,const char *dir,const char *name) {
 unsigned long a=length(dir,UB_PATH_BYTES),b=length(name,UB_PATH_BYTES),i;
 if(a+b+1>UB_PATH_LIMIT)return 0;
 copy(out,dir,UB_PATH_BYTES);out[a++]='/';
 for(i=0;i<=b;i++)out[a+i]=name[i];
 return valid_path(out);
}
static void gate_lock(void) {
 while(!__sync_bool_compare_and_swap(&gate,0,1))usleep(1000);
 __sync_synchronize();
}
static void gate_unlock(void) {__sync_synchronize();__sync_lock_release(&gate);}
static void engine_lock(void) {pthread_mutex_lock(api.mutex);}
static void engine_unlock(void) {pthread_mutex_unlock(api.mutex);}

static void precision_invalidate(void) {
 uint32_t next=atomic_read(&precision_generation)+1;
 atomic_write(&precision_generation,next?next:1);
 precision_refresh_consumed=atomic_read(&precision_refresh_requested);
 precision_valid=precision_drawn=precision_render_failed=precision_force_seek=0;
 ub_precision_wake_signal(&precision_wake);
}
static int precision_draw(uint32_t seconds,uint32_t cc) {
 int rc;uint64_t ticks=(uint64_t)seconds*45000u+cc*450u;
 if(!ub_original_draw)return 3;
 /* Native Draw detects backwards whole seconds. It cannot detect a backwards
  * seek within one second, so preserve that operation explicitly as well. */
 __atomic_store_n(&precision_call_backward,precision_force_seek || (precision_drawn && ticks<precision_last_ticks),__ATOMIC_RELAXED);
 __atomic_store_n(&precision_call_owner,pthread_self(),__ATOMIC_RELAXED);
 __atomic_store_n(&precision_call_seconds,seconds,__ATOMIC_RELAXED);
 __atomic_store_n(&precision_call_cc,cc,__ATOMIC_RELAXED);
 atomic_write(&precision_call_active,1);
 rc=ub_original_draw(seconds);
 atomic_write(&precision_call_active,0);
 if(rc==0 || rc==1){precision_last_ticks=ticks;precision_drawn=1;}
 precision_render_failed=rc!=0 && rc!=1;
 precision_force_seek=precision_render_failed;
 return rc;
}
int ub_hook_update(uint32_t display,uint32_t seconds) {
 /* Do not take gate: the caller already owns the native engine mutex. Taking
  * gate here would invert gate -> engine ordering in concurrent native paths. */
 int own=atomic_read(&precision_call_active) &&
    pthread_equal(__atomic_load_n(&precision_call_owner,__ATOMIC_RELAXED),pthread_self());
 if(own && seconds==__atomic_load_n(&precision_call_seconds,__ATOMIC_RELAXED)){
  /* Consume subsecond seek state in the same engine critical section as the
   * update itself. No other native Update can steal it between two locks. */
  if(__atomic_load_n(&precision_call_backward,__ATOMIC_RELAXED))api.seek(1);
  return ub_precision_render_update_fast(display,seconds,__atomic_load_n(&precision_call_cc,__ATOMIC_RELAXED));
 }
 uint32_t generation=atomic_read(&precision_generation);
 int rc=ub_original_update?ub_original_update(display,seconds):7;
 /* An explicit native style/display refresh on pause authorizes one precise
  * refresh even when normal second-level playback events have stopped. */
 uint64_t now;
 if(!own && display && (rc==0 || rc==1) && !ub_payload_now_ms(&now)){
  atomic_write(&precision_refresh_ms,(uint32_t)now);
  atomic_write(&precision_refresh_generation,generation);
  __atomic_add_fetch(&precision_refresh_requested,1,__ATOMIC_RELEASE);
  ub_precision_wake_signal(&precision_wake);
 }
 if(!own && (rc==0 || rc==1) &&
    __atomic_exchange_n(&precision_observed_display,display!=0,__ATOMIC_ACQ_REL)!=(display!=0))
  ub_precision_wake_signal(&precision_wake);
 return rc;
}
static int precision_fresh(uint32_t native_seconds) {
 uint64_t now,low,high,ticks;
 if(!precision_valid || ub_payload_now_ms(&now) || now<precision_stamp || now-precision_stamp>200)return 0;
 ticks=(uint64_t)precision_seconds*45000u+precision_cc*450u;
 low=(uint64_t)(native_seconds?native_seconds-1:0)*45000u;
 high=((uint64_t)native_seconds+2)*45000u;
 return ticks>=low && ticks<high;
}
static void precision_split(uint32_t ticks,uint32_t *seconds,uint32_t *cc) {
 /* Floor-reciprocal division, followed by its at-most-one correction. Avoid
  * introducing __aeabi_uidiv imports with the payload's -Os toolchain. */
 uint32_t sec=(uint32_t)(((uint64_t)ticks*95443u)>>32),rem,fraction;
 if(ticks-sec*45000u>=45000u)sec++;
 rem=ticks-sec*45000u;
 fraction=(uint32_t)(((uint64_t)rem*9544371u)>>32);
 if(rem-fraction*450u>=450u)fraction++;
 *seconds=sec;*cc=fraction;
}
static int precision_commit(const struct ub_pc_state *clock,uint32_t generation) {
 uint64_t now,ticks;uint32_t seconds,cc,refresh;
 if(generation!=precision_generation)return 0;
 if(ub_payload_now_ms(&now)){precision_valid=0;return 0;}
 refresh=atomic_read(&precision_refresh_requested);
 if(atomic_read(&precision_refresh_generation)!=generation ||
    (uint32_t)((uint32_t)now-atomic_read(&precision_refresh_ms))>500)
  precision_refresh_consumed=refresh;
 /* Socket validation happened without gate. Validate again after any wait for
  * a parser/style/native operation, using the current coarse clock/lifecycle. */
 if(!atomic_read(&session) || atomic_read(&closing) || *api.active!=1 || !*api.parser ||
    !*api.display ||
    !ub_pc_sample(clock,now,UB_PC_MAX_AGE_MS,*api.clock,&ticks) || ticks>=3888000000ULL){
  precision_valid=0;return 0;
 }
 precision_split((uint32_t)ticks,&seconds,&cc);
 precision_valid=1;precision_seconds=seconds;precision_cc=cc;precision_stamp=clock->monotonic_ms;
 /* Reapply a paused position after a native style/toggle refresh, but do not
  * redraw cached unchanged samples merely because poll woke a second time. */
 int native_live=precision_native_seen && now>=precision_native_ms && now-precision_native_ms<=1500;
 /* Native Draw comes once per whole second, so after a pause longer than the
  * window above it is silent until the next second. Within the second it
  * last drew, a changed clock is still that playback (resume, paused frame
  * step), not a menu: draw it. Bounded to that one second, a stopped menu
  * still cannot be repainted. */
 int same_second=precision_native_seen && precision_drawn && seconds==precision_native_seconds;
 if(((native_live || same_second) && !precision_render_failed &&
     (!precision_drawn || precision_last_ticks!=(uint64_t)seconds*45000u+cc*450u)) ||
    (refresh!=precision_refresh_consumed && atomic_read(&precision_refresh_generation)==generation)){
  precision_refresh_consumed=refresh;precision_draw(seconds,cc);
 }
 return 1;
}

static void *precision_worker(void *unused) {
 struct ub_pc_client client;uint64_t ticks;uint32_t generation,coarse,active,previous_active=0;
 uint32_t observed_wake=0;int disabled;
 (void)unused;
 /* Module option precision=0: the supervisor leaves this marker before the
  * payload is installed. No clock client or loop for this process; native
  * Draw keeps the stock whole-second path (precision_valid stays 0). */
 disabled=open(UB_PC_DISABLED_FILE,O_RDONLY|O_NONBLOCK|O_NOFOLLOW|O_CLOEXEC);
 if(disabled>=0){close(disabled);return 0;}
 ub_pc_client_init(&client);ub_precision_wake_init(&precision_wake);
 for(;;){
  ub_precision_wake_drain(&precision_wake);
  uint32_t wake=ub_precision_wake_generation(&precision_wake);
  if(wake!=observed_wake){ub_pc_client_wake(&client);observed_wake=wake;}
  gate_lock();
  active=atomic_read(&session) && !atomic_read(&closing) && *api.active==1 && *api.parser && *api.display;
  if(!active && previous_active)precision_invalidate();
  previous_active=active;generation=precision_generation;coarse=*api.clock;
  gate_unlock();
  /* Datagrams carry a whole coherent sample; no unprotected ARM32 64-bit
   * shared load, extrapolation, native API call or socket wait under gate. */
  (void)ub_pc_client_step(&client,((uint64_t)(uint32_t)getpid()<<32)|generation,active,coarse,&ticks);
  gate_lock();precision_commit(&client.state,generation);gate_unlock();
  if(ub_precision_wake_generation(&precision_wake)!=wake)continue;
  struct pollfd fds[2];unsigned count=0;int local_fd=ub_precision_wake_fd(&precision_wake);
  if(local_fd>=0)fds[count++]=(struct pollfd){local_fd,POLLIN,0};
  if(active && client.fd>=0)fds[count++]=(struct pollfd){client.fd,POLLIN,0};
  /* Off and explicit pause have no periodic wake when event delivery exists.
   * A native action increments the generation and wakes local_fd; native
   * source state/seek notifications wake client.fd. No pause interpolation. */
  int timeout=local_fd>=0 && (!active || client.paused)?-1:(int)UB_PC_PERIOD_MS;
  if(count)(void)poll(fds,count,timeout);
  else usleep(20000);
 }
 return 0;
}

static void initialize(void) {
 if(initialized)return;
 zero(&state,sizeof(state));state.magic=UB_MAGIC;state.version=UB_VERSION;
#ifdef UB_HOST_TEST
 state.epoch=0x1234;
#else
 state.epoch=(uint32_t)getpid() ^ (uint32_t)(uintptr_t)&state;
 if(!state.epoch)state.epoch=1;
#endif
 state.brightness_pid=(uint32_t)getpid();
 if(!ub_br_birth(state.brightness_pid,&brightness.born)){
  state.brightness_birth_lo=(uint32_t)brightness.born;state.brightness_birth_hi=(uint32_t)(brightness.born>>32);
  struct ub_brightness_seed seed;
  if(!ub_br_private_read(UB_BRIGHTNESS_SEED,&seed,sizeof seed)&&
     ub_br_seed_valid(&seed,state.brightness_pid,brightness.born)){
   brightness.seed=seed;brightness.seed_ok=1;brightness.seed_pending=1;
   text_level=ub_brightness_level(seed.percent);memcpy(state.brightness_token,seed.token,16);
  }
  /* Read once, under gate: Draw or Open may start the worker first. */
  struct ub_sub_hint hint;
  if(!ub_br_private_read(UB_SUB_HINT_FILE,&hint,sizeof hint)&&
     ub_sub_hint_valid(&hint,state.brightness_pid,brightness.born)){
   if(hint.flags&UB_SUB_HINT_START_DIR)copy(hint_start_dir,hint.start_dir,sizeof(hint_start_dir));
   if((hint.flags&UB_SUB_HINT_AUTOLOAD)&&valid_path(hint.autoload)&&srt_name(hint.autoload)){
    copy(hint_autoload,hint.autoload,sizeof(hint_autoload));hint_sync=hint.sync;hint_code=hint.charcode;
   }
  }
 }
 copy(state.dir,"/mnt/usb/sub",sizeof(state.dir));
 copy(state.message,"Choose a subtitle file",sizeof(state.message));
 initialized=1;
}
/* gate held. Tells the helper which file this process opened and how: the
 * last folder and the disc memory learn only from what really opened here.
 * Only staged: the worker writes it after releasing the gate, so the native
 * Open path does no file I/O and ub_br_private_write (static counter) stays
 * on the worker thread. A newer selection replaces an unwritten one. */
static void selection_publish(uint32_t kind) {
 struct ub_sub_selection *r=&selection_out;
 if(!brightness.born||!valid_path(current_path))return;
 zero(r,sizeof *r);r->magic=UB_SUB_SELECTION_MAGIC;r->version=UB_SUB_RECORD_VERSION;
 r->pid=state.brightness_pid;r->birth_lo=(uint32_t)brightness.born;r->birth_hi=(uint32_t)(brightness.born>>32);
 if(!++selection_seq)selection_seq=1;
 r->seq=selection_seq;r->kind=kind;copy(r->path,current_path,sizeof r->path);
 selection_pending=1;
}
/* Worker only, gate released. A failed write is retried on the next tick
 * unless a newer selection was staged meanwhile. */
static void selection_flush(const struct ub_sub_selection *record) {
 if(!ub_br_private_write(UB_SUB_SELECTION_FILE,record,sizeof *record))return;
 gate_lock();if(!selection_pending){selection_out=*record;selection_pending=1;}gate_unlock();
}
static void brightness_snapshot_locked(void);
static void snapshot(void) {
 uint32_t i;
 engine_lock();
 state.active=(*api.active==1 && *api.parser!=0);
 state.enabled=state.active && *api.display!=0;
 if(state.active) {
  if(!restore_pending){
   preferred_enabled=state.enabled;
   for(i=0;i<5;i++)saved_attrs[i]=api.attrs[i];
   saved_attrs[0]=0;saved_attrs_valid=1;
  }
  if(!current_path[0] && api.native_path && valid_path(api.native_path))
   copy(current_path,api.native_path,sizeof(current_path));
 }
 brightness_snapshot_locked();
 engine_unlock();
 copy(state.current,current_path,sizeof(state.current));
}
static int finish(int result,const char *message) {
 state.result=result;copy(state.message,message,sizeof(state.message));snapshot();return result;
}

/* Caller owns gate AND the native ESL mutex. These are the exact native
 * PreDisplay fields; Close frees them under that same mutex. The GC foreground
 * at+8 is read only to preserve alpha and to restore the complete prior color
 * on a render error. All color WRITES use TiSetForeground's native lock/API. */
static int text_color_apply_locked(uint32_t value,unsigned exact,unsigned redraw,struct ub_text_level_outcome *out){
 void *ti,*gc;uint32_t previous;struct ub_text_level_api color;
 if(!api.active||!api.parser||*api.active!=1||!*api.parser||!api.set_foreground||
    !api.ti_display||!api.text_gc||!(ti=*api.ti_display)||!(gc=*api.text_gc))return UB_NO_ENGINE;
 previous=*(const uint32_t *)((const unsigned char *)gc+8);
 color=(struct ub_text_level_api){api.set_foreground,api.dirty,
  ub_precision_renderer.prepare,ub_precision_renderer.render,ub_precision_renderer.present,
  ub_precision_renderer.unmap,ub_precision_renderer.mapped};
 unsigned visible=redraw&&api.display&&*api.display&&color.mapped&&*color.mapped==1;
 int rc=exact?ub_text_color_apply(&color,ti,gc,previous,value,visible,out):
  ub_text_level_apply(&color,ti,gc,previous,value,visible,out);
 return rc==UB_TEXT_LEVEL_OK?UB_OK:UB_PARSE_ERROR;
}
static int text_level_apply_locked(unsigned value,unsigned redraw,struct ub_text_level_outcome *out){
 return text_color_apply_locked(value,0,redraw,out);
}
static int brightness_surface_locked(uint32_t *color){
 if(!api.active||!api.parser||*api.active!=1||!*api.parser||!api.set_foreground||
    !api.ti_display||!api.text_gc||!*api.ti_display||!*api.text_gc)return 0;
 *color=*(const uint32_t *)((const unsigned char *)*api.text_gc+8);return 1;
}
static void brightness_snapshot_locked(void){
 uint32_t color=0;int live=brightness_surface_locked(&color);
 unsigned level=live?(color&255u):text_level;
 state.text_level=level;state.brightness_percent=ub_brightness_percent(level);
 state.brightness_known=live&&!brightness.fault&&((color>>8)&255u)==level&&((color>>16)&255u)==level;
 state.brightness_available=state.brightness_known&&brightness.seed_ok&&!brightness.seed_pending&&
  atomic_read(&session)&&!atomic_read(&closing);
 state.brightness_edit=brightness.id;state.brightness_edit_epoch=brightness.epoch;
 state.brightness_base_raw=brightness.base_level;state.brightness_phase=brightness.phase;
 state.brightness_owner_pid=brightness.owner;
 state.brightness_owner_start_lo=(uint32_t)brightness.owner_born;state.brightness_owner_start_hi=(uint32_t)(brightness.owner_born>>32);
 state.brightness_commit_seq=brightness.commit_seq;state.brightness_commit_epoch=brightness.commit_epoch;
 state.brightness_commit_percent=brightness.commit_percent;state.brightness_commit_level=brightness.commit_level;
}
/* Caller owns gate, not ESL mutex: both public Open paths call this before
 * Set_Attr/Set_Display can render the newly created surface. Native Open
 * already supplies white, so the default adds no setter or redraw work. */
static int text_level_restore_locked(unsigned redraw){
 struct ub_text_level_outcome outcome={0};int rc;
 brightness.seed_pending=0;
 rc=text_level_apply_locked(text_level,redraw,&outcome);
 /* Native Open supplies default white even without a live optional color
  * surface. The status snapshot still reports its availability honestly. */
 if(rc==UB_NO_ENGINE&&text_level==UB_TEXT_LEVEL_DEFAULT)rc=UB_OK;
 brightness.fault=rc!=UB_OK;
 return rc;
}
static int text_level_restore(unsigned redraw){
 int rc;engine_lock();rc=text_level_restore_locked(redraw);engine_unlock();return rc;
}
static int text_level_restore_after_open(void){return text_level_restore(0);}
static int text_level_set(unsigned value){
 struct ub_text_level_outcome outcome={0};int rc;char message[96];
 if(value>UB_TEXT_LEVEL_MAX)return finish(UB_BAD_PATH,"Invalid subtitle text level");
 if(!atomic_read(&session)||atomic_read(&closing))return finish(UB_NO_ENGINE,"Playback subtitle session is closed");
 engine_lock();rc=text_level_apply_locked(value,1,&outcome);
 if(!rc){text_level=value;brightness.fault=0;brightness.seed_pending=0;}
 else if(outcome.restore_rc||outcome.clear_rc||outcome.repaint_rc||outcome.native_rc<0)brightness.fault=1;
 engine_unlock();
 if(rc==UB_NO_ENGINE)return finish(rc,"No active subtitle text surface");
 if(rc)return finish(rc,outcome.restore_rc||outcome.clear_rc?
  "Text level failed; graphics state unconfirmed":outcome.repaint_rc?
  "Text level failed; previous color restored, text cleared":"Text level failed; previous color retained");
 snprintf(message,sizeof message,"Subtitle text level %u set",value);
 return finish(UB_OK,message);
}

static void brightness_edit_end(void){
 brightness.phase=UB_BRIGHTNESS_NONE;brightness.id=brightness.epoch=brightness.owner=0;
 brightness.owner_born=0;status_dirty=1;
}
/* gate held. Death/Close is a one-shot abort, never a recurring recovery
 * writer if graphics reject the restoration. The saved RAM intent is retained. */
static int brightness_cancel(unsigned terminal){
 struct ub_text_level_outcome outcome={0};int rc;
 if(brightness.phase!=UB_BRIGHTNESS_PREVIEW)return UB_STALE;
 engine_lock();rc=text_color_apply_locked(brightness.base_color,1,1,&outcome);engine_unlock();
 /* One transient error may be retried. A persistent error ends the preview
  * honestly, with a fault and the saved intent for the next valid Open or
  * explicit selection, rather than a recurring graphics writer. */
 if(rc)brightness.cancel_failures++;
 if(!rc||terminal||rc==UB_NO_ENGINE||brightness.cancel_failures>=2){
  text_level=brightness.base_desired;brightness_edit_end();
 }
 if(rc)brightness.fault=1;else brightness.fault=0;
 return rc;
}
static int brightness_request_valid(const struct ub_request *r){
 if(!brightness.seed_ok||memcmp(r->brightness.token,brightness.seed.token,16)||
    !r->brightness.owner_pid||r->brightness.owner_pid>INT32_MAX)return 0;
 for(unsigned i=0;i<sizeof r->brightness.reserved;i++)if(r->brightness.reserved[i])return 0;
 return 1;
}
static int brightness_request(const struct ub_request *r){
 uint64_t owner_born=((uint64_t)r->brightness.owner_start_hi<<32)|r->brightness.owner_start_lo;
 uint32_t color=0;int rc;
 if(!brightness_request_valid(r))return finish(UB_BAD_PATH,"Invalid brightness transaction");
 if(r->op==UB_OP_BRIGHTNESS_BEGIN){
  uint64_t observed=0;
  if(brightness.phase!=UB_BRIGHTNESS_NONE)return finish(UB_BUSY,"Brightness transaction is still running");
  if(r->brightness.edit||r->brightness.value||!owner_born||ub_br_birth(r->brightness.owner_pid,&observed)||observed!=owner_born)
   return finish(UB_STALE,"Brightness owner changed");
  engine_lock();brightness_snapshot_locked();
  if(!state.brightness_available||!brightness_surface_locked(&color)){engine_unlock();return finish(UB_NO_ENGINE,"Subtitle brightness is not ready");}
  brightness.phase=UB_BRIGHTNESS_PREVIEW;brightness.id=r->seq;brightness.epoch=state.epoch;
  brightness.owner=r->brightness.owner_pid;brightness.owner_born=owner_born;
  brightness.base_color=color;brightness.base_level=color&255u;brightness.base_desired=text_level;
  brightness.cancel_failures=0;
  brightness.commit_seq=brightness.commit_epoch=brightness.commit_percent=brightness.commit_level=0;
  engine_unlock();return finish(UB_OK,"Brightness preview ready");
 }
 if(brightness.phase==UB_BRIGHTNESS_NONE||r->brightness.edit!=brightness.id||brightness.epoch!=state.epoch||
    r->brightness.owner_pid!=brightness.owner||owner_born!=brightness.owner_born)
  return finish(UB_STALE,"Brightness transaction changed");
 if(brightness.phase==UB_BRIGHTNESS_COMMIT)return finish(UB_BUSY,"Brightness save is already authorized");
 switch(r->op){
 case UB_OP_BRIGHTNESS_PREVIEW:
  if(r->brightness.value>100)return finish(UB_BAD_PATH,"Invalid brightness percentage");
  return text_level_set(ub_brightness_level(r->brightness.value));
 case UB_OP_BRIGHTNESS_CANCEL:
  if(r->brightness.value)return finish(UB_BAD_PATH,"Invalid brightness cancel");
  rc=brightness_cancel(0);
  return finish(rc,rc?(brightness.phase==UB_BRIGHTNESS_NONE?
   "Brightness restore failed; saved level kept for next subtitle load":"Previous brightness could not be restored"):
   "Previous brightness restored");
 case UB_OP_BRIGHTNESS_COMMIT:
  if(r->brightness.value>100)return finish(UB_BAD_PATH,"Invalid brightness percentage");
  engine_lock();brightness_snapshot_locked();
  if(!state.brightness_available||state.text_level!=ub_brightness_level(r->brightness.value)||
     state.brightness_percent!=r->brightness.value){engine_unlock();return finish(UB_STALE,"Confirm the latest brightness preview first");}
  {
   struct ub_brightness_save_ack notice={0};
   notice.magic=UB_BRIGHTNESS_SAVE_MAGIC;notice.version=UB_BRIGHTNESS_PROTOCOL;
   memcpy(notice.token,brightness.seed.token,16);notice.pid=brightness.seed.pid;
   notice.birth_lo=brightness.seed.birth_lo;notice.birth_hi=brightness.seed.birth_hi;
   notice.edit=brightness.id;notice.epoch=brightness.epoch;notice.seq=r->seq;
   notice.percent=r->brightness.value;notice.level=state.text_level;notice.result=-1;
   engine_unlock();
   /* The gate preserves this transaction, but RAM IO never holds ESL mutex.
    * Failure leaves PREVIEW editable/cancellable and authorizes no save. */
   if(ub_br_private_write(UB_BRIGHTNESS_COMMIT_NOTICE,&notice,sizeof notice))
    return finish(UB_IO_ERROR,"Brightness applied; save request could not be published");
   brightness.phase=UB_BRIGHTNESS_COMMIT;brightness.commit_seq=notice.seq;
   brightness.commit_epoch=notice.epoch;brightness.commit_percent=notice.percent;
   brightness.commit_level=notice.level;text_level=notice.level;
  }
  return finish(UB_OK,"Brightness applied; saving choice");
 }
 return finish(UB_BAD_PATH,"Unknown brightness operation");
}
static int brightness_save_matches(const struct ub_brightness_save_ack *ack){
 return ack->magic==UB_BRIGHTNESS_SAVE_MAGIC&&ack->version==UB_BRIGHTNESS_PROTOCOL&&
  !memcmp(ack->token,brightness.seed.token,16)&&ack->pid==brightness.seed.pid&&
  ack->birth_lo==brightness.seed.birth_lo&&ack->birth_hi==brightness.seed.birth_hi&&
  ack->edit==brightness.id&&ack->epoch==brightness.commit_epoch&&ack->seq==brightness.commit_seq&&
  ack->percent==brightness.commit_percent&&ack->level==brightness.commit_level&&
  ack->result>=UB_BRIGHTNESS_SAVED&&ack->result<=UB_BRIGHTNESS_SAVE_UNKNOWN;
}
static void brightness_tick(void){
 if(brightness.phase==UB_BRIGHTNESS_PREVIEW){
  uint64_t observed=0;int rc=ub_br_birth(brightness.owner,&observed);
  int gone=rc==-2||(!rc&&observed!=brightness.owner_born);
  if(rc&&kill((pid_t)brightness.owner,0)&&errno==ESRCH)gone=1;
  if(gone){int result=brightness_cancel(1);finish(result?result:UB_STALE,result?
   "Brightness owner ended; restoration unconfirmed":"Brightness owner ended; preview restored");status_dirty=1;}
 }else if(brightness.phase==UB_BRIGHTNESS_COMMIT){
  struct ub_brightness_save_ack ack;
  if(!ub_br_private_read(UB_BRIGHTNESS_SAVE_ACK,&ack,sizeof ack)&&brightness_save_matches(&ack)){
   brightness_edit_end();
   copy(state.message,ack.result==UB_BRIGHTNESS_SAVED?"Brightness saved":ack.result==UB_BRIGHTNESS_SAVE_UNKNOWN?"Brightness applied; USB save result is unconfirmed":"Brightness applied; not saved to USB",sizeof state.message);
  }
 }
}
/* Called before a new native Open. A preview cannot cross engine epochs;
 * an already authorized COMMIT remains immutable until its save ACK. */
static void brightness_before_open(void){
 if(brightness.phase==UB_BRIGHTNESS_PREVIEW){
  (void)brightness_cancel(1);
 }
}
struct ub_catalogue {
 uint32_t count;
 char dir[UB_PATH_BYTES],message[128];
 struct ub_item items[UB_MAX_ITEMS];
};
/* Display order: folders before files, then names without case. */
static int item_before(const struct ub_item *a,const struct ub_item *b) {
 return a->kind>b->kind || (a->kind==b->kind && name_compare(a->name,b->name)<0);
}
/* items[0..pinned) stay where they are (the synthetic ".." row): names such as
 * "!Folder" sort before "..", and the limit must never drop the parent. */
static void sort_items(struct ub_catalogue *list,uint32_t pinned) {
 uint32_t i,j;struct ub_item temp;
 for(i=pinned+1;i<list->count;i++)for(j=i;j>pinned;j--) {
  struct ub_item *a=&list->items[j-1],*b=&list->items[j];
  if(!item_before(b,a))break;
  temp=*a;*a=*b;*b=temp;
 }
}
/* A full, sorted list keeps the entries that come first in display order,
 * whatever the directory's own order: an entry sorting before the last one
 * takes its place. Pinned rows are never displaced. */
static void keep_first_items(struct ub_catalogue *list,uint32_t pinned,const struct ub_item *item) {
 uint32_t j=UB_MAX_ITEMS-1;
 if(j<pinned||!item_before(item,&list->items[j]))return;
 while(j>pinned && item_before(item,&list->items[j-1])){list->items[j]=list->items[j-1];j--;}
 list->items[j]=*item;
}
/* Does not read controller/native state. UFS may block on slow media. */
static int scan_catalogue(const char *path,struct ub_catalogue *list) {
 uint32_t handle=0,result=0,n=0,limited=0,too_long=0,sorted=0,pinned=0;int rc=0;
 unsigned char record[0x120];char full[UB_PATH_BYTES],parent[UB_PATH_BYTES];struct ub_item item;
 zero(list,sizeof(*list));
 if(!valid_path(path)){copy(list->message,"Invalid USB directory",sizeof(list->message));return UB_BAD_PATH;}
 zero(list->items,sizeof(list->items));list->count=0;
 copy(list->dir,path,sizeof(list->dir));
 if(UFS_OpenDir(path,&handle)!=0){copy(list->message,"Cannot open USB directory",sizeof(list->message));return UB_IO_ERROR;}
 if(!equal(path,"/mnt/usb")) {
  unsigned long k=length(path,UB_PATH_BYTES);
  copy(parent,path,sizeof(parent));while(k>8 && parent[k-1]!='/')k--;
  parent[k>8?k-1:8]=0;
  list->items[0].kind=UB_KIND_DIR;copy(list->items[0].name,"..",UB_NAME_BYTES);
  copy(list->items[0].path,parent,UB_PATH_BYTES);list->count=pinned=1;
 }
 for(n=0;n<8192;n++) {
  char *name=(char *)record+11;uint32_t kind;
  zero(record,sizeof(record));result=0;
  rc=UFS_ReadDir(handle,record,&result);
  if(rc || !result)break;
  if(!valid_name(name,sizeof(record)-11))continue;
  kind=record[10]==4?UB_KIND_DIR:(record[10]==8 && srt_name(name)?UB_KIND_FILE:0);
  if(!kind)continue;
  if(!join(full,path,name)){too_long=1;continue;}
  zero(&item,sizeof item);item.kind=kind;
  copy_label(item.name,name,UB_NAME_BYTES);copy(item.path,full,UB_PATH_BYTES);
  if(list->count==UB_MAX_ITEMS){
   limited=1;
   if(!sorted){sort_items(list,pinned);sorted=1;}
   keep_first_items(list,pinned,&item);continue;
  }
  list->items[list->count++]=item;
 }
 if(UFS_CloseDir(handle)!=0)rc=1;
 if(rc){zero(list->items,sizeof(list->items));list->count=0;copy(list->message,"USB directory read failed",sizeof(list->message));return UB_IO_ERROR;}
 if(n==8192)limited=1;
 sort_items(list,pinned);
 copy(list->message,limited?"Folder limited to its first 64 entries; use subfolders":
      too_long?"Some entries skipped: path too long":"Choose a subtitle file",sizeof(list->message));
 return limited||too_long?UB_LIMIT:UB_OK;
}
/* Called with gate held; retain the old catalogue while the scan runs.
 * A Close/Open during UFS invalidates this result without publishing a list
 * into the new playback epoch. Only this worker owns catalogue requests. */
static int catalogue(const char *path) {
 struct ub_catalogue list;char directory[UB_PATH_BYTES];
 uint32_t epoch=state.epoch,generation=atomic_read(&lifecycle);int rc;
 if(!valid_path(path))return finish(UB_BAD_PATH,"Invalid USB directory");
 copy(directory,path,sizeof(directory));
 gate_unlock();
 rc=scan_catalogue(directory,&list);
 gate_lock();
 if(epoch!=state.epoch || generation!=atomic_read(&lifecycle))
  return finish(UB_STALE,"Playback changed; refresh the menu");
 state.count=list.count;copy(state.dir,list.dir,sizeof(state.dir));
 for(uint32_t i=0;i<UB_MAX_ITEMS;i++)state.items[i]=list.items[i];
 /* The tile lists on every opening: a plain successful listing must not hide
  * why sub.srt is shown. Errors and limits keep their own, newer message. */
 return finish(rc,hint_failed&&rc==UB_OK?UB_REMEMBERED_MISSING:list.message);
}
static int listed_file(const char *path) {
 uint32_t i;for(i=0;i<state.count;i++)if(state.items[i].kind==UB_KIND_FILE && equal(path,state.items[i].path))return 1;
 return 0;
}

static int playdat_attrs(int32_t attributes[5],uint32_t *display);
/* Applies the pending style and display (outside the engine mutex: the
 * public calls take it). Stock Set_Attr can return 0 after undoing a failed
 * change, so the engine's own fields decide. 0 in effect, -1 still pending. */
static int restore_style(void) {
 int ok=1;uint32_t i;
 if(saved_attrs_valid) {
  if(api.set_attr(saved_attrs)!=0)ok=0;
  engine_lock();
  for(i=1;i<5;i++)if(api.attrs[i]!=saved_attrs[i])ok=0;
  engine_unlock();
  if(!ok)return -1;
 }
 if(api.set_display(preferred_enabled?0:1)!=0)return -1;
 restore_pending=0;return 0;
}
static int playdat_set_byte5(unsigned char value);
/* require_listed: a file chosen in the browser (SELECT). Choosing a file is a
 * request to see it: it turns the subtitles on, but only once it opened; a
 * failed choice rolls back to the previous file and display. RELOAD keeps
 * the current display. */
static int replace_file(const char *path,int require_listed) {
 uint32_t epoch=atomic_read(&lifecycle),display,i,time,turn_on=0;int rc,rollback_rc,saved_on=1;
 if(!valid_path(path) || !srt_name(path) || (require_listed && !listed_file(path)))return finish(UB_BAD_PATH,"Choose a listed SRT file");
 if(!atomic_read(&session) || atomic_read(&closing))return finish(UB_NO_ENGINE,"Playback subtitle session is closed");
 precision_invalidate();
 zero(candidate_path,sizeof(candidate_path));copy(candidate_path,path,sizeof(candidate_path));
 zero(rollback_path,sizeof(rollback_path));copy(rollback_path,current_path,sizeof(rollback_path));
 engine_lock();
 if(!atomic_read(&session) || atomic_read(&closing) || epoch!=atomic_read(&lifecycle)){engine_unlock();return finish(UB_STALE,"Playback changed; try again");}
 if(*api.active!=1 || !*api.parser) {
  int32_t stock[5];uint32_t stock_display;const int32_t *attributes=saved_attrs_valid?saved_attrs:0;
  /* Public Open owns the same mutex: call only after releasing it. The
   * controller gate prevents Close/Open hooks interleaving this transition. */
  display=preferred_enabled;
  engine_unlock();
  if(!ub_original_open)return finish(UB_NO_ENGINE,"Native Open trampoline missing");
  /* With no engine seen in this process, apply what the stock srt thread
   * applies after its own Open (FUN_000189a0): play_dat style and display.
   * A play_dat held by its owner right now is not "no settings": nothing is
   * opened, and the same selection can be made again. */
  if(!attributes) {
   int pr=playdat_attrs(stock,&stock_display);
   if(pr==-2)return finish(UB_BUSY,"Subtitle settings are busy; try again");
   if(!pr){attributes=stock;display=stock_display;}
  }
  if(require_listed)display=1; /* no rollback in this branch: Open failure changes nothing */
  brightness_before_open();
  rc=ub_original_open(candidate_path);
  if(rc)return finish(UB_PARSE_ERROR,"Cannot load selected subtitle");
  /* The engine is live from here. Publish it to the firmware's Draw/Close
   * gate at once (both hooks wait for our gate), whatever a restore below
   * reports: an engine with loaded=0 is never drawn or closed natively. */
  engine_lock();
  if(*api.active!=1 || !*api.parser){engine_unlock();return finish(UB_NO_ENGINE,"Native subtitle engine did not initialize");}
  if(attributes==stock){
   for(i=0;i<5;i++)saved_attrs[i]=stock[i];
   saved_attrs_valid=1;
  }
  preferred_enabled=display;restore_pending=1;parse_empty=0;
  *api.loaded=1;copy(current_path,candidate_path,sizeof(current_path));
  if(require_listed)explicit_selection=1;
  engine_unlock();
  if(atomic_read(&closing))return finish(UB_STALE,"Playback changed; try again");
  if(text_level_restore_after_open())return finish(UB_PARSE_ERROR,"Subtitle loaded; text level restore failed");
  if(restore_style())return finish(UB_PARSE_ERROR,"Subtitle loaded; style restore failed");
  engine_lock();
  if(*api.active!=1 || !*api.parser){engine_unlock();return finish(UB_NO_ENGINE,"Native subtitle engine did not initialize");}
 } else {
  if(brightness.fault && text_level_restore_locked(0)){
   engine_unlock();return finish(UB_PARSE_ERROR,"Subtitle text level could not be restored");
  }
  if(restore_pending)display=preferred_enabled; /* applied once Start is done */
  else {
   display=*api.display!=0;
   for(i=0;i<5;i++)saved_attrs[i]=api.attrs[i];
   saved_attrs[0]=0;saved_attrs_valid=1;
   preferred_enabled=display;
  }
  /* Stock Start (0x1de9c) clears the mapped flag without unmapping, after
   * which unmap (0x2000c) does nothing: take the visible line down first.
   * Same engine critical section, as inside native Update. */
  if(ub_precision_renderer.unmap)ub_precision_renderer.unmap();
  rc=api.start(candidate_path);
  if(rc) {
   rollback_rc=rollback_path[0]?api.start(rollback_path):-1;
   if(rollback_rc==0){parse_empty=0;api.dirty(1);api.seek(1);api.update(display,*api.clock);}
   else {
    /* No file is parsed now; native Update(0) also clears the engine's
     * display flag. Keep the viewer's display choice (and the saved style)
     * pending, so the next successful SELECT/RELOAD restores it instead of
     * reading back that forced Off. current_path stays: RELOAD retries it. */
    preferred_enabled=display;restore_pending=1;parse_empty=1;
    api.update(0,0);
   }
   engine_unlock();
   return finish(UB_PARSE_ERROR,rollback_rc==0?"Load failed; previous subtitle restored":"Load failed; choose another subtitle");
  }
  if(require_listed&&!display){display=1;preferred_enabled=1;turn_on=1;}
 }
 if(!atomic_read(&session) || atomic_read(&closing) || epoch!=atomic_read(&lifecycle)){engine_unlock();return finish(UB_STALE,"Playback changed; subtitle not published");}
 /* Parsing has committed the new native file even if graphics subsequently
  * reports an error. Keep the visible selection truthful in that case. */
 copy(current_path,candidate_path,sizeof(current_path));
 if(require_listed)explicit_selection=1;
 parse_empty=0;
 *api.loaded=1; /* a reported success is always an engine native Draw/Close accept */
 api.dirty(1);api.seek(1);time=*api.clock;
 rc=api.update(display,time);
 if(rc>1){engine_unlock();return finish(UB_PARSE_ERROR,"Subtitle loaded; display update failed");}
 if(!atomic_read(&session) || atomic_read(&closing) || epoch!=atomic_read(&lifecycle)){engine_unlock();return finish(UB_STALE,"Playback changed; try again");}
 engine_unlock();
 /* esl_tst_Update stores the display flag only after a successful render:
  * switch the display mode on explicitly, outside the engine mutex. */
 if(turn_on && !restore_pending && api.set_display(0))return finish(UB_PARSE_ERROR,"Subtitle loaded; display could not be turned on");
 if(restore_pending && restore_style())return finish(UB_PARSE_ERROR,"Subtitle loaded; style restore failed");
 if(require_listed){
  /* The native OPTIONS toggle (0x8eb5) reads only play_dat byte5. */
  saved_on=!playdat_set_byte5(1);
  hint_failed=0; /* the viewer replaced the fallback */
  selection_publish(UB_SUB_KIND_CHOSEN);
  return finish(UB_OK,saved_on?"Subtitle selected":"Subtitle selected; settings busy");
 }
 return finish(UB_OK,display?"Subtitle selected":"Subtitle selected; display remains off");
}
/* The vendor also stores the external-caption toggle in byte5 of this
 * eight-byte record. Hold its own lock and write only the changed byte;
 * positions, sync, charset, font and reserved bytes cannot be clobbered. */
static int playdat_begin(int *lock_fd,int *data_fd,unsigned char record[8]) {
 unsigned long done=0;long n;int lf,fd;
 *lock_fd=*data_fd=-1;
 lf=open(UB_PLAY_LOCK,O_RDWR|O_CREAT|O_NONBLOCK|O_NOFOLLOW|O_CLOEXEC,0666);
 if(lf<0)return -1;
 if(flock(lf,2|4)!=0){close(lf);return -2;} /* held right now */
 fd=open(UB_PLAY_DAT,O_RDWR|O_NONBLOCK|O_NOFOLLOW|O_CLOEXEC);
 if(fd<0){flock(lf,8);close(lf);return -1;}
 while(done<8) {
  n=read(fd,record+done,8-done);
  if(n<=0){close(fd);flock(lf,8);close(lf);return -1;}
  done+=(unsigned long)n;
 }
 *lock_fd=lf;*data_fd=fd;return 0;
}
static void playdat_end(int lock_fd,int data_fd) {
 if(data_fd>=0)close(data_fd);
 if(lock_fd>=0){flock(lock_fd,8);close(lock_fd);}
}
/* One byte of play_dat under its lock, briefly retrying a held lock (worker
 * or hook context, never a native caller). 0 written, -2 busy, -1 failed. */
/* The stock srt thread reads play_dat under the same lock about once a
 * second, for well under a millisecond: a held lock is retried a few times,
 * 10 ms apart. 0 locked, -2 still held, -1 unreadable. */
static int playdat_begin_retry(int *lock_fd,int *data_fd,unsigned char record[8],unsigned attempts) {
 int rc=-2;
 for(unsigned attempt=0;attempt<attempts;attempt++){
  if((rc=playdat_begin(lock_fd,data_fd,record))!=-2)return rc;
  if(attempt+1<attempts)usleep(10000);
 }
 return rc;
}
static int playdat_set_byte5(unsigned char value) {
 unsigned char record[8];int lf,fd,rc=playdat_begin_retry(&lf,&fd,record,3);
 if(rc)return rc==-2?-2:-1;
 rc=pwrite(fd,&value,1,5)==1?0:-1;playdat_end(lf,fd);return rc;
}
/* play_dat b3 (sync) and b4 (charcode) around a disc-memory Open, written
 * only when they differ. Native Open path, but the stock sub.srt thread runs
 * in the background: at most 5 short retries of a held lock. 0, -2, -1. */
static int playdat_set_sync_code(int8_t sync,int8_t code) {
 unsigned char want[2]={(unsigned char)sync,(unsigned char)code};
 unsigned char record[8];int lf,fd,rc=playdat_begin_retry(&lf,&fd,record,5);
 if(rc)return rc==-2?-2:-1;
 rc=record[3]==want[0]&&record[4]==want[1]?0:pwrite(fd,want,2,3)==2?0:-1;
 playdat_end(lf,fd);return rc;
}
/* Stock FUN_0001894c after its own Open: {id 0, charcode b4, position -b0,
 * font b2, sync b3}, each byte sign-extended (ldrsb); byte5==1 means On. */
static int playdat_attrs(int32_t attributes[5],uint32_t *display) {
 unsigned char record[8];int lf,fd,rc;
 if((rc=playdat_begin(&lf,&fd,record))!=0)return rc; /* -2 busy, -1 unreadable */
 playdat_end(lf,fd);
 attributes[0]=0;attributes[1]=(signed char)record[4];attributes[2]=-(int32_t)(signed char)record[0];
 attributes[3]=(signed char)record[2];attributes[4]=(signed char)record[3];*display=record[5]==1;
 return 0;
}
static void restore_display(uint32_t enabled) {
 api.set_display(enabled?0:1);
 if(enabled){engine_lock();if(*api.active==1 && *api.parser){api.seek(1);api.update(1,*api.clock);}engine_unlock();}
}
static int display_set(uint32_t enabled) {
 uint32_t epoch=atomic_read(&lifecycle),previous;int rc,lf,fd;unsigned char byte,record[8];
 if(!atomic_read(&session) || atomic_read(&closing))return finish(UB_NO_ENGINE,"Playback subtitle session is closed");
 engine_lock();
 if(*api.active!=1 || !*api.parser){engine_unlock();return finish(UB_NO_ENGINE,"Select a subtitle first");}
 previous=*api.display!=0;
 engine_unlock();
 /* Nothing is parsed after a failed load and failed rollback: native Update
  * cannot draw, which is not a playback change. Keep the viewer's choice for
  * the next successful RELOAD/SELECT (restore_pending applies it). */
 if(enabled && parse_empty){preferred_enabled=1;return finish(UB_PARSE_ERROR,"No subtitle loaded; Reload or choose a file");}
 rc=playdat_begin_retry(&lf,&fd,record,3);
 if(rc==-2)return finish(UB_BUSY,"Subtitle settings are busy; try again");
 if(rc)return finish(UB_IO_ERROR,"Cannot lock/read subtitle settings; display unchanged");
 rc=api.set_display(enabled?0:1);
 if(rc){playdat_end(lf,fd);return finish(UB_PARSE_ERROR,"Native display request failed");}
 if(enabled) {
  engine_lock();
  if(*api.active==1 && *api.parser && epoch==atomic_read(&lifecycle) && atomic_read(&session) && !atomic_read(&closing)) {
   api.seek(1);rc=api.update(1,*api.clock);
  } else rc=3;
  engine_unlock();
  if(rc>1){restore_display(previous);playdat_end(lf,fd);return finish(UB_STALE,"Playback changed; try again");}
 }
 if(epoch!=atomic_read(&lifecycle) || !atomic_read(&session) || atomic_read(&closing)) {
  restore_display(previous);playdat_end(lf,fd);return finish(UB_STALE,"Playback changed; display restored");
 }
 byte=enabled?1:0;
 if(pwrite(fd,&byte,1,5)!=1) {
  restore_display(previous);playdat_end(lf,fd);return finish(UB_IO_ERROR,"Cannot save subtitle toggle; display restored");
 }
 playdat_end(lf,fd);preferred_enabled=enabled;
 return finish(UB_OK,enabled?"Subtitles on":"Subtitles off");
}

static int process(const struct ub_request *r) {
 if(r->magic!=UB_MAGIC || r->version!=UB_VERSION || !r->seq ||
    r->op<UB_OP_LIST || r->op>UB_OP_BRIGHTNESS_CANCEL ||
    (r->op<=UB_OP_RELOAD&&length(r->path,UB_PATH_BYTES)==UB_PATH_BYTES))
  return finish(UB_BAD_PATH,"Invalid menu request");
 if((int32_t)(r->seq-last_seq)<=0)return UB_STALE;
 if(r->epoch!=state.epoch && !(r->op==UB_OP_LIST && r->epoch==0)) {
  state.seq=r->seq;last_seq=r->seq;return finish(UB_STALE,"Player restarted; refresh the menu");
 }
 state.seq=r->seq;last_seq=r->seq;
 switch(r->op) {
 case UB_OP_LIST:return catalogue(r->path[0]?r->path:state.dir);
 case UB_OP_SELECT:return replace_file(r->path,1);
 case UB_OP_RELOAD:
  if(r->path[0])return finish(UB_BAD_PATH,"Reload does not accept a new path");
  if(!current_path[0])return finish(UB_NO_ENGINE,"No selected subtitle to reload");
  return replace_file(current_path,0);
 case UB_OP_OFF:return display_set(0);
 case UB_OP_ON:return display_set(1);
 case UB_OP_SET_TEXT_LEVEL:
  if(brightness.phase!=UB_BRIGHTNESS_NONE)return finish(UB_BUSY,"Finish the brightness transaction first");
  if(r->text_level.value>UB_TEXT_LEVEL_MAX)return finish(UB_BAD_PATH,"Invalid subtitle text level");
  for(unsigned i=0;i<sizeof r->text_level.reserved;i++)if(r->text_level.reserved[i])
   return finish(UB_BAD_PATH,"Invalid subtitle text-level request");
  return text_level_set(r->text_level.value);
 case UB_OP_BRIGHTNESS_BEGIN:case UB_OP_BRIGHTNESS_PREVIEW:
 case UB_OP_BRIGHTNESS_COMMIT:case UB_OP_BRIGHTNESS_CANCEL:return brightness_request(r);
 }
 return finish(UB_BAD_PATH,"Unknown menu request");
}

/* The worker captured this immutable snapshot under gate. No native hook
 * waits for filesystem writes or rename, and a later dirty event is retained. */
static int write_status(const struct ub_status *published) {
 char tmp[192];int fd;unsigned long done=0;long n;
 int length=snprintf(tmp,sizeof tmp,"%s.tmp",UB_STATUS_FILE);
 if(length<0||(size_t)length>=sizeof tmp)return -1;
 fd=open(tmp,O_WRONLY|O_CREAT|O_TRUNC|O_NONBLOCK|O_NOFOLLOW|O_CLOEXEC,0600);
 if(fd<0)return -1;
 while(done<sizeof(*published)) {
  n=write(fd,(const char *)published+done,sizeof(*published)-done);
  if(n<=0){close(fd);unlink(tmp);return -1;}done+=(unsigned long)n;
 }
 if(close(fd)!=0){unlink(tmp);return -1;}
 if(rename(tmp,UB_STATUS_FILE)!=0){unlink(tmp);return -1;}return 0;
}
static int request_read(struct ub_request *r) {
 int fd;unsigned long done=0;long n;unsigned char extra;
 fd=open(UB_REQUEST_FILE,O_RDONLY|O_NONBLOCK|O_NOFOLLOW|O_CLOEXEC);
 if(fd<0)return 0;
 while(done<sizeof(*r)) {
  n=read(fd,(char *)r+done,sizeof(*r)-done);
  if(n<=0)break;
  done+=(unsigned long)n;
 }
 n=read(fd,&extra,1);close(fd);
 return done==sizeof(*r) && n==0;
}
/* gate held. The first listing: the helper's start folder, else sub/, else
 * the stick's root. */
static void worker_first_listing(void) {
 int first=hint_start_dir[0]?catalogue(hint_start_dir):UB_IO_ERROR;
 if(first!=UB_OK&&first!=UB_LIMIT&&catalogue("/mnt/usb/sub")==UB_IO_ERROR)catalogue("/mnt/usb");
 /* A listing error says more; otherwise the first status explains sub.srt.
  * hint_failed stays set for later listings until a file is chosen or the
  * subtitle session ends. */
 if(hint_failed&&(state.result==UB_OK||state.result==UB_LIMIT))copy(state.message,UB_REMEMBERED_MISSING,sizeof state.message);
}
static void *worker(void *unused) {
 struct ub_request request,seen;struct ub_status published;struct ub_sub_selection selected;
 uint32_t tick=0;unsigned long old_signature;int publish,have_request,select_now;(void)unused;
 zero(&seen,sizeof seen);
 gate_lock();initialize();
 if(brightness.seed_pending)(void)text_level_restore(1);
 worker_first_listing();
 snapshot();published=state;status_dirty=0;gate_unlock();
 if(write_status(&published)){gate_lock();status_dirty=1;gate_unlock();}
 for(;;) {
  usleep(200000);have_request=request_read(&request);gate_lock();publish=0;
  brightness_tick();
  /* Act once per distinct request file. An old or repeated sequence is never
   * replayed, but it gets the current status once, from which a waiting
   * client resynchronises its counter (it adopts a higher published seq). */
  if(have_request && memcmp(&request,&seen,sizeof request)) {
   seen=request;
   if((int32_t)(request.seq-last_seq)>0)process(&request);
   publish=1;
  }
  if(status_dirty){snapshot();status_dirty=0;publish=1;}
  if(++tick==5) {
   tick=0;old_signature=state.active*2+state.enabled;snapshot();
   if(old_signature!=state.active*2+state.enabled)publish=1;
  }
  if(publish)published=state;
  select_now=selection_pending;
  if(select_now){selected=selection_out;selection_pending=0;}
  gate_unlock();
  if(publish && write_status(&published)){gate_lock();status_dirty=1;gate_unlock();}
  if(select_now)selection_flush(&selected);
 }
 return (void *)0;
}
static void bootstrap(void) {
#ifndef UB_HOST_TEST
 unsigned long tid;
 if(__sync_bool_compare_and_swap(&started,0,1)) {
  if(ub_payload_thread_start(&tid,worker,0)==0){pthread_detach(tid);atomic_write(&started,2);}
  else atomic_write(&started,0);
 }
 if(__sync_bool_compare_and_swap(&precision_started,0,1)){
  if(ub_payload_thread_start(&tid,precision_worker,0)==0){pthread_detach(tid);atomic_write(&precision_started,2);}
  else atomic_write(&precision_started,0);
 }
#endif
}

int ub_hook_open(const char *path) {
 int rc,remembered;const char *chosen;
 if(!ub_original_open)return 3;
 gate_lock();initialize();
 if(atomic_read(&closing)){gate_unlock();return 3;}
 session_ended=0;brightness_before_open();atomic_write(&session,1);__sync_add_and_fetch(&lifecycle,1);
 precision_invalidate();precision_native_seen=0;
 if(++state.epoch==0)state.epoch=1;
 status_dirty=1;
 chosen=explicit_selection && valid_path(current_path)?current_path:path;
 /* A choice made in this process wins over the disc memory, which wins over
  * the player's own sub.srt (the only path its autostart opens). */
 remembered=!explicit_selection && hint_autoload[0] && equal(path,UB_DEFAULT_SRT);
 if(remembered)chosen=hint_autoload;
 rc=ub_original_open(chosen);
 if(remembered && !rc && !hint_applied){
  /* Normally already written by the helper before its load event; also
   * right when the engine started without that write. First Open only: a
   * later natural Open keeps what the viewer changed since. */
  hint_applied=1;(void)playdat_set_sync_code(hint_sync,hint_code);
 }
 if(remembered && rc){
  /* Missing or unreadable: the stock file with the stock timing/charset (a
   * failed ESL_Open has cleaned up completely). Tried once per process. */
  zero(hint_autoload,sizeof(hint_autoload));remembered=0;
  (void)playdat_set_sync_code(0,0);
  copy(state.message,UB_REMEMBERED_MISSING,sizeof state.message);hint_failed=1;
  chosen=path;rc=ub_original_open(chosen);
 }
 /* A failed Open keeps session=1 with no engine, deliberately: the menu can
  * still open a chosen file during this playback. ub_hook_session_end, not
  * Close (loaded stays 0), ends that window. */
 if(!rc){
  parse_empty=0;
  if(restore_pending)restore_pending=saved_attrs_valid=0;
  /* Open has released its native mutex and created a fresh GC. Apply the
   * existing choice before returning to the first Draw; no file/timer/seek. */
  int color_rc=text_level_restore_after_open();
  if(color_rc){state.result=color_rc;copy(state.message,"Subtitle text level could not be restored",sizeof state.message);}
 }
 if(rc==0 && chosen!=current_path && length(chosen,1024)<=UB_PATH_LIMIT && valid_path(chosen)) {
  zero(current_path,sizeof(current_path));copy(current_path,chosen,sizeof(current_path));
 }
 if(rc==0)selection_publish(explicit_selection?UB_SUB_KIND_CHOSEN:remembered?UB_SUB_KIND_REMEMBERED:UB_SUB_KIND_DEFAULT);
 gate_unlock();bootstrap();return rc;
}
int ub_hook_draw(uint32_t time) {
 int rc;
 gate_lock();initialize();
 if(brightness.seed_pending)(void)text_level_restore_after_open();
 if(*api.active==1 && !session_ended && !atomic_read(&closing))atomic_write(&session,1);
 if(precision_native_seen && time!=precision_native_seconds && time!=precision_native_seconds+1)
  precision_invalidate();
 precision_native_seen=1;precision_native_seconds=time;
 if(ub_payload_now_ms(&precision_native_ms))precision_native_seen=0;
 int fresh=precision_fresh(time);
 if(fresh)rc=precision_draw(precision_seconds,precision_cc);
 else if(precision_drawn && precision_last_ticks>=(uint64_t)time*45000u &&
         precision_last_ticks<((uint64_t)time+2)*45000u){
  uint32_t sec,cc;precision_split((uint32_t)precision_last_ticks,&sec,&cc);
  rc=precision_draw(sec,cc); /* Hold observed time; never extrapolate or rewind on fallback. */
 }else rc=ub_original_draw?ub_original_draw(time):3;
 /* A worker that already holds a fresh sample for this second is running on
  * its own 20 ms cadence; waking it would restart its in-flight request.
  * Only a stale or missing sample (pause, start, seek) needs the wake. */
 int wake=!fresh && *api.active==1 && *api.parser && *api.display;
 gate_unlock();if(wake)ub_precision_wake_signal(&precision_wake);bootstrap();return rc;
}
int ub_hook_close(void) {
 int rc;unsigned cancelled;uint32_t old_color=0;
 if(!ub_original_close)return 3;
 __sync_add_and_fetch(&closing,1);__sync_add_and_fetch(&lifecycle,1);atomic_write(&session,0);
 ub_precision_wake_signal(&precision_wake);
 gate_lock();initialize();snapshot();
 cancelled=brightness.phase==UB_BRIGHTNESS_PREVIEW;
 if(cancelled){old_color=brightness.base_color;text_level=brightness.base_desired;brightness_edit_end();}
 precision_invalidate();precision_native_seen=0;
 if(++state.epoch==0)state.epoch=1;
 status_dirty=1;
 rc=ub_original_close(); /* Preserve original return, including native defects. */
 /* The native helper can return an uninitialized nonzero success value.
  * Clear the outer draw gate only when both authoritative engine indicators
  * confirm shutdown; retain it if Close leaves a live engine/parser. */
 engine_lock();
 if(*api.active==0 && *api.parser==0){*api.loaded=0;parse_empty=0;if(restore_pending)restore_pending=saved_attrs_valid=0;}
 else if(cancelled){struct ub_text_level_outcome outcome={0};if(text_color_apply_locked(old_color,1,1,&outcome))brightness.fault=1;}
 engine_unlock();
 gate_unlock();__sync_sub_and_fetch(&closing,1);return rc;
}
/* Stock subtitle session end FUN_00018a90 (event 0xb234 and process exit;
 * 0x18a90 in 1.82 and 1.85). It calls ESL_Close only while loaded, so after
 * a failed natural Open no Close arrives: a session kept open for a menu
 * selection during that playback ends here, following the engine state.
 * Never inside a Close. The original's r0 is passed through unchanged. */
int (*ub_original_session_end)(int);
int ub_hook_session_end(int notify) {
 /* Drain a selection already in Open before stock samples loaded. Keep new
  * selections out, but release the gate: stock can synchronously call Close. */
 __sync_add_and_fetch(&closing,1);
 gate_lock();initialize();session_ended=1;gate_unlock();
 int rc=ub_original_session_end?ub_original_session_end(notify):0;
 gate_lock();
 engine_lock();
 if(*api.active==0 && *api.parser==0){parse_empty=0;if(restore_pending)restore_pending=saved_attrs_valid=0;}
 engine_unlock();
 hint_failed=0;
 if(atomic_read(&session)){
  atomic_write(&session,0);__sync_add_and_fetch(&lifecycle,1);
  precision_invalidate();precision_native_seen=0;
  if(++state.epoch==0)state.epoch=1;
  status_dirty=1;
 }
 gate_unlock();__sync_sub_and_fetch(&closing,1);
 return rc;
}

#ifdef UB_HOST_TEST
void ub_test_bind(const struct ub_api *a) {api=*a;}
void ub_test_reset(void) {
 zero(&state,sizeof(state));zero(current_path,sizeof(current_path));
 zero(candidate_path,sizeof(candidate_path));zero(rollback_path,sizeof(rollback_path));
 zero(hint_start_dir,sizeof(hint_start_dir));zero(hint_autoload,sizeof(hint_autoload));hint_sync=hint_code=0;hint_applied=hint_failed=0;selection_seq=selection_pending=0;zero(&selection_out,sizeof selection_out);
 gate=started=closing=lifecycle=session=session_ended=initialized=last_seq=preferred_enabled=saved_attrs_valid=status_dirty=explicit_selection=restore_pending=parse_empty=0;
 text_level=UB_TEXT_LEVEL_DEFAULT;
 zero(&brightness,sizeof brightness);
 precision_started=precision_call_active=precision_valid=precision_drawn=precision_native_seen=0;
 precision_generation=1;
 precision_last_ticks=precision_stamp=precision_native_ms=0;
 precision_seconds=precision_cc=precision_native_seconds=precision_render_failed=precision_force_seek=0;
 precision_refresh_requested=precision_refresh_consumed=precision_refresh_generation=precision_refresh_ms=precision_call_backward=0;
 precision_call_owner=(pthread_t)0;precision_call_seconds=precision_call_cc=0;
 precision_observed_display=0;
 initialize();
}
int ub_test_process(const struct ub_request *r,struct ub_status *out) {
 int rc;gate_lock();rc=process(r);*out=state;gate_unlock();return rc;
}
int ub_test_valid_path(const char *path){return valid_path(path);}
void ub_test_refresh(struct ub_status *out){snapshot();*out=state;}
#endif
