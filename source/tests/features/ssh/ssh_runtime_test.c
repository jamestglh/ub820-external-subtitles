/* Actual RAM preparation and atomic publication, with host-only asset stubs. */
#define _GNU_SOURCE
#include <errno.h>
#include <stdarg.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "platform/supervisor/ub.h"
#ifndef UB_SSH_DIR
#define UB_SSH_DIR "/tmp/ub820-ssh-runtime-test"
#endif
#define UB_SSH_KEYGEN_BIN UB_SSH_DIR "/keygen-fixture"
#define UB_TOOLS_H
#include "tests/platform/supervisor/engage_fakes.h"
const unsigned char ub_tool_busybox[]="#!/bin/sh\ntest \"$1\" = --install && test \"$2\" = -s || exit 8\nln -sf busybox \"$3/uname\"\n";
const size_t ub_tool_busybox_size=sizeof ub_tool_busybox-1;
const unsigned char ub_tool_sftp_server[]="sftp fixture\n";
const size_t ub_tool_sftp_server_size=sizeof ub_tool_sftp_server-1;
const unsigned char ub_tool_scp[]="scp fixture\n";
const size_t ub_tool_scp_size=sizeof ub_tool_scp-1;
const unsigned char ub_tool_dbclient[]="ssh fixture\n";
const size_t ub_tool_dbclient_size=sizeof ub_tool_dbclient-1;
const unsigned char ub_tool_dropbear[]="unused server fixture\n";
const size_t ub_tool_dropbear_size=sizeof ub_tool_dropbear-1;
const unsigned char ub_tool_dropbearkey[]="unused key generator fixture\n";
const size_t ub_tool_dropbearkey_size=sizeof ub_tool_dropbearkey-1;
static int publication_failure;
static ssize_t runtime_write(int fd,const void *data,size_t n){
 if(publication_failure==2){publication_failure=1;return write(fd,data,n>4?4:n);}
 if(publication_failure==1){publication_failure=0;errno=ENOSPC;return -1;}
 return write(fd,data,n);
}
#define write runtime_write
#include "features/ssh/module.c"
#undef write
static int failures;
#define CHECK(c) do{if(!(c)){printf("FAIL %s:%d: %s\n",__FILE__,__LINE__,#c);failures++;}}while(0)
static void put(const char *path,const char *text){int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0600);CHECK(fd>=0);if(fd<0)return;CHECK(write(fd,text,strlen(text))==(ssize_t)strlen(text));CHECK(!close(fd));}
static size_t read_text(const char *path,char *text,size_t cap){int fd=open(path,O_RDONLY);ssize_t n=fd>=0?read(fd,text,cap-1):0;if(fd>=0)close(fd);if(n<0)n=0;text[n]=0;return (size_t)n;}
static void expect_mode(const char *path,mode_t mode){struct stat st={0};CHECK(!stat(path,&st));CHECK((st.st_mode&0777)==mode);}
/* The runtime as the lifecycle makes it (PREPARE): the files, the installer child (waited for here,
 * in the test only), then the links and the profile. 0 done. */
