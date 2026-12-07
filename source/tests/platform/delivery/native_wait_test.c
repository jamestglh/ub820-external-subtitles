#define _GNU_SOURCE
#define UB_NATIVE_WAIT_DIR "/tmp/ub820-native-wait-test"
static char native_test_library[1024];
#define UB_NATIVE_WAIT_LIBRARY native_test_library
#include "platform/delivery/native_wait.h"
#include <assert.h>
#include <sys/stat.h>
#include <sys/wait.h>
static void put(const char *path,const char *value){int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0600);assert(fd>=0);size_t n=strlen(value);assert(write(fd,value,n)==(ssize_t)n);assert(!close(fd));}
int main(int argc,char **argv){
 char stat[4096],path[160],line[128];unsigned long long born;int pid=(int)getpid();ssize_t n;
 assert(ub_native_wait_read("/proc/self/stat",stat,sizeof stat)>0);
 born=ub_native_wait_birth(stat);assert(born);
 assert(!ub_native_wait_birth("truncated"));
 assert(ub_native_wait_process("apl_bdv")&&ub_native_wait_process("apl_setting")&&ub_native_wait_process("apl_meda_bdplay")&&ub_native_wait_process("apl_meda_dvdv (deleted)"));
 assert(!ub_native_wait_process("apl_medm")&&!ub_native_wait_process("apl_setting_other"));
 const char *prefix="1 (a name ) with parens) S 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 ";
 snprintf(stat,sizeof stat,"%s42 0",prefix);assert(ub_native_wait_birth(stat)==42);
 snprintf(stat,sizeof stat,"%s-1 0",prefix);assert(!ub_native_wait_birth(stat));
 snprintf(stat,sizeof stat,"%s18446744073709551616 0",prefix);assert(!ub_native_wait_birth(stat));
 snprintf(stat,sizeof stat,"%s42garbage 0",prefix);assert(!ub_native_wait_birth(stat));
 (void)argc;(void)argv;(void)path;(void)line;(void)pid;(void)n;(void)put;(void)native_test_library;
 puts("native_wait_test passed: Class A names, process birth parsing (the EVW2 readiness receipt is gone)");return 0;
}
