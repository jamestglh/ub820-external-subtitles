/* apl_medm: its one PAL admission. Stock 1.82 and 1.85 (same bytes and
 * addresses): 0x4067c clears bit 0x400 of the model mask at 0xc7cc0
 * when ENABLE_PAL starts with 'N'; 0x40de0 (20 bytes) returns -1 then,
 * else 0, and is the only reader of that bit; its only caller is ActChk_Play
 * (0x37c14 @0x38202), which for a play action (0x6f) on a disc whose
 * LD info TV system is 2 refuses with code 7 (0xcbb98) before
 * apl_meda_dvdv is started.
 *
 * With Helper: the answer stays stock unless launch.cfg carries DVD_PAL, which
 * engage writes only beside an apl_meda_dvdv plan whose unit makes that
 * child's PAL requests fit this unit (bd_launch.h); then a refused PAL disc is
 * admitted, so the child that plays it runs with ENABLE_PAL=Y and the
 * translation. A unit that admits PAL itself is never changed. Runs on
 * ActChk_Play's thread: one bounded read of the RAM record, no lock, errno
 * kept (bd_launch.h ub_bd_launch_read). */
#include "platform/delivery/bd_launch.h"
#include "platform/log/log.h"

int (*ub_original_pal_refused)(void);

int ub_hook_pal_refused(void){
 struct ub_bd_launch_config c;int refused=ub_original_pal_refused(),saved;
 /* the flag only beside apl_meda_dvdv's plan, as engage writes it (bd_launch.h) */
 if(!refused||ub_bd_launch_read(&c)||!(c.flags&UB_BD_LAUNCH_DVD_PAL)||!(c.programs&UB_PREMAIN_DVDV))return refused;
 saved=errno;ub_log_line("dvd_pal","apl_medm: PAL disc admitted (launch.cfg DVD_PAL)");errno=saved;
 return 0;
}