static int prepare_runtime(char *err,size_t cap){
 pid_t pid;int status;
 if(runtime_files(err,cap))return -1;
 if((pid=runtime_installer())<0)return -1;
 while(waitpid(pid,&status,0)<0)if(errno!=EINTR)return -1;
 if(!WIFEXITED(status)||WEXITSTATUS(status))return -1;
 return runtime_finish(err,cap);
}
static void test_runtime(void){
 char err[200],text[256],target[80];ssize_t n;
 unlink(DIR "/profile");CHECK(!prepare_runtime(err,sizeof err));
 expect_mode(DIR,0700);expect_mode(BIN_DIR,0700);expect_mode(HOME_DIR,0700);expect_mode(HOME_DIR "/.ssh",0700);
 expect_mode(BUSYBOX_BIN,0700);expect_mode(SFTP_BIN,0700);expect_mode(SCP_BIN,0700);expect_mode(SSH_CLIENT_BIN,0700);
 n=readlink(SSH_SHELL,target,sizeof target-1);CHECK(n>0);if(n>0){target[n]=0;CHECK(!strcmp(target,"busybox"));}
 CHECK(!access(BIN_DIR "/uname",F_OK));
 put(DIR "/profile","# retained custom global RAM profile\n");put(HOME_DIR "/.profile","# retained user profile\n");
 CHECK(!prepare_runtime(err,sizeof err));
 read_text(DIR "/profile",text,sizeof text);CHECK(strstr(text,"retained custom global RAM profile"));
 read_text(HOME_DIR "/.profile",text,sizeof text);CHECK(strstr(text,"retained user profile"));
 CHECK(!runtime_directory(DIR "/outside"));unlink(DIR "/bad-directory");
 CHECK(!symlink("outside",DIR "/bad-directory"));CHECK(runtime_directory(DIR "/bad-directory")<0);unlink(DIR "/bad-directory");
 unlink(DIR "/profile");CHECK(!mkfifo(DIR "/profile",0600));CHECK(runtime_profile()<0);
 unlink(DIR "/profile");CHECK(!runtime_profile());
}
static void test_atomic_blob(void){
 static const char path[]=DIR "/atomic-blob";
 static const unsigned char old[]="old complete blob",newer[]="new complete replacement";
 char text[80];int fd;
 CHECK(!write_blob(path,old,sizeof old,0700));fd=open(path,O_RDONLY);CHECK(fd>=0);
 publication_failure=2;CHECK(write_blob(path,newer,sizeof newer,0700)<0);
 read_text(path,text,sizeof text);CHECK(!strcmp(text,(const char *)old));CHECK(access(DIR "/atomic-blob.new",F_OK));
 CHECK(!write_blob(path,newer,sizeof newer,0700));expect_mode(path,0700);
 read_text(path,text,sizeof text);CHECK(!strcmp(text,(const char *)newer));
 memset(text,0,sizeof text);CHECK(read(fd,text,sizeof old)==sizeof old);CHECK(!strcmp(text,(const char *)old));close(fd);
}
static char last_log[512];
void ub_log(const char *module,int level,const char *format,...){
 va_list args;(void)module;(void)level;
 va_start(args,format);vsnprintf(last_log,sizeof last_log,format,args);va_end(args);
}
static void put_bytes(const char *path,const unsigned char *data,size_t n){
 int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0600);CHECK(fd>=0);if(fd<0)return;
 CHECK(write(fd,data,n)==(ssize_t)n);CHECK(!close(fd));
}
static size_t read_bytes(const char *path,unsigned char *data,size_t cap){
 int fd=open(path,O_RDONLY);ssize_t n=fd>=0?read(fd,data,cap):-1;if(fd>=0)close(fd);return n>0?(size_t)n:0;
}
static int holds(const char *path,const unsigned char *key){
 unsigned char b[HOSTKEY_BYTES+8];return read_bytes(path,b,sizeof b)==HOSTKEY_BYTES&&!memcmp(b,key,HOSTKEY_BYTES);
}
/* A Dropbear ed25519 key file made from a seed pattern. */
static void make_key(unsigned char k[HOSTKEY_BYTES],unsigned seed){
 static const unsigned char head[19]={0,0,0,11,'s','s','h','-','e','d','2','5','5','1','9',0,0,0,64};
 memcpy(k,head,sizeof head);
 for(unsigned i=0;i<32;i++)k[19+i]=(unsigned char)(seed*37+i*11+1);
 ub_ed25519_public(k+19,k+51);
}
static void hex(unsigned char *out,const char *text){for(unsigned i=0;text[2*i];i++){unsigned v;sscanf(text+2*i,"%2x",&v);out[i]=(unsigned char)v;}}
static void test_hostkey_check(void){
 /* RFC 8032 section 7.1 tests 1-3: secret key -> public key. */
 static const char *const vectors[][2]={
  {"9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60","d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a"},
  {"4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb","3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c"},
  {"c5aa8df43f9f837bedb7442f31dcb7b166d38535076f094b85ce3a2e0b4458f7","fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025"}};
 unsigned char seed[32],want[32],got[32],k[HOSTKEY_BYTES+1],pub[32];char fp[HOSTKEY_FP];
 for(unsigned i=0;i<3;i++){hex(seed,vectors[i][0]);hex(want,vectors[i][1]);ub_ed25519_public(seed,got);CHECK(!memcmp(got,want,32));}
 /* Python: base64(sha256(blob of test 1's public key)), padding removed. */
 hex(want,vectors[0][1]);hostkey_fingerprint(want,fp);
 CHECK(!strcmp(fp,"SHA256:bbXpuKG6zhzdmnxq256TlqzFBzRl2f6OOg722cYNbU8"));CHECK(strlen(fp)==HOSTKEY_FP-1);
 make_key(k,3);CHECK(!hostkey_check(k,HOSTKEY_BYTES,pub));CHECK(!memcmp(pub,k+51,32));
 CHECK(hostkey_check(k,HOSTKEY_BYTES-1,pub));CHECK(hostkey_check(k,HOSTKEY_BYTES+1,pub));CHECK(hostkey_check(k,0,pub));
 k[4]='S';CHECK(hostkey_check(k,HOSTKEY_BYTES,pub));k[4]='s';
 k[18]=65;CHECK(hostkey_check(k,HOSTKEY_BYTES,pub));k[18]=64;
 k[19]^=1;CHECK(hostkey_check(k,HOSTKEY_BYTES,pub));k[19]^=1;   /* private half */
 k[82]^=0x80;CHECK(hostkey_check(k,HOSTKEY_BYTES,pub));k[82]^=0x80; /* public half */
 CHECK(!hostkey_check(k,HOSTKEY_BYTES,pub));
}
#ifdef UB_TEST_DROPBEARKEY
/* The real ARM dropbearkey (qemu-arm): its keys pass the check, its own
 * fingerprint matches ours. */
