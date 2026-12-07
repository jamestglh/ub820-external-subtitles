/* Is this unit NTSC-only, as apl_medm sees it? /sbin/init gives every
 * process ENABLE_PAL from the area code (EEPROM 0x1b bit 7: 'Y' at 0x80 and
 * above, 'N' below; 1.82 0x11da4, 1.85 0x11dcc). apl_medm refuses PAL discs
 * when its own value starts with 'N' (0x4067c), and apl_meda_dvdv
 * inherits apl_medm's environment through the launcher. So the answer is in
 * apl_medm's start environment (/proc/<pid>/environ: NUL-separated). */
#ifndef UB_DVD_PAL_ENV_H
#define UB_DVD_PAL_ENV_H
#include <stddef.h>
#include <string.h>
/* 1 ENABLE_PAL starts with 'N' (NTSC-only), 0 it is there and does not (the
 * unit admits PAL itself), -1 not there in full (missing, or cut off by the
 * buffer: never guessed). */
static inline int ub_pal_env_ntsc_only(const char *env,size_t size){
 size_t at=0;
 while(at<size){
  const char *entry=env+at,*end=memchr(entry,0,size-at);
  if(!end)return -1;   /* the last entry runs past what was read */
  if((size_t)(end-entry)>=11&&!memcmp(entry,"ENABLE_PAL=",11))return entry[11]=='N';
  at=(size_t)(end-env)+1;
 }
 return -1;
}
#endif
