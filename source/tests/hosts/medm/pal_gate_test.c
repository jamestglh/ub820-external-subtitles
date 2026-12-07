/* apl_medm's PAL admission on the host (hosts/medm/pal_gate.c) with a fake getter and real
 * launch.cfg files:
 *   G1 a unit that admits PAL: stock answer; G2 refused and no record / an invalid one / no flag:
 *      refused; G3 the record with DVD_PAL: admitted; G4 errno kept; G5 DVD_PAL without the apl_meda_dvdv
 *      plan bit: refused */
#define _GNU_SOURCE
#include "hosts/medm/pal_gate.c"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static int failures;
#define CHECK(c) do{if(!(c)){printf("FAIL pal_gate_test:%d: %s\n",__LINE__,#c);failures++;}}while(0)
/* ---- apl_medm's getter ---- */
static int getter_answer,getter_calls;
static int fake_getter(void){getter_calls++;return getter_answer;}
static void record(uint32_t flags,int version,int extra){
 struct ub_bd_launch_config c;int fd;ub_bd_launch_make(&c,0,UB_PREMAIN_DVDV,flags);c.version=(uint32_t)version;
 fd=open(UB_BD_LAUNCH_CONFIG,O_WRONLY|O_CREAT|O_TRUNC,0600);CHECK(fd>=0);
 if(fd>=0){CHECK(write(fd,&c,sizeof c)==(ssize_t)sizeof c);if(extra)CHECK(write(fd,"x",1)==1);close(fd);}
}

int main(void){
 /* G1-G4 */
 ub_original_pal_refused=fake_getter;mkdir(UB_BD_RAM_DIR,0700);unlink(UB_BD_LAUNCH_CONFIG);
 getter_answer=0;record(UB_BD_LAUNCH_DVD_PAL,3,0);unlink(UB_BD_LAUNCH_CONFIG);CHECK(ub_hook_pal_refused()==0&&getter_calls==1);       /* G1 */
 getter_answer=-1;CHECK(ub_hook_pal_refused()==-1);                                                                                   /* G2 none */
 record(0,3,0);CHECK(ub_hook_pal_refused()==-1);record(UB_BD_LAUNCH_EV_DEBUG,3,0);CHECK(ub_hook_pal_refused()==-1);
 record(UB_BD_LAUNCH_DVD_PAL,2,0);CHECK(ub_hook_pal_refused()==-1);record(UB_BD_LAUNCH_DVD_PAL,3,1);CHECK(ub_hook_pal_refused()==-1);
 record(UB_BD_LAUNCH_DVD_PAL|8,3,0);CHECK(ub_hook_pal_refused()==-1);
 unlink(UB_BD_LAUNCH_CONFIG);CHECK(!mkfifo(UB_BD_LAUNCH_CONFIG,0600));CHECK(ub_hook_pal_refused()==-1);unlink(UB_BD_LAUNCH_CONFIG);
 record(UB_BD_LAUNCH_DVD_PAL,3,0);CHECK(ub_hook_pal_refused()==0);record(UB_BD_LAUNCH_DVD_PAL|UB_BD_LAUNCH_EV_DEBUG,3,0);CHECK(ub_hook_pal_refused()==0);   /* G3 */
 /* G5: DVD_PAL without the apl_meda_dvdv plan bit (a record no engage writes): refused */
 {struct ub_bd_launch_config c;int fd;uint32_t programs[]={0,UB_PREMAIN_BDV,UB_PREMAIN_BDV|UB_PREMAIN_BDPLAY|UB_PREMAIN_SETTING};
  for(unsigned i=0;i<3;i++){ub_bd_launch_make(&c,0,programs[i],UB_BD_LAUNCH_DVD_PAL);fd=open(UB_BD_LAUNCH_CONFIG,O_WRONLY|O_CREAT|O_TRUNC,0600);
   CHECK(fd>=0&&write(fd,&c,sizeof c)==(ssize_t)sizeof c);if(fd>=0)close(fd);CHECK(ub_hook_pal_refused()==-1);}
  record(UB_BD_LAUNCH_DVD_PAL,3,0);}
 getter_answer=0;getter_calls=0;CHECK(ub_hook_pal_refused()==0&&getter_calls==1);
 getter_answer=-1;errno=EDOM;CHECK(ub_hook_pal_refused()==0&&errno==EDOM);unlink(UB_BD_LAUNCH_CONFIG);errno=EDOM;CHECK(ub_hook_pal_refused()==-1&&errno==EDOM);   /* G4 */

 if(failures){printf("pal_gate_test FAILED: %d\n",failures);return 1;}
 printf("pal_gate_test passed: apl_medm admits a refused PAL disc only with launch.cfg DVD_PAL (exactly one valid record), a unit that admits PAL keeps its answer, errno kept\n");
 return 0;
}
