/* Diagnostic SSH server (Dropbear), started from Helper's menus (SYS_ACTION SSH_START,
 * SSH_STOP) or once at helper startup with autostart=1.
 *
 * Off by default. One lifecycle serves autostart and both actions,
 * stepped by the module pass and the 1 s step; nothing
 * here waits:
 *   STOPPED   -> START: the RAM home and tools are written, and BusyBox's
 *                applet links are installed by its child (PREPARE, 10 s,
 *                reaped by pid);
 *   PREPARE   -> the installer ended with 0: the POSIX shell link, the
 *                embedded dropbear/dropbearkey written to /tmp, and job 1 reads
 *                the selected secret (sub/authorized_keys for key auth,
 *                sub/ssh_password for password auth) and, with hostkey=stick,
 *                sub/ssh_hostkey from the stick (READ);
 *   READ      -> job 1 done: no usable secret -> STOPPED with the reason; a
 *                valid stick key -> LAUNCH with it (also with writes not
 *                enabled); else a key in RAM from this power cycle, or a new
 *                one made by the dropbearkey child in the module's RAM
 *                directory (KEYGEN, 20 s, reaped by pid);
 *   LAUNCH    -> dropbear forked in the foreground as this helper's child (its
 *                messages reach the log); 1 s later it must still run: RUNNING;
 *   STOPPING  -> SIGTERM, 3 s, SIGKILL, 1 s, by pid, stepped per pass.
 * SSH_STOP in PREPARE ends the installer, in READ fences job 1 (its JOB_DONE
 * only releases its outputs), in KEYGEN ends the key child, in LAUNCH or
 * RUNNING stops dropbear; a child being ended (installer, key child, session
 * guard) is reaped by a later pass and a new START waits for it. A start's
 * record settles when STARTING ends (RUNNING ok, a stop superseded, a failure
 * failed); a stop's when STOPPED is reached. A new key that job 1 found no
 * usable stick copy for is kept on the stick by the persistence job
 * (hostkey.h); two SSH store jobs never coexist (a start meanwhile is busy).
 * Programs are started with default signal handling, nothing blocked and only
 * stdin/stdout/stderr open (clean_exec), so nothing the helper inherited from
 * the player process it was started from reaches ssh sessions.
 * Everything else is in RAM; a power cycle removes it. Dropbear is patched to read
 * authorized_keys and the password hash from fixed /tmp paths (see
 * tools/ssh/patch_dropbear.py), because /root does not exist and there is no
 * /etc/shadow on this device. */
#define _GNU_SOURCE
#include "platform/supervisor/ub.h"
#include "platform/supervisor/system.h"
#include "platform/supervisor/engage_bus.h"
#include "generated/tools.h"
#include "sha512crypt.h"
#include <errno.h>
#include <stdarg.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <time.h>
#include <unistd.h>

#define ID "ssh"
#ifndef UB_SSH_DIR
#define UB_SSH_DIR "/tmp/.ub820_ssh"
#endif
#define DIR UB_SSH_DIR
#define BIN_DIR DIR "/bin"
#define HOME_DIR DIR "/home"
#define BUSYBOX_BIN BIN_DIR "/busybox"
#define SSH_SHELL BIN_DIR "/sh"
#define SFTP_BIN BIN_DIR "/sftp-server"
#define SCP_BIN BIN_DIR "/scp"
#define SSH_CLIENT_BIN BIN_DIR "/ssh"
#define DROPBEAR_BIN "/tmp/.ub820_dropbear"
#ifndef UB_SSH_KEYGEN_BIN
#define UB_SSH_KEYGEN_BIN "/tmp/.ub820_dropbearkey"
#endif
#define DROPBEARKEY_BIN UB_SSH_KEYGEN_BIN
#define HOSTKEY DIR "/hostkey"
#define AUTHKEYS DIR "/authorized_keys"
#define PWHASH DIR "/pwhash"
#define PLAIN DIR "/pw.plain"
#define PIDFILE DIR "/pid"
#define STICK_AUTHKEYS UB_UFS_STICK_PREFIX "sub/authorized_keys"
#define STICK_PASSWORD UB_UFS_STICK_PREFIX "sub/ssh_password"

