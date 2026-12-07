/* Small text helpers of Helper's UI payloads (apl_dispsrv's views, apl_setting's tile): copying,
 * the text a CTK button can draw, decimal parsing. No division, no allocation. */
#ifndef UB_UI_CTK_TEXT_H
#define UB_UI_CTK_TEXT_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>
static inline void ui_copy(char *out,const char *in,size_t n){size_t i=0;if(!n)return;while(i+1<n&&in&&in[i]){out[i]=in[i];i++;}out[i]=0;}
/* Text for a CTK button. CTK draws through gdk_mbstowcs and drops the whole
 * string when it is rejected, so only complete, valid UTF-8 sequences are
 * kept: any other byte becomes '?', a control character a space. At most max
 * characters (and what fits in cap); a cut is marked with "...". */
#define UI_TEXT_CHARS 96u
static inline const char *ui_display(char *out,size_t cap,const char *in,unsigned int max){
 const unsigned char *p=(const unsigned char *)(in?in:"");size_t o=0;unsigned int n=0;
 if(cap<4){if(cap)out[0]=0;return cap?out:"";}
 while(*p){
  unsigned int c=p[0],len=c<0x80?1:c>=0xc2&&c<=0xdf?2:c>=0xe0&&c<=0xef?3:c>=0xf0&&c<=0xf4?4:0,i;
  for(i=1;i<len;i++)if((p[i]&0xc0)!=0x80){len=0;break;}
  if(len==3&&((c==0xe0&&p[1]<0xa0)||(c==0xed&&p[1]>=0xa0)))len=0;   /* overlong, surrogate */
  if(len==4&&((c==0xf0&&p[1]<0x90)||(c==0xf4&&p[1]>=0x90)))len=0;   /* overlong, above U+10FFFF */
  if(n==max||o+(len?len:1)>cap-4){memcpy(out+o,"...",3);o+=3;break;}
  if(!len){out[o++]='?';p++;}
  else if(len==1){out[o++]=c<32||c==127?' ':(char)c;p++;}
  else{memcpy(out+o,p,len);o+=len;p+=len;}
  n++;
 }
 out[o]=0;return out;
}
static inline unsigned int ui_parse(const char **p){unsigned int v=0;while(**p>='0'&&**p<='9')v=v*10+(unsigned int)(*(*p)++-'0');return v;}
static inline int ui_decimal(const char **p,unsigned *result){
 unsigned v=0;
 if(**p<'0'||**p>'9')return 0;
 do{unsigned d=(unsigned)(*(*p)++-'0');if(v>429496729u||(v==429496729u&&d>5))return 0;v=v*10u+d;}while(**p>='0'&&**p<='9');
 *result=v;return 1;
}
#endif
