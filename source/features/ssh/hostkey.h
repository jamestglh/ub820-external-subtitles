/* SSH host key and the secret, through the stick store (included by module.c after
 * runtime.h).
 *
 * Job 1 (read only, also with writes not enabled): the selected authentication input
 * (sub/authorized_keys for auth=key, sub/ssh_password for auth=password) and, with
 * hostkey=stick, sub/ssh_hostkey ("load": it also finds the previous complete copy of an
 * interrupted replacement on a verified stick). Its JOB_DONE handler copies the outputs into the
 * SSH RAM directory and records the result; the lifecycle acts on it:
 *   valid        the stick's key becomes /tmp/.ub820_ssh/hostkey (0600);
 *   absent       the RAM key of this power cycle, or a new one, is used and kept on the stick;
 *   damaged      the same, and the stick's file is first kept aside as sub/ssh_hostkey.bad;
 *   unreadable   (no stick, a read error) the stick is never written, its state being unknown.
 * Whatever the stick holds, SSH starts: the fallback is a RAM-only key that lasts until the power
 * cycle. A new key is made by the dropbearkey child in the module's own RAM directory (never under
 * the store's job/, never inside a store event), reaped by pid within 20 s.
 *
 * The persistence job (only when job 1 found no usable key, and writes are enabled here): one
 * composed job whose run 1 reads sub/ssh_hostkey again on its own attachment and whose run 2
 * writes only from that read's decision (JOB_BETWEEN): valid -> nothing written (that stick
 * already holds a key, used from the next start); absent -> the RAM key; damaged -> the bytes
 * this run 1 read to sub/ssh_hostkey.bad ("write!"), then the RAM key; unreadable -> nothing.
 * Outcome by op: key written -> saved; .bad failed -> nothing replaced; .bad written and key failed
 * -> the damaged file kept aside, the new key in RAM only. An unknown result is never replayed.
 *
 * hostkey=ram: the stick is not consulted; the RAM key is reused across
 * Stop/Start and a power cycle makes a new one. */
#ifndef UB_SSH_HOSTKEY_H
#define UB_SSH_HOSTKEY_H
#include "ed25519_pub.h"
#include "platform/os/sha256.h"

#define STICK_HOSTKEY UB_UFS_STICK_PREFIX "sub/ssh_hostkey"
#define STICK_HOSTKEY_BAD UB_UFS_STICK_PREFIX "sub/ssh_hostkey.bad"
#define HOSTKEY_COPY DIR "/hostkey.stick" /* RAM copy of the stick file, removed after use */
/* Dropbear's ed25519 private key file (buf_put_ed25519_priv_key): string
 * "ssh-ed25519", uint32 64, the 32-byte seed, the 32-byte public key. */
#define HOSTKEY_BYTES 83
#define HOSTKEY_FP 51 /* "SHA256:" + 43 base64 characters + NUL */

/* NULL when k[0..n) is a Dropbear ed25519 private key whose public half
 * belongs to its private half (pub receives it); otherwise why not. */
static const char *hostkey_check(const unsigned char *k,size_t n,unsigned char pub[32]){
 static const unsigned char head[19]={0,0,0,11,'s','s','h','-','e','d','2','5','5','1','9',0,0,0,64};
 unsigned char derived[32];
 if(n!=HOSTKEY_BYTES)return "wrong size";
 if(memcmp(k,head,sizeof head))return "not a Dropbear ed25519 key";
 ub_ed25519_public(k+19,derived);
 if(memcmp(derived,k+51,32))return "public half does not match the private key";
 memcpy(pub,k+51,32);
 return 0;
}
/* OpenSSH/Dropbear style: SHA256 of the public key blob, unpadded base64. */
static void hostkey_fingerprint(const unsigned char pub[32],char out[HOSTKEY_FP]){
 static const char b64[]="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
 unsigned char blob[51]={0,0,0,11,'s','s','h','-','e','d','2','5','5','1','9',0,0,0,32},digest[33];
 struct ub_sha256 s;char hex[65];unsigned i,o=7;
 memcpy(blob+19,pub,32);
 ub_sha256_init(&s);ub_sha256_feed(&s,blob,sizeof blob);ub_sha256_end(&s,hex);
 for(i=0;i<8;i++){
  digest[4*i]=(unsigned char)(s.h[i]>>24);digest[4*i+1]=(unsigned char)(s.h[i]>>16);
  digest[4*i+2]=(unsigned char)(s.h[i]>>8);digest[4*i+3]=(unsigned char)s.h[i];
 }
 digest[32]=0;
 memcpy(out,"SHA256:",7);
 /* 11 groups write out[7..50]; the 44th character stands for padding only
  * and is replaced by the terminator. */
 for(i=0;i<33;i+=3){
  unsigned v=(unsigned)digest[i]<<16|(unsigned)digest[i+1]<<8|digest[i+2];
  out[o++]=b64[v>>18&63];out[o++]=b64[v>>12&63];out[o++]=b64[v>>6&63];out[o++]=b64[v&63];
 }
 out[HOSTKEY_FP-1]=0;
}
/* 1: a regular file, its first bytes (at most cap) in k; 0: no such file;
 * -1: anything else (a symlink, a FIFO, a read error). Never follows a link
 * and never blocks on a special file. */