enum { AUTH_KEY=0, AUTH_PASSWORD=1 };
enum { HOSTKEY_STICK=0, HOSTKEY_RAM=1 };
static int auth=AUTH_KEY, port=2222, guard=0, autostart=0, hostkey_store=HOSTKEY_STICK;
static const char *const auth_names[]={"key","password",0};
static const char *const hostkey_names[]={"stick","ram",0};
static const struct ub_option options[]={
 {"auth",0,1,&auth,auth_names,0},
 {"port",1024,65535,&port,0,0},
 {"guard",0,1,&guard,0,0},
 {"autostart",0,1,&autostart,0,0},
 {"hostkey",0,1,&hostkey_store,hostkey_names,0},
 {0,0,0,0,0,0}
};
struct ub_module ub_module_ssh;

static int is_our_dropbear(pid_t pid);
static void wipe_plain(void *data,size_t size){volatile unsigned char *p=data;while(size--)*p++=0;}
/* Closes every descriptor above stderr in a forked child, such as the
 * helper's single-instance lock; -1 when that cannot be done. */
static int close_inherited(void){return ub_close_inherited();}

#include "session_guard.h"

/* Child side of every program started here. The helper is started from inside
 * a player process: its signal mask and ignored signals came from there and
 * survive exec, and it holds files such as its single-instance lock. None of
 * that may reach dropbear and, through it, every ssh session. */
__attribute__((noreturn)) static void clean_exec(char *const argv[],int keep_stderr){
 if(ub_child_sanitize(keep_stderr?4u:0u))_exit(126);
 umask(022); /* Normal session default. */
 execv(argv[0],argv);_exit(127);
}

/* A child this module ends without waiting: reaped by pid with WNOHANG on every pass;
 * a pid that is not our child (ECHILD) is dropped, never signalled. */
static int child_gone(pid_t *pid,int *status){
 pid_t r;int st=0;
 if(*pid<=0){*pid=0;return 1;}
 do{r=waitpid(*pid,&st,WNOHANG);}while(r<0&&errno==EINTR);
 if(r==*pid||(r<0&&errno==ECHILD)){if(status)*status=r==*pid?st:-1;*pid=0;return 1;}
 return 0;
}
static pid_t guard_pid;
static int guard_ending;              /* SIGKILL sent; reaped by a later pass (guard_start waits for it) */
static void guard_start(pid_t master){
 pid_t pid;
 if(guard_pid>0||master<=0)return;
 pid=fork();
 /* No exec follows: without this the guard would keep the helper's
  * single-instance lock while it outlives the helper with dropbear. */
 if(!pid){if(close_inherited())_exit(126);guard_loop(master);}
 if(pid>0){guard_pid=pid;guard_ending=0;}
}
/* Never waits: an ended guard is reaped now, a running one gets SIGKILL once and is reaped by a later
 * pass (one in a kernel wait stays tracked until it ends). */
static void guard_stop(void){
 if(child_gone(&guard_pid,0)){guard_ending=0;return;}
 if(!guard_ending){kill(guard_pid,SIGKILL);guard_ending=1;}
}

static int write_blob(const char *path,const unsigned char *data,size_t size,int mode){
 char temp[160];int fd,rc=0;size_t done=0;ssize_t n;
 if(snprintf(temp,sizeof temp,"%s.new",path)>=(int)sizeof temp)return -1;
 /* Replace complete files instead of truncating an executable that an old
  * session may still have mapped. All parents are private managed directories. */
 unlink(temp);fd=open(temp,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,mode);
 if(fd<0)return -1;
 while(done<size){n=write(fd,data+done,size-done);if(n<0&&errno==EINTR)continue;if(n<=0){rc=-1;break;}done+=(size_t)n;}
 if(fchmod(fd,(mode_t)mode))rc=-1;
 if(close(fd))rc=-1;
 if(rc||rename(temp,path)){unlink(temp);return -1;}
 return 0;
}
/* Forks argv with clean_exec; the pid, or -1. */
static pid_t spawn(char *const argv[],int keep_stderr){
 pid_t pid=fork();
 if(!pid)clean_exec(argv,keep_stderr);
 return pid;
}
#include "runtime.h"
/* LAN address, found by the kernel's own route choice; no packet is sent. */
static void local_ip(char *out,size_t n){
 int s=socket(AF_INET,SOCK_DGRAM,0);struct sockaddr_in a;socklen_t al=sizeof a;
 snprintf(out,n,"the player's IP");
 if(s<0)return;
 memset(&a,0,sizeof a);a.sin_family=AF_INET;a.sin_port=htons(53);a.sin_addr.s_addr=inet_addr("8.8.8.8");
 if(connect(s,(struct sockaddr *)&a,sizeof a)==0&&getsockname(s,(struct sockaddr *)&a,&al)==0)
  snprintf(out,n,"%s",inet_ntoa(a.sin_addr));
 close(s);
}
/* dropbear runs in the foreground as this helper's child. A PID is trusted
 * only while it still runs our dropbear binary: after dropbear ends, its
 * number may belong to a player process, which must never be signalled. */
