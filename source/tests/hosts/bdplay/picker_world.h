/* Test helper for every test that includes hosts/bdplay/backend.c: the attachment its listing requests
 * check: a sysfs root with exactly one sd disk (ub_picker_root), the
 * store's lock file (UB_UFS_LOCK_PATH, in the job's private /tmp) and the vendor's mount (the fake
 * UFS_GetMediaInfo answers picker_media_rc: 0 mounted, else not). Include after backend.c; call
 * picker_world() before the first listing. */
#ifndef UB_TEST_PICKER_WORLD_H
#define UB_TEST_PICKER_WORLD_H
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static int picker_media_rc;
static unsigned picker_media_calls;
int UFS_GetMediaInfo(const char *path,void *out){(void)path;(void)out;__atomic_add_fetch(&picker_media_calls,1,__ATOMIC_RELAXED);return picker_media_rc;}
static char picker_root[64];
/* the one disk sda of host host_no (a re-plug gives another host number) */
static void picker_disk(unsigned host_no){
 char p[160],l[64];
 snprintf(p,sizeof p,"%s/sys/block/sda/device",picker_root);unlink(p);
 snprintf(l,sizeof l,"../../../%u:0:0:0",host_no);
 if(symlink(l,p))perror("picker_disk");
}
static void picker_world(void){
 char p[160];FILE *f;int fd;
 snprintf(picker_root,sizeof picker_root,"/tmp/ub820-picker-XXXXXX");
 if(!mkdtemp(picker_root)){perror("picker_world");return;}
 snprintf(p,sizeof p,"%s/sys",picker_root);mkdir(p,0755);
 snprintf(p,sizeof p,"%s/sys/block",picker_root);mkdir(p,0755);
 snprintf(p,sizeof p,"%s/sys/block/sda",picker_root);mkdir(p,0755);
 snprintf(p,sizeof p,"%s/sys/block/sda/size",picker_root);
 f=fopen(p,"w");if(f){fputs("15633408\n",f);fclose(f);}
 picker_disk(0);
 mkdir("/tmp/.ub820",0700);mkdir("/tmp/.ub820/store",0700);
 fd=open(UB_UFS_LOCK_PATH,O_RDWR|O_CREAT,0600);if(fd>=0)close(fd);
 ub_picker_root=picker_root;picker_media_rc=0;
}
#endif