static int hostkey_file(const char *path,unsigned char *k,size_t cap,size_t *n){
 struct ub_stat st;int fd=open(path,O_RDONLY|O_NONBLOCK|O_NOFOLLOW|O_CLOEXEC),rc=1;
 *n=0;
 if(fd<0)return errno==ENOENT?0:-1;
 if(ub_fstat(fd,&st)||!S_ISREG(st.mode))rc=-1;
 else while(*n<cap){
  ssize_t r=read(fd,k+*n,cap-*n);
  if(r<0&&errno==EINTR)continue;
  if(r<0){rc=-1;break;}
  if(!r)break;
  *n+=(size_t)r;
 }
 if(close(fd))rc=-1;
 return rc;
}
/* 0 and the fingerprint: the file at path is a valid key. */
static int hostkey_valid(const char *path,char fp[HOSTKEY_FP]){
 unsigned char k[HOSTKEY_BYTES+1],pub[32];size_t n=0;int ok;
 ok=hostkey_file(path,k,sizeof k,&n)>0&&!hostkey_check(k,n,pub);
 if(ok)hostkey_fingerprint(pub,fp);
 wipe_plain(k,sizeof k);
 return ok?0:-1;
}
/* Copies a RAM file (at most 64 KiB) to another RAM path, 0600; 0 done. */
static int ram_copy(const char *from,const char *to){
 static unsigned char buf[65536];
 size_t n=0;int fd=open(from,O_RDONLY|O_CLOEXEC|O_NOFOLLOW),rc;ssize_t r=0;
 if(fd<0)return -1;
 while(n<sizeof buf&&(r=read(fd,buf+n,sizeof buf-n))>0)n+=(size_t)r;
 close(fd);
 if(r<0)return -1;
 unlink(to);rc=write_blob(to,buf,n,0600);
 wipe_plain(buf,n);
 return rc;
}

/* ---- job 1 ------------------------------------------------------------------------------------ */
static struct {
 struct ub_engage_job job;
 uint32_t id,serial;
 int inflight,fenced,done;
 struct ub_store_result res;
 char key[UB_UFS_PATH_MAX+1],secret[UB_UFS_PATH_MAX+1];
} j1;
static void job1_event(struct ub_engage_job *job,const struct ub_store_event *ev){
 (void)job;
 if(ev->kind==UB_STORE_EV_JOB_BETWEEN){ub_store_continue(ub_engage_store(),ev->u.job.job_id,UB_STORE_CONT_DONE,0,0);return;}
 if(ev->kind!=UB_STORE_EV_JOB_DONE||ev->u.job.job_id!=j1.id)return;
 j1.inflight=0;
 if(j1.fenced){j1.fenced=0;ub_engage_kick(&ub_module_ssh);return;}   /* a stop came first: its outputs are only released (a start may wait for it) */
 j1.res=ev->u.job.res;
 /* the outputs, before the next pull deletes them */
 if(j1.res.op_class[0][0]==UB_UFS_DONE&&ram_copy(j1.secret,auth==AUTH_KEY?AUTHKEYS:PLAIN))j1.res.op_class[0][0]=UB_UFS_FAILED;
 if(hostkey_store==HOSTKEY_STICK){
  unlink(HOSTKEY_COPY);
  if(j1.res.op_class[0][1]==UB_UFS_DONE&&ram_copy(j1.key,HOSTKEY_COPY))j1.res.op_class[0][1]=UB_UFS_FAILED;
 }
 j1.done=1;
 ub_engage_kick(&ub_module_ssh);
}
static int job1_submit(char *err,size_t cap){
 struct ub_store_job_spec sp;
 memset(&sp,0,sizeof sp);
 j1.serial++;j1.done=0;j1.fenced=0;
 snprintf(j1.secret,sizeof j1.secret,UB_UFS_RAM_PREFIX "ssh.%u.auth",j1.serial);
 snprintf(j1.key,sizeof j1.key,UB_UFS_RAM_PREFIX "ssh.%u.key",j1.serial);
 sp.kind=UB_STORE_J_READ;sp.run_count=1;sp.op_count=hostkey_store==HOSTKEY_STICK?2:1;
 sp.ops[0].op=UB_UFS_OP_READ;sp.ops[0].stick=auth==AUTH_KEY?STICK_AUTHKEYS:STICK_PASSWORD;sp.ops[0].ram=j1.secret;
 if(hostkey_store==HOSTKEY_STICK){sp.ops[1].op=UB_UFS_OP_LOAD;sp.ops[1].stick=STICK_HOSTKEY;sp.ops[1].ram=j1.key;}
 j1.job.on_event=job1_event;
 if(ub_engage_submit(&sp,&j1.job,&j1.id)){snprintf(err,cap,"the USB stick store cannot take the request now; try again");return -1;}
 j1.inflight=1;
 return 0;
}
static void job1_fence(void){if(j1.inflight)j1.fenced=1;j1.done=0;unlink(PLAIN);unlink(HOSTKEY_COPY);}
static int job1_result_ready(void){return j1.done;}
/* 0: the secret is in place; else why not (job 1's result). */
static int job1_secret(char *err,size_t cap){
 uint8_t c=j1.res.op_class[0][0];
 const char *name=auth==AUTH_KEY?"sub/authorized_keys":"sub/ssh_password";
 j1.done=0;
 if(c==UB_UFS_DONE)return 0;
 if(c==UB_UFS_ABSENT)snprintf(err,cap,"no %s on the stick",name);
 else snprintf(err,cap,"%s could not be read (%s)",name,ub_store_reason_name(j1.res.reason?j1.res.reason:UB_STORE_W_IO));
 unlink(HOSTKEY_COPY);
 return -1;
}