static pid_t dropbear_pid;
static int is_our_dropbear(pid_t pid){
 char path[40],exe[96];ssize_t n;
 snprintf(path,sizeof path,"/proc/%d/exe",(int)pid);
 n=readlink(path,exe,sizeof exe-1);if(n<=0)return 0;
 exe[n]=0;return !strncmp(exe,DROPBEAR_BIN,strlen(DROPBEAR_BIN))&&(!exe[strlen(DROPBEAR_BIN)]||exe[strlen(DROPBEAR_BIN)]==' ');
}
/* The tracked dropbear, without waiting: DB_ENDED it ended and is reaped (and logged); DB_LOST it
 * is not this helper's child (tracking is dropped); DB_PENDING it is still our child, running or
 * exiting (only waitpid says it has ended; an unreaped child's PID is never reused). */
enum {DB_ENDED,DB_LOST,DB_PENDING};
static int dropbear_poll(void){
 int status;pid_t r;
 if(dropbear_pid<=0)return DB_LOST;
 do{r=waitpid(dropbear_pid,&status,WNOHANG);}while(r<0&&errno==EINTR);
 if(r<0&&errno==ECHILD){dropbear_pid=0;return DB_LOST;}
 if(r!=dropbear_pid||!(WIFEXITED(status)||WIFSIGNALED(status)))return DB_PENDING;
 if(WIFSIGNALED(status))ub_log(ID,UB_ALWAYS,"dropbear PID%d ended by signal %d",(int)dropbear_pid,WTERMSIG(status));
 else ub_log(ID,UB_ALWAYS,"dropbear PID%d ended with exit code %d",(int)dropbear_pid,WEXITSTATUS(status));
 dropbear_pid=0;unlink(PIDFILE);return DB_ENDED;
}

/* ---- the one lifecycle ------------------------------------------------- */
enum { S_STOPPED, S_READ, S_KEYGEN, S_LAUNCH, S_RUNNING, S_STOPPING, S_PREPARE };
static const char *const state_names[]={"stopped","reading","making a host key","starting","running","stopping","preparing the tools"};
static int state;
static uint32_t start_act,stop_act;      /* the admitted SSH_START / SSH_STOP runs not settled yet */
static int start_wanted,stop_wanted;     /* recorded by a handler, acted on by the pass */
static unsigned long long deadline_ms;   /* KEYGEN, LAUNCH, STOPPING step deadlines */
static int stop_phase;                   /* STOPPING: 0 SIGTERM sent, 1 SIGKILL sent */
static pid_t keygen_pid;
#ifndef UB_SSH_INSTALL_MS
#define UB_SSH_INSTALL_MS 10000ull     /* PREPARE: the applet installer's deadline */
#endif
static pid_t installer_pid;              /* busybox --install: PREPARE's child, or one being ended */
static char last_note[96];
static int last_code;
static void note(const char *fmt,...) __attribute__((format(printf,1,2)));
static void note(const char *fmt,...){
 va_list ap;va_start(ap,fmt);vsnprintf(last_note,sizeof last_note,fmt,ap);va_end(ap);
 ub_sys_action_note(UB_SYS_A_SSH_START,"%s",last_note);ub_sys_action_note(UB_SYS_A_SSH_STOP,"%s",last_note);
}
static void facts(void){ub_sys_facts_ssh(state==S_RUNNING,last_code);}
static int store_job_busy(void);
#include "hostkey.h"
static void settle_start(uint8_t outcome){
 if(start_act){ub_sys_action_end(UB_SYS_A_SSH_START,start_act,outcome,UB_SYS_SAVED_NONE,0,(uint16_t)(last_code&0xffff),0);start_act=0;}
}
static void settle_stop_as(uint8_t outcome){
 if(stop_act){ub_sys_action_end(UB_SYS_A_SSH_STOP,stop_act,outcome,UB_SYS_SAVED_NONE,0,0,0);stop_act=0;}
}
static void settle_stop(void){settle_stop_as(UB_SYS_OC_OK);}
/* An accepted action never waits forever on a child that does not end (a kernel wait): the action
 * ends at this deadline with its outcome, the child stays tracked and is reaped when it ends. */
