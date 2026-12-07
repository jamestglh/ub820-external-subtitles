/* The PAL request translation in apl_meda_dvdv's libnavi_api.so on the host, with its
 * real source (hosts/dvdv/pal_moc.c) and fakes for the library's send and close and for libmoc.
 *   N1 an NTSC request goes out untouched, with no request of ours (NTSC
 *      discs unaffected); N2 a PAL request goes out as FORCE_OFF and, after
 *      that send, PlayOutputTVSystem PAL for the bound stream and decoder;
 *      N3 no bound stream / N4 a bad decoder / N5 a failed send: FORCE_OFF
 *      but no stream request; N6 FORCE_OFF from the library itself and N7 a
 *      queue the library refuses (0, >32): untouched; N8 only 0x1b changes in
 *      a mixed queue; N9 errno as the original left it
 *   C1 close after PAL: the original first, then FORCE_NTSC once; C2 close
 *      without PAL, C3 after PAL then NTSC: no request; C4 a failed send of a
 *      PAL request still restores at close */
#define _GNU_SOURCE
#include "hosts/dvdv/pal_moc.c"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static int failures;
#define CHECK(c) do{if(!(c)){printf("FAIL pal_moc_test:%d: %s\n",__LINE__,#c);failures++;}}while(0)

/* ---- libnavi_api.so as the hooks see it ---- */
static struct ub_pal_moc_pair queue[40];static int16_t queue_count;static uint8_t stream_kind;static int8_t decoder;
static int send_rc,sends,closes,seq,send_at,close_at;static struct ub_pal_moc_pair seen[40];static int seen_count;
static int fake_send(void){
 sends++;send_at=++seq;seen_count=queue_count;memcpy(seen,queue,sizeof queue);
 errno=E2BIG;queue_count=0;return send_rc;          /* the library clears its queue */
}
static int fake_close(void){closes++;close_at=++seq;errno=ENOTTY;return 7;}
/* ---- libmoc ---- */
static int monitor_calls,stream_calls,monitor_at,stream_at,moc_rc;
static struct ub_pal_moc_pair monitor_sent,stream_sent;static int stream_decoder,stream_kind_sent,monitor_count,stream_count;
int _MOC_SetMonitorAttributes(const struct ub_pal_moc_pair *a,int n,const char *f,const char *file,int line){
 (void)f;(void)file;(void)line;monitor_calls++;monitor_at=++seq;monitor_sent=a[0];monitor_count=n;errno=EIO;return moc_rc;
}
int _MOC_ReportStreamAttributes(int dec,int kind,const struct ub_pal_moc_pair *a,int n,const char *f,const char *file,int line){
 (void)f;(void)file;(void)line;stream_calls++;stream_at=++seq;stream_sent=a[0];stream_decoder=dec;stream_kind_sent=kind;stream_count=n;errno=EIO;return moc_rc;
}
static void reset(void){
 memset(queue,0,sizeof queue);queue_count=0;stream_kind=0xc;decoder=0;send_rc=0;sends=closes=seq=send_at=close_at=0;
 monitor_calls=stream_calls=monitor_at=stream_at=0;memset(&pal,0,sizeof pal);
}
static void push(uint16_t id,uint16_t value){queue[queue_count].id=id;queue[queue_count].value=value;queue_count++;}
static int value_of(const struct ub_pal_moc_pair *q,int n,uint16_t id){int v=-1;for(int i=0;i<n;i++)if(q[i].id==id)v=q[i].value;return v;}

