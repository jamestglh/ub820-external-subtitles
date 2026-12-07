/* PAL DVD-Video on an NTSC-only unit: the decisions of the translation in
 * apl_meda_dvdv (pal_moc.c), pure, so the host tests drive them directly.
 *
 * Stock 1.82 and 1.85 (same code and addresses in both): libnavi_api.so asks
 * mocserver for the disc's TV system with one monitor attribute,
 * MOC_NaviDisplayContents (0x1b): 0 FORCE_NTSC, 1 FORCE_PAL, 2 FORCE_OFF.
 * PSDEC_MOC_Moni_Tv_System (0x2a36f998) queues it, PSDEC_MOC_SendMoniAttr
 * (0x2a36f698) sends the queue ({id, value} u16 pairs, at most 0x20).
 * mocserver MOC_DetectUpdates_FromMonAttr (0x2b7b4, case 0x1b) on a unit
 * that booted with ENABLE_PAL=N turns 1 into FORCE_NTSC and stays at 60 Hz;
 * it takes 2 from any client. With 0x1b >= 2, the stream attribute
 * MOC_PlayOutputTVSystem (0x54) = 1 starts "NTSC->PAL" (MOC_SetPlayContents,
 * 0x34448, no ENABLE_PAL test), and MOC_LibExe_PreClock (0x54d2c)
 * keeps a DVD stream's 576i/50 (stream kinds 0xc, 0xe, 0xf, 0x15 take its
 * default branch). Stock apl_bdv uses exactly this pair for 25p/50p Blu-ray
 * on NTSC-only units (0x12814c: 0x1b = 2, then 0x54 = 1). mocserver's
 * own FORCE_NTSC (0x1b = 0) switches the clock back ("PAL->NTSC start.").
 *
 * So: a FORCE_PAL in the queue goes out as FORCE_OFF, and once that send
 * succeeded the stream reports PAL; an NTSC request goes out untouched. */
#ifndef UB_DVD_PAL_MOC_H
#define UB_DVD_PAL_MOC_H
#include <stdint.h>

#define UB_PAL_MOC_NAVI_DISPLAY 0x1bu   /* monitor attribute MOC_NaviDisplayContents */
#define UB_PAL_MOC_PLAY_OUTPUT 0x54u    /* stream attribute MOC_PlayOutputTVSystem */
#define UB_PAL_MOC_QUEUE_MAX 32         /* SendMoniAttr clears a longer queue unsent */
struct ub_pal_moc_pair { uint16_t id,value; };
_Static_assert(sizeof(struct ub_pal_moc_pair)==4,"the library's {id, value} u16 pair");

/* What the queue asks of mocserver's TV system (its last 0x1b entry). */
enum { UB_PAL_MOC_NONE, UB_PAL_MOC_NTSC, UB_PAL_MOC_PAL };

/* Before the library sends the queue: every FORCE_PAL becomes FORCE_OFF in
 * place. Returns what the last 0x1b entry asks: PAL for a rewritten 1, NTSC
 * for 0, NONE for no entry, any other value (left as it is) or a count the
 * library itself refuses. */
static inline int ub_pal_moc_rewrite(struct ub_pal_moc_pair *queue,int count){
 int asks=UB_PAL_MOC_NONE;
 if(count<1||count>UB_PAL_MOC_QUEUE_MAX)return asks;
 for(int i=0;i<count;i++){
  if(queue[i].id!=UB_PAL_MOC_NAVI_DISPLAY)continue;
  if(queue[i].value==1){queue[i].value=2;asks=UB_PAL_MOC_PAL;}
  else asks=queue[i].value==0?UB_PAL_MOC_NTSC:UB_PAL_MOC_NONE;
 }
 return asks;
}
/* The stream PSDEC_MOC_Set_AVDEV (0x2a36e364) bound: DVD-ROM 0xc, DVD-R 0xe,
 * 0xf, +VR 0x15; 0 before it ran. */
static inline int ub_pal_moc_stream(unsigned kind){return kind==0xcu||kind==0xeu||kind==0xfu||kind==0x15u;}
/* The decoder number as the function at 0x2a349d04 accepts it (0, 1, 2). */
static inline int ub_pal_moc_decoder(int decoder){return decoder>=0&&decoder<=2;}
/* After the library's send returned rc (0 sent): report PlayOutputTVSystem
 * PAL for that stream? Only for a PAL request that went out, on a bound
 * stream: without the stream the clock stays as it is and the library asks
 * again (dcs_dd_change_NPAL re-sends while MOC_CheckClock_PAL is not 1). */
static inline int ub_pal_moc_report(int asks,int rc,unsigned kind,int decoder){
 return asks==UB_PAL_MOC_PAL&&!rc&&ub_pal_moc_stream(kind)&&ub_pal_moc_decoder(decoder);
}

/* The process's one state: did it ask mocserver for FORCE_OFF on behalf of a
 * PAL request since the last NTSC request or close? DVD_Player_Close then
 * asks for FORCE_NTSC: with FORCE_OFF left behind, mocserver keeps the clock
 * it is at (MOC_FrameRateCheck 0x62ba8 under FORCE_OFF follows the
 * current clock while no switch is pending), 50 Hz for the menus after. */
struct ub_pal_moc_state { int pal; };
/* before the send: set for a PAL request (a close racing the send still
 * restores); after a successful NTSC send: cleared */
static inline void ub_pal_moc_before(struct ub_pal_moc_state *s,int asks){if(asks==UB_PAL_MOC_PAL)__atomic_store_n(&s->pal,1,__ATOMIC_SEQ_CST);}
static inline void ub_pal_moc_after(struct ub_pal_moc_state *s,int asks,int rc){if(asks==UB_PAL_MOC_NTSC&&!rc)__atomic_store_n(&s->pal,0,__ATOMIC_SEQ_CST);}
/* at DVD_Player_Close: 1 when FORCE_NTSC must be sent now (taken once) */
static inline int ub_pal_moc_close(struct ub_pal_moc_state *s){return __atomic_exchange_n(&s->pal,0,__ATOMIC_SEQ_CST);}
#endif