#ifndef UB_SSH_ACTION_WAIT_MS
#define UB_SSH_ACTION_WAIT_MS 10000ull
#endif
static unsigned long long start_wait_until;
/* STARTING ended without a server. */
static void start_failed(const char *why){
 last_code=-1;note("%s",why);
 ub_log(ID,UB_ALWAYS,"ssh start failed: %s",why);
 unlink(AUTHKEYS);unlink(PWHASH);
 state=S_STOPPED;settle_start(UB_SYS_OC_FAILED);settle_stop();facts();
}
/* STOPPED by a stop: the start in progress is superseded, unless the start record is a START admitted
 * after that stop (start_wanted: it runs next, its record settles with it). */
static void stopped(const char *why){
 state=S_STOPPED;note("%s",why);
 if(!start_wanted)settle_start(UB_SYS_OC_SUPERSEDED);
 settle_stop();facts();
}
/* START from STOPPED: the RAM files, then the applet installer as a child of the lifecycle (PREPARE,
 * reaped by pid, deadline UB_SSH_INSTALL_MS); nothing here waits for it. */
static void begin_start(void){
 char err[160];
 last_code=0;
 if(runtime_files(err,sizeof err)){start_failed(err);return;}
 if((installer_pid=runtime_installer())<0){installer_pid=0;start_failed("cannot install the SSH shell/tool links");return;}
 state=S_PREPARE;deadline_ms=ub_now_ms()+UB_SSH_INSTALL_MS;note("starting: preparing the SSH tools");facts();
}
/* PREPARE ended: the installer exited with status (-1: not ours any more). The runtime is completed,
 * the binaries written, then job 1 (hostkey.h). */
static void prepared(int status){
 char err[160];
 if(status<0||!WIFEXITED(status)||WEXITSTATUS(status)){start_failed("cannot install the SSH shell/tool links");return;}
 if(runtime_finish(err,sizeof err)){start_failed(err);return;}
 unlink(AUTHKEYS);unlink(PWHASH);unlink(PLAIN);
 if(write_blob(DROPBEAR_BIN,ub_tool_dropbear,ub_tool_dropbear_size,0700)||
    write_blob(DROPBEARKEY_BIN,ub_tool_dropbearkey,ub_tool_dropbearkey_size,0700)){start_failed("cannot write the ssh binaries to /tmp");return;}
 if(job1_submit(err,sizeof err)){start_failed(err);return;}
 state=S_READ;note("starting: reading the USB stick");facts();
}
/* An installer that is not wanted any more (STOP, past its deadline): SIGKILL once, reaped by a later
 * pass; a new START waits until it is (one installer writing the applet links at a time). */