int main(void){
 ub_navi_moni_queue=(uintptr_t)queue;ub_navi_moni_count=(uintptr_t)&queue_count;ub_navi_stream_kind=(uintptr_t)&stream_kind;ub_navi_decoder=(uintptr_t)&decoder;
 ub_original_send_moni_attr=fake_send;ub_original_player_close=fake_close;
 /* N1 */
 reset();push(0x1b,0);CHECK(ub_hook_send_moni_attr()==0&&sends==1&&seen_count==1&&value_of(seen,1,0x1b)==0&&!monitor_calls&&!stream_calls);
 CHECK(ub_hook_player_close()==7&&closes==1&&!monitor_calls&&!stream_calls);                                  /* C2 */
 /* N2 */
 reset();push(0x1b,1);CHECK(ub_hook_send_moni_attr()==0&&sends==1&&value_of(seen,1,0x1b)==2);
 CHECK(stream_calls==1&&stream_at>send_at&&stream_sent.id==0x54&&stream_sent.value==1&&stream_count==1&&stream_decoder==0&&stream_kind_sent==0xc&&!monitor_calls);
 reset();stream_kind=0x15;decoder=2;push(0x1b,1);CHECK(!ub_hook_send_moni_attr()&&stream_calls==1&&stream_decoder==2&&stream_kind_sent==0x15);
 /* C1 */
 CHECK(ub_hook_player_close()==7&&closes==1&&monitor_calls==1&&monitor_at>close_at&&monitor_sent.id==0x1b&&monitor_sent.value==0&&monitor_count==1);
 CHECK(ub_hook_player_close()==7&&closes==2&&monitor_calls==1);
 /* N3 N4 */
 reset();stream_kind=0;push(0x1b,1);CHECK(!ub_hook_send_moni_attr()&&value_of(seen,1,0x1b)==2&&!stream_calls);
 reset();stream_kind=0x11;push(0x1b,1);CHECK(!ub_hook_send_moni_attr()&&!stream_calls);
 reset();decoder=3;push(0x1b,1);CHECK(!ub_hook_send_moni_attr()&&!stream_calls);
 reset();decoder=-1;push(0x1b,1);CHECK(!ub_hook_send_moni_attr()&&!stream_calls);
 /* N5, C4 */
 reset();send_rc=0x201;push(0x1b,1);CHECK(ub_hook_send_moni_attr()==0x201&&!stream_calls);
 CHECK(ub_hook_player_close()==7&&monitor_calls==1&&monitor_sent.value==0);
 /* C3 */
 reset();push(0x1b,1);CHECK(!ub_hook_send_moni_attr()&&stream_calls==1);push(0x1b,0);CHECK(!ub_hook_send_moni_attr()&&stream_calls==1&&value_of(seen,1,0x1b)==0);
 CHECK(ub_hook_player_close()==7&&!monitor_calls);
 /* a failed NTSC send keeps the restore */
 reset();push(0x1b,1);CHECK(!ub_hook_send_moni_attr());send_rc=0x201;push(0x1b,0);CHECK(ub_hook_send_moni_attr()==0x201);CHECK(ub_hook_player_close()==7&&monitor_calls==1);
 /* N6 N7 */
 reset();push(0x1b,2);CHECK(!ub_hook_send_moni_attr()&&value_of(seen,1,0x1b)==2&&!stream_calls);CHECK(ub_hook_player_close()==7&&!monitor_calls);
 reset();queue[0].id=0x1b;queue[0].value=1;queue_count=0;CHECK(!ub_hook_send_moni_attr()&&queue[0].value==1&&!stream_calls);
 reset();for(int i=0;i<33;i++)push(0x1b,1);CHECK(!ub_hook_send_moni_attr()&&seen[0].value==1&&seen[32].value==1&&!stream_calls);
 reset();for(int i=0;i<32;i++)push(i==31?0x1b:0x10,1);CHECK(!ub_hook_send_moni_attr()&&seen[31].value==2&&seen[0].value==1&&stream_calls==1);
 /* N8 */
 reset();push(0x10,1);push(0x1b,1);push(0x28,1);CHECK(!ub_hook_send_moni_attr()&&seen[0].value==1&&seen[1].value==2&&seen[2].value==1&&stream_calls==1);
 reset();push(0x1b,1);push(0x1b,0);CHECK(!ub_hook_send_moni_attr()&&seen[0].value==2&&seen[1].value==0&&!stream_calls);   /* the last entry decides */
 CHECK(ub_hook_player_close()==7&&!monitor_calls);
 /* N9 */
 reset();push(0x1b,1);errno=0;CHECK(!ub_hook_send_moni_attr()&&stream_calls==1&&errno==E2BIG);
 errno=0;CHECK(ub_hook_player_close()==7&&monitor_calls==1&&errno==ENOTTY);

 if(failures){printf("pal_moc_test FAILED: %d\n",failures);return 1;}
 printf("pal_moc_test passed: NTSC requests untouched with no request of ours, PAL as FORCE_OFF then PlayOutputTVSystem PAL after the send, no stream request without a bound stream, a valid decoder or a sent request, FORCE_NTSC once at close after PAL, errno kept\n");
 return 0;
}
