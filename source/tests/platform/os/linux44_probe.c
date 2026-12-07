/* platform/os/linux44.c under qemu-arm (run_tests.py linux44_guard): the libc calls whose
 * glibc 2.39 versions try statx, clock_gettime64 or rseq give the same results as the
 * 4.4 kernel calls themselves (platform/os/linux44.h), and the trace shows only those.
 * Linked without linux44.c, the same program is the guard's negative control. */
#define _GNU_SOURCE
#include "platform/os/linux44.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static int failures;
#define CHECK(c) do{if(!(c)){printf("FAIL %s:%d: %s\n",__FILE__,__LINE__,#c);failures++;}}while(0)

/* every field glibc's struct stat takes from the kernel's stat64 */
static void same(const struct stat *s,const struct ub_kstat64 *k){
 CHECK(s->st_dev==k->dev);CHECK(s->st_ino==k->ino);CHECK(s->st_mode==k->mode);CHECK(s->st_nlink==k->nlink);
 CHECK(s->st_uid==k->uid);CHECK(s->st_gid==k->gid);CHECK(s->st_rdev==k->rdev);CHECK(s->st_size==k->size);
 CHECK(s->st_blksize==(blksize_t)k->blksize);CHECK(s->st_blocks==(blkcnt_t)k->blocks);
 CHECK(s->st_atim.tv_sec==(int32_t)k->atime&&s->st_atim.tv_nsec==(long)k->atime_nsec);
 CHECK(s->st_mtim.tv_sec==(int32_t)k->mtime&&s->st_mtim.tv_nsec==(long)k->mtime_nsec);
 CHECK(s->st_ctim.tv_sec==(int32_t)k->ctime&&s->st_ctim.tv_nsec==(long)k->ctime_nsec);
}

int main(int argc,char **argv){
 char dir[256],file[300],link[300],line[64];struct stat s;struct ub_kstat64 k;struct timespec t;struct ub_ktime32 kt;
 int fd,d,found=0;DIR *list;struct dirent *e;FILE *f;
 if(argc<2)return 2;
 snprintf(dir,sizeof dir,"%s/linux44-%d",argv[1],(int)getpid());
 snprintf(file,sizeof file,"%s/file",dir);snprintf(link,sizeof link,"%s/link",dir);
 CHECK(!mkdir(dir,0700));
 fd=open(file,O_RDWR|O_CREAT|O_EXCL,0640);CHECK(fd>=0);CHECK(write(fd,"12345\n",6)==6);CHECK(!symlink("file",link));
 /* stat, fstat, lstat and fstatat against stat64, fstat64, lstat64 and fstatat64 */
 CHECK(!stat(file,&s));CHECK(!ub_k_stat(file,&k));same(&s,&k);
 CHECK(S_ISREG(s.st_mode)&&(s.st_mode&0777)==0640&&s.st_size==6&&s.st_nlink==1&&s.st_uid==getuid());
 CHECK(!fstat(fd,&s));CHECK(!ub_k_fstat(fd,&k));same(&s,&k);
 CHECK(!lstat(link,&s));CHECK(!ub_k_lstat(link,&k));same(&s,&k);CHECK(S_ISLNK(s.st_mode));
 d=open(dir,O_RDONLY|O_DIRECTORY);CHECK(d>=0);
 CHECK(!fstatat(d,"link",&s,AT_SYMLINK_NOFOLLOW));CHECK(S_ISLNK(s.st_mode));
 CHECK(!fstatat(d,"link",&s,0));CHECK(!ub_k_fstatat(d,"file",&k,0));same(&s,&k);
 CHECK(!fstatat(fd,"",&s,AT_EMPTY_PATH));CHECK(s.st_ino==k.ino);
 /* errors are the kernel's, with errno */
 errno=0;CHECK(stat("/nonexistent/x",&s)==-1&&errno==ENOENT);
 errno=0;CHECK(fstat(-1,&s)==-1&&errno==EBADF);
 errno=0;CHECK(fstatat(d,"file",&s,0x40000000)==-1&&errno==EINVAL);
 /* a size past 32 bits */
 CHECK(!ftruncate(fd,((off_t)1<<33)+17));CHECK(!fstat(fd,&s)&&s.st_size==((off_t)1<<33)+17);
 /* glibc's own users of fstatat: stdio's first read and opendir */
 f=fopen(file,"r");CHECK(f&&fgets(line,sizeof line,f)&&!strcmp(line,"12345\n"));if(f)fclose(f);
 list=opendir(dir);CHECK(list!=0);
 while(list&&(e=readdir(list)))if(!strcmp(e->d_name,"file"))found=1;
 if(list)closedir(list);
 CHECK(found);
 /* clock_gettime against the kernel's clock_gettime (263) on the monotonic clock: the read
  * lies between two reads of the reference taken around it, so the check holds however long
  * the process waits between them (a loaded machine, qemu with -strace). The realtime clock
  * can step, so live it is only read; its conversion is tested exactly on a fixed clock
  * (linux44_fixed_clock.c). */
 {struct ub_ktime32 k0;
  CHECK(!ub_k_clock_gettime(CLOCK_MONOTONIC,&k0));CHECK(!clock_gettime(CLOCK_MONOTONIC,&t));CHECK(!ub_k_clock_gettime(CLOCK_MONOTONIC,&kt));
  CHECK(t.tv_nsec>=0&&t.tv_nsec<1000000000);
  CHECK((k0.sec<t.tv_sec||(k0.sec==t.tv_sec&&k0.nsec<=t.tv_nsec))&&(t.tv_sec<kt.sec||(t.tv_sec==kt.sec&&t.tv_nsec<=kt.nsec)));
  CHECK(!clock_gettime(CLOCK_REALTIME,&t));CHECK(t.tv_sec>1600000000&&t.tv_nsec>=0&&t.tv_nsec<1000000000&&time(0)>1600000000);}
 errno=0;CHECK(clock_gettime((clockid_t)1000,&t)==-1&&errno==EINVAL);
 close(d);close(fd);unlink(link);unlink(file);rmdir(dir);
 /* stdout stays buffered: its first write is an fstat too */
 printf("%s (%d failures)\n",failures?"linux44_probe FAILED":"linux44_probe passed",failures);
 return failures!=0;
}