static void installer_end(void){if(installer_pid>0&&!child_gone(&installer_pid,0))kill(installer_pid,SIGKILL);}
/* password auth: the plaintext copied by job 1 becomes a $6$ hash; only the hash stays in RAM. */
static int password_hash(char *err,size_t errn){
 char plain[128],hash[128],salt[17];int fd=open(PLAIN,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);ssize_t n;unsigned i;
 n=fd>=0?read(fd,plain,sizeof plain-1):-1;if(fd>=0)close(fd);unlink(PLAIN);
 if(n<=0){snprintf(err,errn,"sub/ssh_password is empty");return -1;}
 plain[n]=0;plain[strcspn(plain,"\r\n")]=0;
 if(!plain[0]){wipe_plain(plain,sizeof plain);snprintf(err,errn,"sub/ssh_password is empty");return -1;}
 {
  static const char set[]="./0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
  unsigned char r[16];int rf=open("/dev/urandom",O_RDONLY|O_CLOEXEC);
  if(rf<0||read(rf,r,16)!=16){if(rf>=0)close(rf);wipe_plain(plain,sizeof plain);snprintf(err,errn,"no randomness for the salt");return -1;}
  close(rf);for(i=0;i<16;i++)salt[i]=set[r[i]&63];salt[16]=0;
 }
 ub_sha512_crypt(plain,salt,hash);
 wipe_plain(plain,sizeof plain);
 if(write_blob(PWHASH,(unsigned char *)hash,strlen(hash),0600)){snprintf(err,errn,"cannot write the password hash");return -1;}
 return 0;
}
static void launch(void){
 char portstr[8];
 /* best effort: interactive shells need a pty slave */
 if(mount("none","/dev/pts","devpts",0,0)&&errno!=EBUSY)
  ub_log(ID,UB_INFO,"could not mount devpts (%s); non-interactive ssh still works",strerror(errno));
 snprintf(portstr,sizeof portstr,"%d",port);
 /* -F: dropbear stays in the foreground as our child, its stderr is the log
  * (connections, logins, its own errors). Key mode adds -s (no passwords);
  * password mode leaves password auth on (there is no authorized_keys). */
 {
  char *a[]={(char *)DROPBEAR_BIN,(char *)"-F",(char *)"-r",(char *)HOSTKEY,(char *)"-p",portstr,(char *)"-P",(char *)PIDFILE,
             auth==AUTH_KEY?(char *)"-s":0,0};
  pid_t pid=spawn(a,1);
  if(pid<0){start_failed("cannot start dropbear");return;}
  dropbear_pid=pid;
 }
 state=S_LAUNCH;deadline_ms=ub_now_ms()+1000;
}
/* The host key is in place (HOSTKEY): the persistence job when job 1 found none to use, then dropbear. */
static void key_ready(void){
 /* the last use of job 1's authentication input (after KEYGEN too): only on the stick it was read
  * from */
 if(j1.res.media_gen&&!ub_engage_gen_current(j1.res.media_gen)){start_failed("the USB stick changed while SSH was starting; start it again");return;}
 hostkey_persist();
 launch();
}
/* The open sessions end with the server: their sweep (tree_end, up to GUARD_SWEEP_MS of stopping and
 * waiting) runs in a child of the lifecycle, never in engage's loop; STOPPING waits for it (phase -1)
 * by pid, then ends dropbear. */