static void test_real_dropbearkey(void){
 unsigned char k[HOSTKEY_BYTES+8],pub[32];char line[512],fp[HOSTKEY_FP];int found=0;FILE *p;size_t n;
 unlink(DIR "/real-key");
 CHECK(!system("qemu-arm '" UB_TEST_DROPBEARKEY "' -t ed25519 -f '" DIR "/real-key' >/dev/null 2>&1"));
 n=read_bytes(DIR "/real-key",k,sizeof k);CHECK(n==HOSTKEY_BYTES);CHECK(!hostkey_check(k,n,pub));
 hostkey_fingerprint(pub,fp);
 p=popen("qemu-arm '" UB_TEST_DROPBEARKEY "' -y -f '" DIR "/real-key' 2>&1","r");CHECK(p!=0);
 while(p&&fgets(line,sizeof line,p))if(!strncmp(line,"Fingerprint: ",13)){line[strcspn(line,"\r\n")]=0;CHECK(!strcmp(line+13,fp));found=1;}
 if(p)CHECK(!pclose(p));
 CHECK(found);unlink(DIR "/real-key");
}
#endif
int main(void){
 /* Fail a blocking-open regression instead of hanging the test runner. */
 alarm(60);umask(000);test_runtime();test_atomic_blob();test_hostkey_check();
#ifdef UB_TEST_DROPBEARKEY
 test_real_dropbearkey();
#else
 puts("ssh_runtime_test: real dropbearkey cross-check skipped (UB_TEST_DROPBEARKEY not set)");
#endif
 alarm(0);
 printf("ssh_runtime_test %s (%d failures): private directories; retained profiles; atomic blobs; ed25519 check (RFC 8032) and fingerprint"
#ifdef UB_TEST_DROPBEARKEY
        ", real dropbearkey keys and fingerprint"
#endif
        "\n",failures?"FAILED":"passed",failures);
 return failures!=0;
}