/* ---- the key ---------------------------------------------------------------------------------- */
static int persist_needed,persist_aside;   /* job 1 found no key (absent) or a damaged one: keep the new one */
static const char *persist_problem;
static char key_origin[160];
static int keygen_start(char *err,size_t cap){
 char *argv[]={(char *)DROPBEARKEY_BIN,(char *)"-t",(char *)"ed25519",(char *)"-f",(char *)HOSTKEY ".new",0};
 unlink(HOSTKEY ".new");
 keygen_pid=spawn(argv,0);
 if(keygen_pid<0){keygen_pid=0;snprintf(err,cap,"SSH host key generation failed");return -1;}
 return 0;
}
/* After job 1: 0 a valid key is at HOSTKEY; 1 the key child runs (KEYGEN); -1 err. */
static int hostkey_from_read(char *err,size_t cap){
 char fp[HOSTKEY_FP];
 persist_needed=persist_aside=0;persist_problem=0;key_origin[0]=0;
 if(hostkey_store==HOSTKEY_RAM){
  /* keep the RAM identity across Stop/Start; a user-supplied key that is not one this helper can
   * check is used as it is, not overwritten */
  struct ub_stat st;int fd=open(HOSTKEY,O_RDONLY|O_NONBLOCK|O_NOFOLLOW|O_CLOEXEC),bad;
  if(fd>=0){
   bad=ub_fstat(fd,&st)||!S_ISREG(st.mode)||st.size<=0;close(fd);
   if(bad){snprintf(err,cap,"RAM SSH host key is not a regular nonempty file");return -1;}
   if(!hostkey_valid(HOSTKEY,fp))ub_log(ID,UB_ALWAYS,"host key %s (RAM only, hostkey=ram)",fp);
   else ub_log(ID,UB_ALWAYS,"host key in RAM is not an ed25519 key this helper can check (hostkey=ram)");
   return 0;
  }
  if(errno!=ENOENT){snprintf(err,cap,"cannot open RAM SSH host key (%s)",strerror(errno));return -1;}
  snprintf(key_origin,sizeof key_origin,"RAM only, hostkey=ram");
  return keygen_start(err,cap)?-1:1;
 }
 if(hostkey_store==HOSTKEY_STICK){
  uint8_t c=j1.res.op_class[0][1];
  if(c==UB_UFS_DONE){
   unsigned char k[HOSTKEY_BYTES+1],pub[32];size_t n=0;
   if(hostkey_file(HOSTKEY_COPY,k,sizeof k,&n)<=0)snprintf(key_origin,sizeof key_origin,"RAM only until power off: the copy of sub/ssh_hostkey could not be read back; the stick was not changed");
   else if(!(persist_problem=hostkey_check(k,n,pub))){
    /* always republished: the RAM name may hold another key or a link */
    int bad=write_blob(HOSTKEY,k,n,0600);
    wipe_plain(k,sizeof k);unlink(HOSTKEY_COPY);
    if(bad){snprintf(err,cap,"cannot publish the SSH host key");return -1;}
    hostkey_fingerprint(pub,fp);ub_log(ID,UB_ALWAYS,"host key %s (from sub/ssh_hostkey)",fp);
    return 0;
   }else{persist_needed=persist_aside=1;}
   wipe_plain(k,sizeof k);
  }else if(c==UB_UFS_ABSENT)persist_needed=1;
  else snprintf(key_origin,sizeof key_origin,"RAM only until power off: sub/ssh_hostkey could not be read (%s); the stick was not changed",
                ub_store_reason_name(j1.res.reason?j1.res.reason:UB_STORE_W_IO));
  unlink(HOSTKEY_COPY);
 }
 /* the key this run uses: this power cycle's RAM key, else a new one */
 if(!hostkey_valid(HOSTKEY,fp)){ub_log(ID,UB_ALWAYS,"host key %s (kept from RAM%s%s)",fp,key_origin[0]?", ":"",key_origin);return 0;}
 if(keygen_start(err,cap))return -1;
 return 1;
}
/* KEYGEN: 0 the new key is at HOSTKEY; 1 still running; -1 err. */
static int keygen_poll(char *err,size_t cap){
 int status;pid_t r;char fp[HOSTKEY_FP];
 if(keygen_pid<=0){snprintf(err,cap,"SSH host key generation failed");return -1;}
 do{r=waitpid(keygen_pid,&status,WNOHANG);}while(r<0&&errno==EINTR);
 if(!r){
  if(ub_now_ms()<deadline_ms)return 1;
  kill(keygen_pid,SIGKILL);   /* reaped by a later pass (hostkey_job_step) */
  snprintf(err,cap,"SSH host key generation did not finish in 20 s");return -1;
 }
 keygen_pid=0;
 if(r<0||!WIFEXITED(status)||WEXITSTATUS(status)||rename(HOSTKEY ".new",HOSTKEY)){unlink(HOSTKEY ".new");snprintf(err,cap,"SSH host key generation failed");return -1;}
 chmod(HOSTKEY,0600);
 if(hostkey_valid(HOSTKEY,fp)){
  /* never persist a key the check rejects; dropbear still gets to try it */
  persist_needed=0;ub_log(ID,UB_ALWAYS,"host key in RAM only: the generated key failed the check; nothing saved");return 0;
 }
 ub_log(ID,UB_ALWAYS,"host key %s (new%s%s)",fp,key_origin[0]?", ":"",key_origin);
 return 0;
}
static int keygen_killing;
static unsigned long long keygen_kill_at;
static void keygen_cancel(void){
 if(keygen_pid>0&&!child_gone(&keygen_pid,0)){kill(keygen_pid,SIGTERM);keygen_killing=1;keygen_kill_at=ub_now_ms()+1000;}
 unlink(HOSTKEY ".new");
}

