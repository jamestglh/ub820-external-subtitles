/* Host test: the Subtitle Settings row table (features/subtitles/ui/panel_rows.h), as the menu payload
 * rewrites it in apl_dispsrv on its UI thread: the exact stock bytes become the new table
 * (terminated at every step), an already new table and any other table are left alone. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "features/subtitles/ui/panel_rows.h"

int main(void){
 unsigned char t[16];unsigned checks=0,i;
 static const unsigned char stock[16]={0x0b,0x5f,0x4f,0x5a,0x5b,0x5c,0x5d,0x5e,0xff,0,0,0,0,0,0,0};
 memcpy(t,stock,16);assert(panel_rows_apply(t)==1&&!memcmp(t,panel_rows_new,10));
 for(i=10;i<16;i++)assert(!t[i]);   /* nothing past the 10 bytes */
 checks++;
 assert(panel_rows_apply(t)==0&&!memcmp(t,panel_rows_new,10));checks++;   /* once */
 {unsigned char o[16];memcpy(o,stock,16);o[3]=0x5b;memcpy(t,o,16);assert(panel_rows_apply(t)==-1&&!memcmp(t,o,16));checks++;}
 {unsigned char o[16];memcpy(o,stock,16);o[9]=0x11;memcpy(t,o,16);assert(panel_rows_apply(t)==-1&&!memcmp(t,o,16));checks++;}
 printf("panel_rows_test passed (%u cases): the exact stock table rewritten once, new and other tables untouched\n",checks);
 return 0;
}