static pid_t sweeper_pid;
static void begin_stop(void){
 pid_t p=dropbear_poll()==DB_PENDING?dropbear_pid:0;
 guard_stop();
 if(!p){unlink(PIDFILE);unlink(PWHASH);unlink(AUTHKEYS);stopped("stopped");return;}
 kill(p,SIGSTOP);   /* no new session while the open ones are swept; SIGTERM and SIGCONT end it after */
 sweeper_pid=fork();
 if(!sweeper_pid){
  unsigned sessions;
  if(close_inherited())_exit(126);
  if((sessions=tree_end(p,0)))ub_log(ID,UB_ALWAYS,"ssh server: ended %u session processes",sessions);
  _exit(0);
 }
 state=S_STOPPING;
 if(sweeper_pid>0){stop_phase=-1;deadline_ms=ub_now_ms()+GUARD_SWEEP_MS+1000;}
 else{sweeper_pid=0;kill(p,SIGTERM);kill(p,SIGCONT);stop_phase=0;deadline_ms=ub_now_ms()+3000;}   /* no sweep child: the server is ended anyway */
 note("stopping");facts();
}
/* One step of the lifecycle (module pass and step): what handlers recorded, then the deadlines. */
static void lifecycle(void){
 char err[160],ip[64];
 /* children being ended: reaped first (a START waiting for one goes in this pass), never waited for */
 if(guard_ending&&child_gone(&guard_pid,0))guard_ending=0;
 if(state!=S_PREPARE&&installer_pid>0)(void)child_gone(&installer_pid,0);
 if((state!=S_STOPPING||stop_phase>=0)&&sweeper_pid>0)(void)child_gone(&sweeper_pid,0);
 if(stop_wanted){
  stop_wanted=0;
  switch(state){
  case S_STOPPED:settle_stop();break;
  case S_PREPARE:installer_end();stopped("stopped");break;          /* the installer is reaped by a later pass */
  case S_READ:job1_fence();state=S_STOPPED;stopped("stopped");break;   /* job 1's JOB_DONE only releases its outputs */
  case S_KEYGEN:keygen_cancel();stopped("stopped");break;
  case S_LAUNCH:case S_RUNNING:if(!start_wanted)settle_start(UB_SYS_OC_SUPERSEDED);begin_stop();break;
  default:break;                                     /* STOPPING: its record settles on STOPPED */
  }
 }
 /* a start after a stop in the same drain waits until the stopped job's JOB_DONE and the key
  * child's reaping: one job 1 record and one hostkey.new at a time */
 if(start_wanted&&state==S_STOPPED){
  if(!store_job_busy()&&keygen_pid<=0&&installer_pid<=0){start_wanted=0;start_wait_until=0;begin_start();}
  else if(!start_wait_until)start_wait_until=ub_now_ms()+UB_SSH_ACTION_WAIT_MS;
  else if(ub_now_ms()>=start_wait_until){   /* the previous start's child or job does not end */
   start_wanted=0;start_wait_until=0;last_code=-1;note("a previous SSH start has not ended yet; start again later");
   settle_start(UB_SYS_OC_FAILED);facts();
  }
 }
 else if(start_wanted&&state==S_RUNNING){start_wanted=0;settle_start(UB_SYS_OC_OK);}
 else if(start_wanted&&state!=S_STOPPING)start_wanted=0;  /* the start in progress is the user's intent */
 switch(state){
 case S_PREPARE:{
  int status=-1;
  if(child_gone(&installer_pid,&status)){prepared(status);break;}
  if(ub_now_ms()<deadline_ms)break;
  installer_end();start_failed("the SSH shell/tool links were not installed in time");
  break;}
 case S_READ:
  if(!job1_result_ready())break;
  if(job1_secret(err,sizeof err)||(auth==AUTH_PASSWORD&&password_hash(err,sizeof err))){start_failed(err);break;}
  if(auth==AUTH_KEY)chmod(AUTHKEYS,0600);
  switch(hostkey_from_read(err,sizeof err)){
  case 0:key_ready();break;                         /* a valid key in place */
  case 1:state=S_KEYGEN;deadline_ms=ub_now_ms()+20000;note("starting: making a host key");break;
  default:start_failed(err);break;
  }
  break;
 case S_KEYGEN:
  switch(keygen_poll(err,sizeof err)){
  case 0:key_ready();break;
  case 1:break;
  default:start_failed(err);break;
  }
  break;
 case S_LAUNCH:
  if(dropbear_poll()!=DB_PENDING){start_failed("dropbear exited at startup; see the log");break;}
  if(ub_now_ms()<deadline_ms)break;
  state=S_RUNNING;last_code=0;
  if(guard)guard_start(dropbear_pid);
  local_ip(ip,sizeof ip);
  note("ssh root@%s -p %d (%s auth)",ip,port,auth==AUTH_KEY?"key":"password");
  ub_log(ID,UB_ALWAYS,"ssh server: %s",last_note);
  settle_start(UB_SYS_OC_OK);facts();
  break;
 case S_RUNNING:
  if(!guard_ending&&guard_pid>0&&waitpid(guard_pid,0,WNOHANG)==guard_pid)guard_pid=0;
  if(dropbear_poll()!=DB_PENDING){last_code=-1;state=S_STOPPED;note("dropbear ended; see the log");guard_stop();facts();break;}
  if(guard&&!guard_pid)guard_start(dropbear_pid);    /* the server outlived its guard */
  break;
 case S_STOPPING:
  if(stop_phase<0){   /* the sessions' sweep first */
   if(!child_gone(&sweeper_pid,0)&&ub_now_ms()<deadline_ms)break;
   /* past the budget the sweeper is left to finish (it kills what it stopped, also sessions the
    * master's end reparents) and is reaped by a later pass */
   if(dropbear_pid>0){kill(dropbear_pid,SIGTERM);kill(dropbear_pid,SIGCONT);}
   stop_phase=0;deadline_ms=ub_now_ms()+3000;break;
  }
  if(dropbear_poll()!=DB_PENDING){unlink(PIDFILE);unlink(PWHASH);unlink(AUTHKEYS);ub_log(ID,UB_ALWAYS,"ssh server: stopped");stopped("stopped");break;}
  if(ub_now_ms()<deadline_ms)break;
  if(!stop_phase){kill(dropbear_pid,SIGKILL);stop_phase=1;deadline_ms=ub_now_ms()+1000;break;}
  /* a process in a kernel wait can outlast that: it stays tracked, reaped by a later pass */
  note("stopping: dropbear PID%d has not ended yet",(int)dropbear_pid);deadline_ms=ub_now_ms()+1000;
  if(++stop_phase>=2+(int)(UB_SSH_ACTION_WAIT_MS/1000ull))settle_stop_as(UB_SYS_OC_UNKNOWN);   /* the action ends; the server stays tracked */
  break;
 default:break;
 }
 hostkey_job_step();
}
static void step(struct ub_part *p,struct ub_target *t){(void)p;(void)t;lifecycle();}
static void pass(struct ub_module *m){(void)m;lifecycle();}
/* SYS_ACTION SSH_START / SSH_STOP: absolute (a double press never inverts the intent). A start that
 * would submit job 1 while an SSH store job is still in flight, or while stopping, waits (busy). */
