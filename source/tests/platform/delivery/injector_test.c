/* Real host ptrace regression tests, using child processes only. Never attaches
 * to the player or exercises the ARM remote-syscall bootstrap on x86. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/ptrace.h>
#include <sys/sem.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>
static int inject_signal,hold_wait,tracked_pid,fail_write,deny_poketext,seizes;
/* One thread of a multi-threaded child: never acknowledges its stop (I/O),
 * or answers INTERRUPT with ESRCH. */
static int hold_tid,esrch_tid;
static int emulate_arm,arm_cont,arm_event,arm_timeout,arm_mask_fail;
static uint32_t arm_regs[18],arm_saved[18];static uint64_t arm_mask;
/* What the target ran with: the mask installed for the stub and the 8 stub
 * bytes at its PC when it was first resumed. */
static uint64_t arm_stub_mask;static unsigned char arm_stub_seen[8];
/* Files the injector opens and bytes it reads, to show what it never touches. */
static char opened[16][160];static unsigned open_count;static long file_bytes;
static int test_open(const char *p,int flags,...){
 int mode=0;if(flags&O_CREAT){va_list ap;va_start(ap,flags);mode=va_arg(ap,int);va_end(ap);}
 snprintf(opened[open_count++%16],sizeof opened[0],"%s",p);return (int)syscall(SYS_openat,AT_FDCWD,p,flags,mode);
}
static ssize_t test_read(int fd,void *b,size_t n){ssize_t k=(ssize_t)syscall(SYS_read,fd,b,n);if(k>0)file_bytes+=k;return k;}
static ssize_t test_pread(int fd,void *b,size_t n,off_t at){ssize_t k=(ssize_t)syscall(SYS_pread64,fd,b,n,at);if(k>0)file_bytes+=k;return k;}
static int was_opened(const char *p){for(unsigned i=0;i<open_count&&i<16;i++)if(!strcmp(opened[i],p))return 1;return 0;}
/* A directory read that fails at the end of every pass (dir_fail). */
struct ub_dir;
static int test_dir_read(struct ub_dir *d,const char **name);
/* The fixture waits for the state a check needs, never for a fixed time:
 * SETTLE_MS is only reached when the state never comes, and the check after
 * the wait then fails. (A fixed 1 or 10 ms was enough on an idle machine
 * only: under load the child had not run yet, see the signal case below.) */
#define SETTLE_MS 10000ULL
static unsigned long long mono_ms(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return (unsigned long long)t.tv_sec*1000ULL+(unsigned long long)t.tv_nsec/1000000ULL;}
#define WAIT_UNTIL(cond) do{unsigned long long until_=mono_ms()+SETTLE_MS;while(!(cond)&&mono_ms()<until_)usleep(200);}while(0)
/* A task's scheduler state from /proc/<pid>/task/<tid>/stat (after the name):
 * S sleeping, T stopped, t ptrace stop. Raw calls: open/read are counted below. */
