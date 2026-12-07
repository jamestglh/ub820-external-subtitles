/* apl_meda_dvdv, inside libnavi_api.so (prelinked at 0x2a340000; 1.82 and
 * 1.85 have the same code, data and addresses, only .dynamic differs): the
 * PAL request translation of pal_moc.h. Installed before main by the
 * pre-main loader, never by ptrace, and only in a child whose launcher also
 * gave it ENABLE_PAL=Y (launch.cfg DVD_PAL, requested by this unit's plan).
 *
 * Execution: PSDEC_MOC_SendMoniAttr runs on the library's decoder sequencer
 * thread (dcs_startup 0x2a34a20c, dcs_dd_change_NPAL 0x2a34baf4, both
 * right after PSDEC_MOC_Moni_Tv_System); DVD_Player_Close runs on the
 * application's event thread at PlayStop (apl_meda_dvdv 0x239c0). Both
 * hooks call the original first or around it, return its result unchanged
 * and leave errno as the original left it. The extra requests go straight
 * to libmoc (synchronous RPC, RPC_API_call) with their own one-pair arrays:
 * the library's queues are never touched outside its own send, and the
 * MODEL_AREA_REAL="P" speech pause of SendMoniAttr does not apply to 0x1b
 * or 0x54 (it covers 0xb..0x15 and 0xd4). */
#include "hosts/dvdv/pal_moc.h"
#include "platform/log/log.h"
#include <errno.h>
#include <stdint.h>

/* bindings: libnavi_api.so data, the same address in 1.82 and 1.85 */
uintptr_t ub_navi_moni_queue;   /* 0x2a3b01ac: the monitor attribute queue, u16 pairs */
uintptr_t ub_navi_moni_count;   /* 0x2a3a9abe: its length, s16 */
uintptr_t ub_navi_stream_kind;  /* 0x2a3b0230: the bound stream kind, u8 (SendStrAttr ldrb) */
uintptr_t ub_navi_decoder;      /* 0x2a3ab661: the decoder number, s8 (SendStrAttr ldrsb) */
int (*ub_original_send_moni_attr)(void);
int (*ub_original_player_close)(void);
/* libmoc.so, as libnavi_api.so calls them (its PLT 0x2a345344, 0x2a3451c8) */
extern int _MOC_SetMonitorAttributes(const struct ub_pal_moc_pair *attrs,int count,const char *func,const char *file,int line);
extern int _MOC_ReportStreamAttributes(int decoder,int kind,const struct ub_pal_moc_pair *attrs,int count,const char *func,const char *file,int line);

static struct ub_pal_moc_state pal;   /* this process's one state (pal_moc.h) */

int ub_hook_send_moni_attr(void){
 struct ub_pal_moc_pair *queue=(struct ub_pal_moc_pair *)ub_navi_moni_queue;
 int asks=ub_pal_moc_rewrite(queue,*(volatile int16_t *)ub_navi_moni_count),rc,saved;
 ub_pal_moc_before(&pal,asks);
 rc=ub_original_send_moni_attr();saved=errno;
 ub_pal_moc_after(&pal,asks,rc);
 if(asks==UB_PAL_MOC_PAL){
  unsigned kind=*(volatile uint8_t *)ub_navi_stream_kind;int decoder=*(volatile int8_t *)ub_navi_decoder;
  if(ub_pal_moc_report(asks,rc,kind,decoder)){
   static const struct ub_pal_moc_pair want={UB_PAL_MOC_PLAY_OUTPUT,1};
   int r=_MOC_ReportStreamAttributes(decoder,(int)kind,&want,1,"ub_dvd_pal","pal_moc.c",__LINE__);
   ub_log_line("dvd_pal","FORCE_PAL sent as FORCE_OFF; PlayOutputTVSystem PAL for decoder %d stream 0x%x: rc 0x%x",decoder,kind,(unsigned)r);
  }else ub_log_line("dvd_pal","FORCE_PAL sent as FORCE_OFF (rc 0x%x); no PAL stream request yet (stream 0x%x, decoder %d)",(unsigned)rc,kind,decoder);
 }
 errno=saved;return rc;
}

int ub_hook_player_close(void){
 int rc=ub_original_player_close(),saved=errno;
 if(ub_pal_moc_close(&pal)){
  static const struct ub_pal_moc_pair ntsc={UB_PAL_MOC_NAVI_DISPLAY,0};
  int r=_MOC_SetMonitorAttributes(&ntsc,1,"ub_dvd_pal","pal_moc.c",__LINE__);
  ub_log_line("dvd_pal","player closed after PAL: FORCE_NTSC sent: rc 0x%x",(unsigned)r);
 }
 errno=saved;return rc;
}