static int action(struct ub_module *m,uint16_t id,uint32_t act_chg,uint32_t *retry_ms){
 (void)m;
 if(id!=UB_SYS_A_SSH_START&&id!=UB_SYS_A_SSH_STOP)return UB_SYS_R_ACTION;
 if(!act_chg){
  /* the SYSTEM owner moves the record to the new change before the commit, so an outstanding run of
   * the same action would never settle: one at a time (busy) */
  if(id==UB_SYS_A_SSH_START&&(state==S_STOPPING||(state==S_STOPPED&&store_job_busy())||start_wanted||start_act)){*retry_ms=250;return -1;}
  if(id==UB_SYS_A_SSH_STOP&&(stop_act||state==S_STOPPING)){*retry_ms=250;return -1;}   /* also after a stop that ended at its deadline */
  return 0;
 }
 if(id==UB_SYS_A_SSH_START){settle_start(UB_SYS_OC_SUPERSEDED);start_act=act_chg;start_wanted=1;start_wait_until=0;}
 else{settle_start(UB_SYS_OC_SUPERSEDED);settle_stop();stop_act=act_chg;stop_wanted=1;start_wanted=0;}   /* the START it interrupts, while that record is current */
 ub_engage_kick(&ub_module_ssh);
 return 0;
}
static void bus_dump(struct ub_module *m,struct ub_bus_json *j){
 (void)m;
 ub_bus_json_str(j,"state",state_names[state]);
 ub_bus_json_i32(j,"dropbear_pid",(int32_t)dropbear_pid);
 ub_bus_json_i32(j,"code",last_code);
 ub_bus_json_bool(j,"store_job",store_job_busy());
}
/* The menus offer Start / Stop SSH only while this module is enabled (the core calls start() for
 * enabled modules only). */
static void start(struct ub_module *m){
 (void)m;
 ub_sys_flag(UB_SYS_F_SSH_ENABLED,1);
 note("stopped");facts();
 /* Once per helper start, before any native payload is installed. Never restarted from step():
  * an explicit Stop must remain stopped. */
 if(autostart){ub_log(ID,UB_ALWAYS,"ssh autostart");begin_start();}
}
static const uint16_t actions[]={UB_SYS_A_SSH_START,UB_SYS_A_SSH_STOP};
static const struct ub_module_bus bus={0,0,0,bus_dump,actions,2,action,0,0,pass};
static struct ub_part parts[]={
 {"server",0,0,0,0,0,step,{0},0,0,0},
};
struct ub_module ub_module_ssh={
 ID,"Diagnostic SSH server (Dropbear); manual or automatic start, key or password auth",
 0,options,start,parts,sizeof parts/sizeof *parts,0,0,&bus,0,0
};