static char task_state(int pid,int tid){
 char p[96],b[512];snprintf(p,sizeof p,"/proc/%d/task/%d/stat",pid,tid);
 int fd=(int)syscall(SYS_openat,AT_FDCWD,p,O_RDONLY);if(fd<0)return '?';
 int n=(int)syscall(SYS_read,fd,b,sizeof b-1);syscall(SYS_close,fd);if(n<=0)return '?';
 b[n]=0;char *r=strrchr(b,')');return r&&r[1]&&r[2]?r[2]:'?';
}
static long test_ptrace(enum __ptrace_request req,...){
 va_list ap;va_start(ap,req);int tid=va_arg(ap,int);void *addr=va_arg(ap,void *),*data=va_arg(ap,void *);va_end(ap);
 if(req==PTRACE_SEIZE)seizes++;
 if(req==PTRACE_INTERRUPT&&esrch_tid&&tid==esrch_tid){errno=ESRCH;return -1;}
 if(emulate_arm){
  if(req==PTRACE_GETREGS){memcpy(data,arm_regs,sizeof arm_regs);return 0;}
  if(req==PTRACE_SETREGS){memcpy(arm_regs,data,sizeof arm_regs);return 0;}
  if(req==PTRACE_GETSIGMASK){memcpy(data,&arm_mask,8);return 0;}
  if(req==PTRACE_SETSIGMASK){if(arm_mask_fail){errno=EIO;return -1;}memcpy(&arm_mask,data,8);if(!arm_cont)arm_stub_mask=arm_mask;return 0;}
  if(req==PTRACE_CONT){if(!arm_cont)memcpy(arm_stub_seen,(void *)(uintptr_t)arm_regs[15],8);++arm_cont;arm_event=arm_timeout?0:1;if(arm_cont==2){arm_regs[15]+=2;arm_regs[0]=0x12345000;}return 0;}
  if(req==PTRACE_INTERRUPT){arm_event=1;arm_regs[15]=(arm_saved[15]&~3u)+4;return 0;}
 }
 if(req==PTRACE_POKETEXT&&deny_poketext){errno=EIO;return -1;}
 /* libc's PEEK interface returns the word; the raw Linux syscall writes it
  * through data. Model that transport for the read-only stop diagnostic. */
 if(req==PTRACE_PEEKTEXT){long word;if(syscall(SYS_ptrace,req,tid,addr,&word)<0)return -1;return word;}
 long r=syscall(SYS_ptrace,req,tid,addr,data);
 /* A signal that reaches the thread while it is being stopped: the case needs
  * it to be in its signal-delivery-stop before our INTERRUPT. Linux takes a
  * pending INTERRUPT trap before it dequeues a signal, so when the thread had
  * not run yet (a loaded machine, a fixed 1 ms wait) the signal simply stayed
  * pending through the stop: correct, but not the case under test. Wait until
  * the seized thread reports the ptrace stop the signal causes. */
 if(!r&&req==PTRACE_SEIZE&&inject_signal){syscall(SYS_tgkill,tid,tid,SIGUSR1);WAIT_UNTIL(task_state(tid,tid)=='t');}
 return r;
}
static pid_t test_waitpid(pid_t pid,int *status,int flags){if(hold_tid&&pid==hold_tid)return 0;if(emulate_arm&&pid==tracked_pid){if(!arm_event)return 0;arm_event=0;*status=(SIGTRAP<<8)|0x7f;return pid;}if(hold_wait&&pid==tracked_pid)return 0;return (pid_t)syscall(SYS_wait4,pid,status,flags,0);}
static ssize_t test_pwrite(int fd,const void *bytes,size_t n,off_t at){if(fail_write<0||(fail_write>0&&--fail_write==0)){errno=EIO;return -1;}return (ssize_t)syscall(SYS_pwrite64,fd,bytes,n,at);}
#define ptrace test_ptrace
#define waitpid test_waitpid
#define pwrite test_pwrite
#define open test_open
#define read test_read
#define pread test_pread
#define ub_dir_read test_dir_read
/* platform/delivery/premain.c's answer, for the refusal test: a fully pre-main child. */
static const char *premain_only_name;
int ub_premain_only(const char *name);
int ub_premain_only(const char *name){return premain_only_name&&!strcmp(name,premain_only_name);}
#include "platform/delivery/injector.c"
#undef ptrace
#undef waitpid
#undef pwrite
#undef open
#undef read
#undef pread
#undef ub_dir_read
int ub_dir_read(struct ub_dir *d,const char **name);
static int dir_fail;
static int test_dir_read(struct ub_dir *d,const char **name){int rc=ub_dir_read(d,name);if(!rc&&dir_fail){d->err=errno=EIO;return -1;}return rc;}
static int failures;static volatile int *shared;
#define CHECK(c) do{if(!(c)){printf("FAIL line %d: %s\n",__LINE__,#c);failures++;}}while(0)
static void usr1(int sig){(void)sig;shared[0]++;}
static int child(void){
 shared[0]=0;shared[1]=0;int pid=fork();if(!pid){signal(SIGUSR1,usr1);shared[1]=1;for(;;)pause();}
 while(!shared[1])usleep(100);
 return pid;
}
static int unprotected_bd_child(const char *name){
 shared[0]=shared[1]=0;int pid=fork();
 if(!pid){prctl(PR_SET_NAME,name);shared[1]=1;for(;;)pause();}
 while(!shared[1])usleep(100);
 return pid;
}
static void end_child(int pid){kill(pid,SIGKILL);waitpid(pid,0,0);}
/* The system call a thread is in (/proc/<pid>/task/<tid>/syscall), -2 if none. */
static long task_syscall(int pid,int tid){
 char p[96],b[64];snprintf(p,sizeof p,"/proc/%d/task/%d/syscall",pid,tid);
 int fd=open(p,O_RDONLY),n=fd<0?-1:(int)read(fd,b,sizeof b-1);if(fd>=0)close(fd);
 if(n<=0)return -2;
 b[n]=0;return (b[0]>='0'&&b[0]<='9')?atol(b):-2;
}
/* Back in its semaphore wait after a stop: sleeping inside semop/semtimedop. */
static int waiting_in(int pid,int tid,long nr){return task_state(pid,tid)=='S'&&task_syscall(pid,tid)==nr;}
static char child_state(int pid){char p[64],b[4096];snprintf(p,sizeof p,"/proc/%d/status",pid);int fd=open(p,O_RDONLY);int n=read(fd,b,sizeof b-1);close(fd);if(n<0)return '?';b[n]=0;char *s=strstr(b,"State:");return s?s[7]:'?';}
static int failed_callback(int pid,int mem,void *arg){(void)pid;(void)mem;(void)arg;return -2;}
static unsigned char *vm;static int vm_maps,vm_moves,vm_fail_move,vm_fail_recovery;
static int vm_syscall(struct stopped *stop,int pid,uint32_t number,const uint32_t args[6],uint32_t *result){
 (void)stop;(void)pid;*result=0;
 if(number==192){*result=(uint32_t)(uintptr_t)(vm+4096*(++vm_maps));return 0;}
 if(number==125||number==91)return 0;
 if(number==163){
  ++vm_moves;
  /* Model the old kernel's destructive failure after do_munmap(target). The
   * shared child pages expose exactly the bytes seen by real /proc/pid/mem. */
  memset(vm,0,4096);
  if((vm_moves==1&&vm_fail_move)||(vm_moves==2&&vm_fail_recovery)){*result=(uint32_t)-ENOMEM;return 0;}
  memcpy(vm,(void *)(uintptr_t)args[0],args[1]);*result=args[4];return 0;
 }
 return -1;
}
/* A child sleeping in semop on sem (count 0); shared[2] gets 1 on success or
 * -errno. With a SIGUSR1 handler when handler is set. */