/* ---- the persistence job ---------------------------------------------------------------------- */
static struct {
 struct ub_engage_job job;
 uint32_t id,serial;
 int inflight,done,decision;          /* decision at BETWEEN: 0 valid, 1 absent, 2 damaged, 3 unreadable */
 struct ub_store_result res;
 char cur[UB_UFS_PATH_MAX+1],fresh[UB_UFS_PATH_MAX+1];
} pj;
static int store_job_busy(void){return j1.inflight||pj.inflight;}
static void persist_event(struct ub_engage_job *job,const struct ub_store_event *ev){
 (void)job;
 if(ev->u.job.job_id!=pj.id)return;
 if(ev->kind==UB_STORE_EV_JOB_BETWEEN){
  /* run 1 read this attachment's key: the write follows only from this read (store model 6.2) */
  uint8_t c=ev->u.job.res.op_class[0][0];
  struct ub_store_op ops[2];unsigned n=0;
  memset(ops,0,sizeof ops);
  if(c==UB_UFS_DONE){
   unsigned char k[HOSTKEY_BYTES+1],pub[32];size_t got=0;
   /* only bytes read here and refused by the check are "damaged"; a copy that cannot be read is
    * unreadable (ABORT): a valid key is never set aside as .bad because of a local read error */
   int rf=hostkey_file(pj.cur,k,sizeof k,&got);
   pj.decision=rf<=0?3:!hostkey_check(k,got,pub)?0:2;
   wipe_plain(k,sizeof k);
  }else pj.decision=c==UB_UFS_ABSENT?1:3;
  if(pj.decision==0){ub_store_continue(ub_engage_store(),pj.id,UB_STORE_CONT_DONE,0,0);return;}
  if(pj.decision==3||ram_copy(HOSTKEY,pj.fresh)){ub_store_continue(ub_engage_store(),pj.id,UB_STORE_CONT_ABORT,0,0);return;}
  if(pj.decision==2){ops[n].op=UB_UFS_OP_WRITE;ops[n].flags=UB_STORE_OP_STOP_ON_FAIL;ops[n].stick=STICK_HOSTKEY_BAD;ops[n].ram=pj.cur;n++;}
  ops[n].op=UB_UFS_OP_WRITE;ops[n].stick=STICK_HOSTKEY;ops[n].ram=pj.fresh;n++;
  if(ub_store_continue(ub_engage_store(),pj.id,UB_STORE_CONT_RUN,ops,(uint8_t)n))ub_store_continue(ub_engage_store(),pj.id,UB_STORE_CONT_ABORT,0,0);
  return;
 }
 if(ev->kind!=UB_STORE_EV_JOB_DONE)return;
 pj.inflight=0;pj.res=ev->u.job.res;pj.done=1;
}
/* Submitted when the key in use was not found usable on the stick (job 1: absent or damaged). */
static void hostkey_persist(void){
 struct ub_store_job_spec sp;
 if(hostkey_store!=HOSTKEY_STICK||!persist_needed)return;
 persist_needed=0;
 if(!ub_engage_write_enabled()){note("host key in RAM only: saving to USB is not enabled");return;}
 if(pj.inflight)return;
 memset(&sp,0,sizeof sp);
 pj.serial++;pj.done=0;pj.decision=-1;
 snprintf(pj.cur,sizeof pj.cur,UB_UFS_RAM_PREFIX "ssh.p%u.cur",pj.serial);
 snprintf(pj.fresh,sizeof pj.fresh,UB_UFS_RAM_PREFIX "ssh.p%u.new",pj.serial);
 sp.kind=UB_STORE_J_COMPOSED;sp.run_count=2;sp.op_count=1;
 sp.ops[0].op=UB_UFS_OP_LOAD;sp.ops[0].stick=STICK_HOSTKEY;sp.ops[0].ram=pj.cur;
 pj.job.on_event=persist_event;
 if(ub_engage_submit(&sp,&pj.job,&pj.id)){ub_log(ID,UB_ALWAYS,"host key in RAM only: the USB stick store cannot take the save now");return;}
 pj.inflight=1;
}
/* Every pass: the key child being ended, and a finished persistence job's note (by op). */
static void hostkey_job_step(void){
 if(keygen_killing){   /* SIGTERM sent by keygen_cancel; SIGKILL once after a second; reaped here */
  if(child_gone(&keygen_pid,0))keygen_killing=0;
  else if(keygen_kill_at&&ub_now_ms()>=keygen_kill_at){kill(keygen_pid,SIGKILL);keygen_kill_at=0;}
 }
 if(!keygen_killing&&keygen_pid>0&&state!=S_KEYGEN)(void)child_gone(&keygen_pid,0);   /* past its deadline: reaped once it ends */
 if(!pj.done)return;
 pj.done=0;
 {
  const struct ub_store_result *r=&pj.res;
  uint8_t bad=pj.decision==2?r->op_class[1][0]:0xff,key=r->op_class[1][pj.decision==2?1:0];
  const char *what;
  if(pj.decision==0)what="a valid key is already on the USB stick; it is used from the next start";
  else if(pj.decision==3)what="host key in RAM only: the stick's key could not be read again";
  else if(pj.decision==2&&bad!=UB_UFS_DONE)what=bad==UB_UFS_UNKNOWN?"host key in RAM only: keeping the damaged key aside may not have completed":"damaged key kept, not replaced";
  else if(key==UB_UFS_DONE)what=pj.decision==2?"saved to sub/ssh_hostkey; the damaged file was kept as sub/ssh_hostkey.bad":"saved to sub/ssh_hostkey";
  else if(key==UB_UFS_UNKNOWN)what="host key: USB save may not have completed";
  else if(pj.decision==2)what="damaged key kept aside; new key in RAM only";
  else what="host key in RAM only: saving sub/ssh_hostkey failed";
  ub_log(ID,UB_ALWAYS,"host key: %s (%s)",what,ub_store_reason_name(r->reason));
  if(state==S_RUNNING||state==S_LAUNCH)ub_sys_action_note(UB_SYS_A_SSH_START,"%s; %s",last_note,what);
 }
}
#endif
