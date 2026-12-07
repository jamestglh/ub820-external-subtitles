/* The launcher's configuration (launch.c in apl_medm and apl_mgr): which
 * children get the pre-main loader (platform/delivery/loader/premain.c), and
 * the flags the launchers apply to them (the native_events module's own and
 * those the published plans request). Their launch plans live next to
 * it (platform/delivery/premain.h). One record, one grammar: engage writes it
 * with ub_bd_launch_make (platform/delivery/module.c, atomically by rename)
 * and every reader in a player process takes it through ub_bd_launch_read,
 * only when ub_bd_launch_valid accepts it; any other file (an older version
 * included) starts the child stock. */
#ifndef UB_BD_LAUNCH_H
#define UB_BD_LAUNCH_H
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <unistd.h>
#include "premain.h"
#ifndef UB_BD_RAM_DIR
#define UB_BD_RAM_DIR UB_PREMAIN_DIR
#endif
#define UB_BD_PRELOAD UB_BD_RAM_DIR "/libub_premain.so"
#define UB_BD_LAUNCH_CONFIG UB_BD_RAM_DIR "/launch.cfg"
#define UB_BD_LAUNCH_MAGIC 0x33445242u /* "BRD3" */
#define UB_BD_LAUNCH_VERSION 3u
/* flags: EV_DEBUG=1 in the child's environment (the stock event library's
 * error details). Set only by a diagnostic build's
 * engage ctl mutation (SYS_DIAG_NATIVE_EV); a public build writes 0. */
#define UB_BD_LAUNCH_EV_DEBUG 1u
/* ENABLE_PAL=Y in apl_meda_dvdv's environment: the child then runs as on a
 * PAL-capable unit. Set only when the published apl_meda_dvdv plan carries
 * the unit that asked for it (a plan's launch request, plan_build.h): that
 * unit makes the child's PAL requests ones the boot-time output path of an
 * NTSC-only unit accepts. apl_medm's PAL admission reads it as well. */
#define UB_BD_LAUNCH_DVD_PAL 2u
#define UB_BD_LAUNCH_FLAGS (UB_BD_LAUNCH_EV_DEBUG|UB_BD_LAUNCH_DVD_PAL)   /* every flag a reader knows */
/* policy: the BD region choice it was published with (diagnostics; the
 * region itself is in apl_bdv's plan); programs: UB_PREMAIN_* bits. */
struct ub_bd_launch_config { uint32_t magic,version; int32_t policy; uint32_t programs,flags; };
_Static_assert(sizeof(struct ub_bd_launch_config)==20,"launch.cfg v3 is 20 bytes");
static int ub_bd_valid_policy(int p){return p==-1||p==0||p==1||p==2||p==4||p==7;}
static inline void ub_bd_launch_make(struct ub_bd_launch_config *c,int32_t policy,uint32_t programs,uint32_t flags){
 c->magic=UB_BD_LAUNCH_MAGIC;c->version=UB_BD_LAUNCH_VERSION;c->policy=policy;c->programs=programs;c->flags=flags;
}
/* 1 for exactly a version 3 record: magic, version, a known policy, known
 * program bits and known flags; 0 for anything else. */
static inline int ub_bd_launch_valid(const struct ub_bd_launch_config *c){
 return c->magic==UB_BD_LAUNCH_MAGIC&&c->version==UB_BD_LAUNCH_VERSION&&ub_bd_valid_policy(c->policy)&&
        !(c->programs&~15u)&&!(c->flags&~UB_BD_LAUNCH_FLAGS);
}
/* The record on disk, for a reader inside a player process (the launchers,
 * apl_medm's PAL admission): 0 when the file is exactly one valid record,
 * -1 for anything else (missing, a FIFO or link, short, longer, invalid). It
 * never blocks and leaves errno as it found it. */
static inline int ub_bd_launch_read(struct ub_bd_launch_config *c){
 unsigned char *p=(unsigned char *)c;size_t used=0;ssize_t n;char extra;int saved=errno,rc=-1;
 int fd=open(UB_BD_LAUNCH_CONFIG,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK);
 if(fd>=0){
  while(used<sizeof *c){n=read(fd,p+used,sizeof *c-used);if(n<0&&errno==EINTR)continue;if(n<=0)break;used+=(size_t)n;}
  do{n=read(fd,&extra,1);}while(n<0&&errno==EINTR);
  close(fd);
  if(used==sizeof *c&&!n&&ub_bd_launch_valid(c))rc=0;   /* exactly a version 3 record */
 }
 errno=saved;return rc;
}
#endif