static int sem_child(int sem,int handler){
 shared[0]=0;shared[1]=0;shared[2]=0;int pid=fork();
 if(!pid){struct sembuf b={0,-1,0};if(handler)signal(SIGUSR1,usr1);shared[1]=1;int r=(int)syscall(SYS_semop,sem,&b,1);shared[2]=r?-errno:1;for(;;)pause();}
 while(!shared[1])usleep(100);
 /* until the kernel reports it inside semop/semtimedop */
 WAIT_UNTIL(waiting_in(pid,pid,SYS_semop)||waiting_in(pid,pid,SYS_semtimedop));
 usleep(2000);return pid;
}
/* shared[1]: semop thread ready, [2]: its semop result, [3]/[4]: idle thread
 * ready and TID. */
static int child_sem;
static void *semop_thread(void *unused){
 struct sembuf b={0,-1,0};(void)unused;shared[5]=(int)syscall(SYS_gettid);shared[1]=1;
 int r=(int)syscall(SYS_semop,child_sem,&b,1);shared[2]=r?-errno:1;for(;;)pause();return 0;
}
static void *idle_thread(void *unused){(void)unused;shared[4]=(int)syscall(SYS_gettid);shared[3]=1;for(;;)pause();return 0;}
static int two_thread_child(int sem){
 shared[1]=shared[2]=shared[3]=shared[4]=shared[5]=0;child_sem=sem;int pid=fork();
 if(!pid){pthread_t a,b;pthread_create(&a,0,semop_thread,0);pthread_create(&b,0,idle_thread,0);for(;;)pause();}
 while(!shared[1]||!shared[3])usleep(100);
 /* until the kernel reports the thread inside semop */
 WAIT_UNTIL(waiting_in(pid,shared[5],SYS_semop));
 usleep(2000);return pid;
}
static void sem_post_one(int sem){struct sembuf b={0,1,0};semop(sem,&b,1);}
static int wait_shared(int i){WAIT_UNTIL(shared[i]);return shared[i];}
/* User CPU ticks of a process (/proc/<pid>/stat field 14). */
static unsigned long user_ticks(int pid){
 char p[64],b[512];snprintf(p,sizeof p,"/proc/%d/stat",pid);int fd=open(p,O_RDONLY),n=fd<0?-1:(int)read(fd,b,sizeof b-1);if(fd>=0)close(fd);
 if(n<=0)return 0;
 b[n]=0;char *r=strrchr(b,')');unsigned long v=0;
 if(!r||sscanf(r+2,"%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %lu",&v)!=1)v=0;
 return v;
}
/* Minimal ARM ET_DYN file: one PT_LOAD at offset 0, .dynsym with the given
 * defined functions. Enough for load_file/module_list/resolve. */
static int fake_lib(const char *path,const char *const *names,const uint32_t *values,unsigned n){
 static unsigned char f[4096];memset(f,0,sizeof f);
 Elf32_Ehdr *eh=(Elf32_Ehdr *)f;Elf32_Phdr *ph=(Elf32_Phdr *)(f+52);char *str=(char *)f+128;Elf32_Sym *sym=(Elf32_Sym *)(f+640);Elf32_Shdr *sh=(Elf32_Shdr *)(f+1024);unsigned so=1;
 memcpy(eh->e_ident,ELFMAG,4);eh->e_ident[EI_CLASS]=ELFCLASS32;eh->e_ident[EI_DATA]=ELFDATA2LSB;eh->e_ident[EI_VERSION]=EV_CURRENT;
 eh->e_type=ET_DYN;eh->e_machine=EM_ARM;eh->e_version=EV_CURRENT;eh->e_phoff=52;eh->e_shoff=1024;eh->e_ehsize=52;eh->e_phentsize=sizeof *ph;eh->e_phnum=1;eh->e_shentsize=sizeof *sh;eh->e_shnum=3;
 ph->p_type=PT_LOAD;ph->p_filesz=ph->p_memsz=sizeof f;ph->p_flags=PF_R|PF_X;ph->p_align=4096;
 for(unsigned i=0;i<n;i++){size_t l=strlen(names[i])+1;memcpy(str+so,names[i],l);sym[i+1].st_name=so;so+=(unsigned)l;sym[i+1].st_value=values[i];sym[i+1].st_info=ELF32_ST_INFO(STB_GLOBAL,STT_FUNC);sym[i+1].st_shndx=1;}
 sh[1].sh_type=SHT_DYNSYM;sh[1].sh_flags=SHF_ALLOC;sh[1].sh_offset=640;sh[1].sh_size=(n+1)*sizeof *sym;sh[1].sh_link=2;sh[1].sh_entsize=sizeof *sym;
 sh[2].sh_type=SHT_STRTAB;sh[2].sh_offset=128;sh[2].sh_size=so;
 int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0600);if(fd<0)return -1;int ok=write(fd,f,sizeof f)==(ssize_t)sizeof f;close(fd);return ok?0:-1;
}
static void *map_file(const char *path,uintptr_t at){int fd=open(path,O_RDONLY);void *m=mmap((void *)at,4096,PROT_READ,MAP_PRIVATE,fd,0);close(fd);return m;}
static int fd_count(void){int n=0;DIR *d=opendir("/proc/self/fd");struct dirent *e;while(d&&(e=readdir(d)))n++;if(d)closedir(d);return n;}
int main(void){
 shared=mmap(0,4096,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_ANONYMOUS,-1,0);CHECK(shared!=MAP_FAILED);
 /* All callers share this precondition; refusing an unprotected BD process
  * must happen before even SEIZE, including transactions that would fail. */
 {const char *names[]={"apl_bdv","apl_setting","apl_meda_bdplay","apl_meda_dvdv"};for(unsigned i=0;i<4;i++){
  int unprotected=unprotected_bd_child(names[i]),before=seizes;struct stopped rejected;
  CHECK(stop_threads(unprotected,&rejected)==-1&&errno==EPERM&&seizes==before);   /* a Class A child: never stopped */
  CHECK(ub_while_stopped(unprotected,failed_callback,0)==-1&&seizes==before);
  CHECK(child_state(unprotected)!='T');end_child(unprotected);}}
 /* A pre-main child is refused before SEIZE by every caller (the pre-main
  * invariant), whatever name list or receipt the EVW2 gate would accept. */
 {int refused=unprotected_bd_child("premain_kid"),before=seizes;struct stopped rejected;premain_only_name="premain_kid";
  CHECK(stop_threads(refused,&rejected)==-1&&errno==EPERM&&seizes==before);
  CHECK(ub_while_stopped(refused,failed_callback,0)==-1&&seizes==before);
  CHECK(child_state(refused)!='T');premain_only_name=0;end_child(refused);}
 int pid=child();struct stopped s;inject_signal=1;
 CHECK(stop_threads(pid,&s)==0);inject_signal=0;CHECK(s.signal[0]==SIGUSR1);CHECK(s.delivery[0]);CHECK(shared[0]==0);
 if(s.mem>=0)close(s.mem);
 detach_all(&s);WAIT_UNTIL(shared[0]);CHECK(shared[0]==1);CHECK(child_state(pid)!='T');CHECK(!deferred.n);end_child(pid);
 pid=child();kill(pid,SIGSTOP);int status;waitpid(pid,&status,WUNTRACED);CHECK(WIFSTOPPED(status));
 CHECK(stop_threads(pid,&s)==0);if(s.mem>=0)close(s.mem);
 detach_all(&s);WAIT_UNTIL(child_state(pid)=='T');CHECK(child_state(pid)=='T');kill(pid,SIGCONT);end_child(pid);
 pid=child();tracked_pid=pid;hold_wait=1;unsigned long long start=ub_now_ms();
 CHECK(stop_threads(pid,&s)==-1);CHECK(ub_now_ms()-start<1500);CHECK(deferred.n==1);
 hold_wait=0;ub_injector_poll();CHECK(!deferred.n);WAIT_UNTIL(child_state(pid)!='T');CHECK(child_state(pid)!='T');end_child(pid);
 pid=child();CHECK(ub_while_stopped(pid,failed_callback,0)==-2);WAIT_UNTIL(child_state(pid)=='T');CHECK(child_state(pid)=='T');end_child(pid);
 /* Real /proc child memory plus executable mapping. Multiple bytes including
  * an odd-address string; rejecting a later site must leave earlier ones alone. */
 unsigned char *code=mmap((void *)0x10000000,4096,PROT_READ|PROT_WRITE|PROT_EXEC,MAP_SHARED|MAP_ANONYMOUS,-1,0);CHECK(code!=MAP_FAILED);CHECK((uintptr_t)code<=UINT32_MAX);
 memset(code,0x11,4096);unsigned char old[6],next[6],bad[6];memset(old,0x11,6);memset(next,0x22,6);memset(bad,0x33,6);
 pid=child();struct ub_code_patch patches[2]={{(uint32_t)(uintptr_t)code+1,6,old,0,next},{(uint32_t)(uintptr_t)code+21,6,bad,0,next}};
 CHECK(ub_patch_code(pid,patches,2)==1);CHECK(strstr(ub_patch_stage(),"unknown bytes"));CHECK(!memcmp(code+1,old,6));
 patches[1].expected=old;CHECK(ub_patch_code(pid,patches,2)==0);CHECK(!memcmp(code+1,next,6));CHECK(!memcmp(code+21,next,6));CHECK(ub_patch_code(pid,patches,2)==0);
 patches[0].replacement=old;patches[1].replacement=old;patches[0].expected=next;patches[1].expected=next;
 fail_write=2;CHECK(ub_patch_code(pid,patches,2)==-1);CHECK(strstr(ub_patch_stage(),"rollback verified"));CHECK(!memcmp(code+1,next,6));CHECK(!memcmp(code+21,next,6));CHECK(child_state(pid)!='T');
 CHECK(ub_patch_code(pid,patches,2)==0);CHECK(!memcmp(code+1,old,6));
 patches[0].expected=old;patches[0].replacement=next;fail_write=-1;
 CHECK(ub_patch_code(pid,patches,1)==-1);CHECK(!memcmp(code+1,old,6));CHECK(code[0]==0x11&&code[7]==0x11);CHECK(child_state(pid)!='T');
 deny_poketext=1;CHECK(ub_patch_code(pid,patches,1)==-1);WAIT_UNTIL(child_state(pid)!='T');CHECK(child_state(pid)!='T');CHECK(!memcmp(code+1,old,6));fail_write=deny_poketext=0;end_child(pid);
 /* The child executes an x86 short branch inside the intended patch window.
  * The real architecture-aware PC read must reject without changing bytes. */
 code[0]=0xeb;code[1]=0xfe;unsigned char spinning[2]={0xeb,0xfe},nop[2]={0x90,0x90};
 /* running inside the window: it has begun and then spent user time, all of it in the loop */
 shared[6]=0;pid=fork();if(!pid){shared[6]=1;((void (*)(void))code)();_exit(0);}
 WAIT_UNTIL(shared[6]);{unsigned long t0=user_ticks(pid);WAIT_UNTIL(user_ticks(pid)>t0);}
 struct ub_code_patch busy={(uint32_t)(uintptr_t)code,2,spinning,0,nop};CHECK(ub_patch_code(pid,&busy,1)==-1);CHECK(strstr(ub_patch_stage(),"busy TID"));CHECK(!memcmp(code,spinning,2));end_child(pid);munmap(code,4096);
 /* Emulate only the ARM CPU/ptrace register transport, keeping actual child
  * memory and injector state machine. Cover the sync trap, masks, and a final trap
  * racing the timeout interrupt; the private SIGTRAP must never be reinjected. */
 unsigned char *stubmap=mmap((void *)0x12000000,4096,PROT_READ|PROT_WRITE|PROT_EXEC,MAP_SHARED|MAP_ANONYMOUS,-1,0);CHECK(stubmap!=MAP_FAILED);memset(stubmap,0x66,4096);
 pid=child();CHECK(stop_threads(pid,&s)==0);tracked_pid=pid;memset(arm_regs,0,sizeof arm_regs);arm_regs[15]=(uint32_t)(uintptr_t)stubmap;arm_regs[7]=99;arm_regs[17]=123;memcpy(arm_saved,arm_regs,sizeof arm_regs);arm_mask=0x1234;arm_cont=arm_event=0;emulate_arm=1;
 uint32_t args[6]={1,2,3,4,5,6},result=0;CHECK(remote_syscall(&s,pid,192,args,&result)==0);CHECK(result==0x12345000);CHECK(!memcmp(arm_regs,arm_saved,sizeof arm_regs));CHECK(arm_mask==0x1234);CHECK(stubmap[0]==0x66&&stubmap[7]==0x66);
 /* Silent Thumb breakpoints (udf #1) around svc 0, and SIGTRAP left unblocked
  * so the kernel never resets the target's SIGTRAP disposition. */
 CHECK(!memcmp(arm_stub_seen,"\x01\xde\x00\xdf\x01\xde\x00\xbf",8));
 CHECK(arm_stub_mask==(~0ull&~(1ull<<(SIGTRAP-1))));
 arm_timeout=1;arm_cont=arm_event=0;s.until=ub_now_ms()+100;CHECK(remote_syscall(&s,pid,192,args,&result)==-1);CHECK(!s.quarantine);CHECK(s.signal[0]==0);CHECK(!memcmp(arm_regs,arm_saved,sizeof arm_regs));CHECK(arm_mask==0x1234);CHECK(stubmap[0]==0x66&&stubmap[7]==0x66);
 arm_timeout=0;arm_mask_fail=1;s.until=ub_now_ms()+500;CHECK(remote_syscall(&s,pid,192,args,&result)==-1);CHECK(stubmap[0]==0x66);CHECK(!s.quarantine);arm_mask_fail=0;
 /* The 8-byte stub stays inside the PC's page: a PC in the last word of the
  * mapping (the next page is not mapped here; in apl_bdv it is RW data) runs
  * the stub one word earlier, and every byte is restored. */
 CHECK(stub_address(0x12000ffcu)==0x12000ff8u&&stub_address(0x12000ffeu)==0x12000ff8u&&stub_address(0x12000ff8u)==0x12000ff8u&&stub_address(0x12000ffau)==0x12000ff8u);
 CHECK(stub_address(0x12001000u)==0x12001000u&&stub_address(0x12000002u)==0x12000000u);
 for(uint32_t at=0;at<8;at+=2){uint32_t pc=(uint32_t)(uintptr_t)stubmap+4088+at;
  memset(arm_regs,0,sizeof arm_regs);arm_regs[15]=pc;arm_regs[7]=99;arm_regs[17]=123;memcpy(arm_saved,arm_regs,sizeof arm_regs);arm_cont=arm_event=0;result=0;s.until=ub_now_ms()+500;
  CHECK(remote_syscall(&s,pid,192,args,&result)==0);CHECK(result==0x12345000);CHECK(!memcmp(arm_regs,arm_saved,sizeof arm_regs));CHECK(!s.quarantine);
  CHECK(stubmap[4088]==0x66&&stubmap[4095]==0x66);}
 /* A PC outside executable memory is refused before any byte or register changes. */
 {unsigned char *data=mmap((void *)0x12100000,4096,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_ANONYMOUS,-1,0);CHECK(data!=MAP_FAILED);memset(data,0x77,4096);
  int dpid=child();struct stopped d;emulate_arm=0;CHECK(stop_threads(dpid,&d)==0);emulate_arm=1;tracked_pid=dpid;
  memset(arm_regs,0,sizeof arm_regs);arm_regs[15]=(uint32_t)(uintptr_t)data;memcpy(arm_saved,arm_regs,sizeof arm_regs);arm_cont=0;
  CHECK(remote_syscall(&d,dpid,192,args,&result)==-1);CHECK(arm_cont==0);CHECK(!memcmp(arm_regs,arm_saved,sizeof arm_regs));CHECK(data[0]==0x77&&data[7]==0x77);CHECK(!d.quarantine);
  emulate_arm=0;if(d.mem>=0)close(d.mem);detach_all(&d);end_child(dpid);munmap(data,4096);emulate_arm=1;tracked_pid=pid;}
 /* A thread that holds a dequeued signal is never resumed for a remote call. */
 memset(arm_regs,0,sizeof arm_regs);arm_regs[15]=(uint32_t)(uintptr_t)stubmap;memcpy(arm_saved,arm_regs,sizeof arm_regs);arm_cont=0;s.signal[0]=SIGUSR1;
 CHECK(remote_syscall(&s,pid,192,args,&result)==-1);CHECK(arm_cont==0);CHECK(stubmap[0]==0x66);CHECK(!s.quarantine);s.signal[0]=0;emulate_arm=0;
 if(s.mem>=0)close(s.mem);
 detach_all(&s);end_child(pid);munmap(stubmap,4096);
 /* Real kernel: a dequeued signal recorded while the thread now sits in an
  * event-stop (our INTERRUPT) is not lost on detach. Linux ignores a detach
  * signal there, so it must be queued again. */
 pid=child();CHECK(stop_threads(pid,&s)==0);CHECK(!s.signal[0]&&!s.delivery[0]);
 s.signal[0]=SIGUSR1;if(s.mem>=0)close(s.mem);detach_all(&s);
 WAIT_UNTIL(shared[0]);
 CHECK(shared[0]==1);CHECK(child_state(pid)!='T');end_child(pid);
 vm=mmap((void *)0x11000000,4096*3,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_ANONYMOUS,-1,0);CHECK(vm!=MAP_FAILED);CHECK((uintptr_t)vm<=UINT32_MAX);
 unsigned char *orig=malloc(4096),*replacement=malloc(4096);memset(orig,0x44,4096);memset(replacement,0x55,4096);
 memcpy(vm,orig,4096);pid=child();remote_syscall_test=vm_syscall;vm_maps=vm_moves=0;vm_fail_move=1;
 CHECK(ub_overlay_pages(pid,(uint32_t)(uintptr_t)vm,orig,replacement,4096)==UB_OVERLAY_SWAP);CHECK(vm_moves==2);CHECK(!memcmp(vm,orig,4096));CHECK(child_state(pid)!='T');end_child(pid);
 memcpy(vm,orig,4096);pid=child();vm_maps=vm_moves=0;vm_fail_recovery=1;
 CHECK(ub_overlay_pages(pid,(uint32_t)(uintptr_t)vm,orig,replacement,4096)==UB_OVERLAY_RECOVER);WAIT_UNTIL(child_state(pid)=='T');CHECK(child_state(pid)=='T');end_child(pid);
 memcpy(vm,orig,4096);pid=child();vm_maps=vm_moves=0;vm_fail_move=vm_fail_recovery=0;
 CHECK(ub_overlay_pages(pid,(uint32_t)(uintptr_t)vm,orig,replacement,4096)==0);CHECK(!memcmp(vm,replacement,4096));CHECK(child_state(pid)!='T');end_child(pid);
 remote_syscall_test=0;free(orig);free(replacement);munmap(vm,4096*3);

 /* Thread scan: a pass ending in a read error is incomplete, even when it adds
  * no thread. The transaction is deferred and nothing stays stopped. */
 pid=child();dir_fail=1;errno=0;
 CHECK(stop_threads(pid,&s)==-1);CHECK(errno==EIO);dir_fail=0;WAIT_UNTIL(child_state(pid)!='T');CHECK(child_state(pid)!='T');CHECK(!deferred.n);
 CHECK(stop_threads(pid,&s)==0);if(s.mem>=0)close(s.mem);detach_all(&s);end_child(pid);

 /* semop interrupted by our own stop repeats on resume: the child keeps
  * waiting and later gets the semaphore instead of EINTR. */
 CHECK(repeat_call(NR_SEMOP,-EINTR,1)&&!repeat_call(NR_SEMTIMEDOP,-EINTR,1));
 CHECK(!repeat_call(NR_SEMOP,-EINTR,0)&&!repeat_call(NR_SEMOP,0,1)&&!repeat_call(NR_SEMOP,-512,1)&&!repeat_call(SYS_read,-EINTR,1));
 int sem=semget(IPC_PRIVATE,1,IPC_CREAT|0600);CHECK(sem>=0);CHECK(!semctl(sem,0,SETVAL,0));
 pid=sem_child(sem,0);
 CHECK(stop_threads(pid,&s)==0);
 {struct user_regs_struct r;CHECK(!ptrace(PTRACE_GETREGS,pid,0,&r));CHECK(r.rax==r.orig_rax&&(r.orig_rax==SYS_semop||r.orig_rax==SYS_semtimedop));}
 if(s.mem>=0){close(s.mem);}detach_all(&s);WAIT_UNTIL(shared[2]||waiting_in(pid,pid,SYS_semop)||waiting_in(pid,pid,SYS_semtimedop));
 CHECK(shared[2]==0);CHECK(child_state(pid)!='T');
 /* and again while it is still waiting: the rewound call is an ordinary wait */
 CHECK(stop_threads(pid,&s)==0);if(s.mem>=0)close(s.mem);detach_all(&s);WAIT_UNTIL(shared[2]||waiting_in(pid,pid,SYS_semop)||waiting_in(pid,pid,SYS_semtimedop));CHECK(shared[2]==0);
 sem_post_one(sem);CHECK(wait_shared(2)==1);end_child(pid);
 /* A foreign signal that interrupted the wait keeps its EINTR. */
 CHECK(!semctl(sem,0,SETVAL,0));pid=sem_child(sem,1);inject_signal=1;
 CHECK(stop_threads(pid,&s)==0);inject_signal=0;CHECK(s.signal[0]==SIGUSR1);
 if(s.mem>=0){close(s.mem);}detach_all(&s);
 CHECK(wait_shared(2)==-EINTR);CHECK(shared[0]==1);end_child(pid);
 /* Finite semtimedop must retain EINTR instead of restarting its full relative
  * deadline. Exercise the real host syscall and inspect the stopped result. */
 CHECK(!semctl(sem,0,SETVAL,0));shared[1]=shared[2]=0;pid=fork();
 if(!pid){struct sembuf b={0,-1,0};struct timespec timeout={20,0};shared[1]=1;
  int r=(int)syscall(SYS_semtimedop,sem,&b,1,&timeout);shared[2]=r?-errno:1;for(;;)pause();}
 while(!shared[1])usleep(100);
 WAIT_UNTIL(waiting_in(pid,pid,SYS_semtimedop));CHECK(stop_threads(pid,&s)==0);
 {struct user_regs_struct r;CHECK(!ptrace(PTRACE_GETREGS,pid,0,&r));CHECK((long)r.rax==-EINTR&&r.orig_rax==SYS_semtimedop);}
 if(s.mem>=0){close(s.mem);}detach_all(&s);CHECK(wait_shared(2)==-EINTR);end_child(pid);
 /* An incomplete stop (one thread never stops, or its INTERRUPT fails) is
  * detached at once; a semop our INTERRUPT already broke in another thread
  * still repeats instead of returning EINTR. */
 for(int mode=0;mode<2;mode++){
  CHECK(!semctl(sem,0,SETVAL,0));pid=two_thread_child(sem);
  if(mode)esrch_tid=shared[4];else hold_tid=shared[4];
  CHECK(stop_threads(pid,&s)==-1);hold_tid=esrch_tid=0;
  WAIT_UNTIL((ub_injector_poll(),!deferred.n));
  WAIT_UNTIL(shared[2]||waiting_in(pid,shared[5],SYS_semop));CHECK(shared[2]==0);CHECK(child_state(pid)!='T');
  sem_post_one(sem);CHECK(wait_shared(2)==1);end_child(pid);
 }
 semctl(sem,0,IPC_RMID);

 /* load_file: a device node is never opened; a large non-ELF regular file is
  * rejected from its header, not read whole. */
 char dir[]="/tmp/ub820-injector-XXXXXX",path[200];CHECK(mkdtemp(dir)!=0);
 struct elf e;open_count=0;
 CHECK(load_file("/dev/zero",&e)==-1);CHECK(!was_opened("/dev/zero"));
 snprintf(path,sizeof path,"%s/big.dat",dir);
 {int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0600);static char junk[1<<20];memset(junk,'x',sizeof junk);CHECK(write(fd,junk,sizeof junk)==(ssize_t)sizeof junk);close(fd);}
 file_bytes=0;CHECK(load_file(path,&e)==-1);CHECK(file_bytes<=(long)sizeof(Elf32_Ehdr));
 unlink(path);

 /* module_list with nothing usable (an x86 process) closes its mem fd. */
 pid=child();{int before=fd_count();struct modules ms;CHECK(module_list(pid,&ms)==-1);CHECK(fd_count()==before);}end_child(pid);

 /* resolve: ld.so below libc (as on the player) never supplies malloc/free;
  * pthread names come from libpthread; ld.so-only names still resolve.
  * Each file is loaded once by module_list, never again per import. */
 static const char *const ld_names[]={"malloc","free","__tls_get_addr"},*const c_names[]={"malloc","free","pthread_mutex_lock","memcpy"},*const pt_names[]={"pthread_mutex_lock"};
 static const uint32_t ld_values[]={0x101,0x111,0x121},c_values[]={0x201,0x211,0x221,0x231},pt_values[]={0x301};
 char ld[200],libc[200],pt[200];
 snprintf(ld,sizeof ld,"%s/ld-2.20-test.so",dir);snprintf(libc,sizeof libc,"%s/libc-test.so",dir);snprintf(pt,sizeof pt,"%s/libpthread-test.so",dir);
 CHECK(!fake_lib(ld,ld_names,ld_values,3)&&!fake_lib(libc,c_names,c_values,4)&&!fake_lib(pt,pt_names,pt_values,1));
 void *mld=map_file(ld,0x14000000),*mc=map_file(libc,0x14100000),*mpt=map_file(pt,0x14200000);
 void *dev=mmap((void *)0x14300000,4096,PROT_READ,MAP_PRIVATE,open("/dev/zero",O_RDONLY),0);
 CHECK(mld==(void *)0x14000000&&mc==(void *)0x14100000&&mpt==(void *)0x14200000&&dev!=MAP_FAILED);
 pid=child();
 {struct modules ms;open_count=0;CHECK(module_list(pid,&ms)==0);CHECK(ms.n==3);CHECK(!was_opened("/dev/zero"));
  open_count=0;
  CHECK(resolve(&ms,"malloc")==0x14100201);CHECK(resolve(&ms,"free")==0x14100211);CHECK(resolve(&ms,"memcpy")==0x14100231);
  CHECK(resolve(&ms,"pthread_mutex_lock")==0x14200301);CHECK(resolve(&ms,"__tls_get_addr")==0x14000121);CHECK(!resolve(&ms,"absent"));
  CHECK(!open_count);
  module_free(&ms);CHECK(ms.mem==-1);}
 end_child(pid);munmap(mld,4096);munmap(mc,4096);munmap(mpt,4096);munmap(dev,4096);unlink(ld);unlink(libc);unlink(pt);rmdir(dir);

 /* thread-busy: a thread that exited while being stopped (tid 0) is skipped,
  * not a failed register read that costs an install attempt. */
 {static const unsigned char x[4]={1,2,3,4};struct ub_hook_spec h={0x10000,4,"r","o",x,x,0};struct ub_payload_variant v={"1.82","",&h,1,0,0,0,0,0};
  pid=child();CHECK(stop_threads(pid,&s)==0);s.tids[s.n]=0;s.n++;CHECK(prefix_busy(&s,&v)==0);s.n--;
  if(s.mem>=0){close(s.mem);}detach_all(&s);end_child(pid);}

 /* Hook sites that are not stock are refused before any stop: no SEIZE. */
 {char sha[65];CHECK(!ub_hash_file("/proc/self/exe",sha));
  unsigned char *site=mmap((void *)0x15000000,4096,PROT_READ|PROT_WRITE|PROT_EXEC,MAP_SHARED|MAP_ANONYMOUS,-1,0);CHECK(site==(void *)0x15000000);
  memcpy(site,"\x2d\xe9\xf0\x41",4);
  static const unsigned char stock[4]={0x2d,0xe9,0xf0,0x41},other[4]={0xdf,0xf8,0x00,0xf0};
  struct ub_hook_spec h={0x15000000,4,"r","o",other,other,0},hu={0x16000000,4,"r","o",stock,stock,0};
  struct ub_payload_variant v={"1.82",sha,&h,1,0,0,0,0,0},vu={"1.82",sha,&hu,1,0,0,0,0,0};
  struct ub_payload p={"test",sha,0,0,&v,1,0,0},pu={"test",sha,0,0,&vu,1,0,0};
  pid=child();seizes=0;
  CHECK(ub_hook_sites(pid,&p,sha)==1);CHECK(strstr(ub_install_stage(),"not stock"));
  CHECK(ub_install_payload(pid,&p)==1);CHECK(!seizes);CHECK(child_state(pid)!='T');
  CHECK(ub_hook_sites(pid,&pu,sha)==-1);CHECK(strstr(ub_install_stage(),"unreadable"));
  CHECK(ub_install_payload(pid,&pu)==-1);CHECK(!seizes);
  h.expected=stock;CHECK(ub_hook_sites(pid,&p,sha)==0);
  end_child(pid);munmap(site,4096);}
 puts(failures?"injector_test FAILED":"injector_test passed");return failures!=0;
}
