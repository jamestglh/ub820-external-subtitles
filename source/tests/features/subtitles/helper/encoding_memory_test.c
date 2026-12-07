/* The helper's memory of the encoding chosen per subtitle file (
 * features/subtitles/helper/encoding_memory.h): the stick's lines parsed (untrusted:
 * anything malformed skipped and counted), written back, a choice put newest first with the
 * oldest out beyond 400, RAM's own choices kept over the file's on a late read, and every name
 * both ways. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "features/subtitles/helper/encoding_memory.h"

static void key_of(unsigned n,unsigned char k[32]){memset(k,0,32);k[0]=(unsigned char)n;k[1]=(unsigned char)(n>>8);k[31]=0x5a;}
static char hexkey[65];
static const char *hex(const unsigned char k[32]){for(unsigned i=0;i<32;i++)snprintf(hexkey+2*i,3,"%02x",k[i]);return hexkey;}
static struct enc_memory a,b;
static char text[64*1024],line[256];

int main(void){
 unsigned cases=0;unsigned char k[32];uint32_t e;
 /* every name both ways; an unknown name or number has none */
 for(unsigned i=0;i<UB_ENC_NAMES;i++){assert(!ub_enc_from_name(ub_enc_names[i].name,&e)&&e==ub_enc_names[i].enc&&!strcmp(ub_enc_name(e),ub_enc_names[i].name));}
 assert(ub_enc_from_name("latin1",&e)&&ub_enc_from_name("CP1250",&e)&&!ub_enc_name(UB_ST_ENC_COUNT));cases++;
 /* parse: the header and comments skipped, CRLF taken, malformed lines counted, the first of a
  * key (the newest) wins */
 key_of(1,k);snprintf(text,sizeof text,"%s\r\nenc=%s cp1250\r\n",UB_ENC_MEMORY_HEADER,hex(k));
 key_of(2,k);snprintf(line,sizeof line,"enc=%s auto\n",hex(k));strcat(text,line);
 key_of(1,k);snprintf(line,sizeof line,"enc=%s koi8-r\n",hex(k));strcat(text,line);           /* older entry of key 1 */
 strcat(text,"enc=zz cp1250\nenc=");strcat(text,hex(k));strcat(text," latin9\n");               /* two malformed */
 key_of(3,k);snprintf(line,sizeof line,"enc=%s gb2312",hex(k));strcat(text,line);                /* no final newline */
 enc_memory_parse(&a,text);
 assert(a.count==3&&a.rejected==2&&a.e[0].enc==UB_ST_ENC_CP1250&&a.e[1].enc==UB_ENC_AUTO&&a.e[2].enc==UB_ST_ENC_GB2312);
 key_of(1,k);assert(enc_memory_find(&a,k)==0);key_of(3,k);assert(enc_memory_find(&a,k)==2);key_of(9,k);assert(enc_memory_find(&a,k)<0);cases++;
 /* format and parse again: the same entries in the same order */
 {size_t n=enc_memory_format(&a,text,sizeof text);assert(n&&strstr(text,UB_ENC_MEMORY_HEADER "\n")==text);
  enc_memory_parse(&b,text);assert(b.count==a.count&&!b.rejected&&!memcmp(b.e,a.e,a.count*sizeof *a.e));
  assert(!enc_memory_format(&a,text,40));}cases++;   /* a buffer too small: nothing */
 /* put: a new key first; the same choice again unchanged; another choice moves it first;
  * an encoding with no name refused */
 key_of(4,k);assert(enc_memory_put(&a,k,UB_ST_ENC_CP1251)==1&&a.count==4&&enc_memory_find(&a,k)==0);
 assert(enc_memory_put(&a,k,UB_ST_ENC_CP1251)==0&&a.count==4);
 key_of(3,k);assert(enc_memory_put(&a,k,UB_ST_ENC_UTF8)==1&&a.count==4&&enc_memory_find(&a,k)==0&&a.e[0].enc==UB_ST_ENC_UTF8);
 key_of(4,k);assert(enc_memory_find(&a,k)==1);
 assert(enc_memory_put(&a,k,UB_ST_ENC_COUNT)==-1&&a.count==4);cases++;
 /* the limit: 400 entries, the oldest out first */
 memset(&a,0,sizeof a);
 for(unsigned i=0;i<UB_ENC_MEMORY_MAX+5;i++){key_of(100+i,k);assert(enc_memory_put(&a,k,UB_ST_ENC_CP1250)==1);}
 assert(a.count==UB_ENC_MEMORY_MAX);
 for(unsigned i=0;i<5;i++){key_of(100+i,k);assert(enc_memory_find(&a,k)<0);}
 key_of(105,k);assert(enc_memory_find(&a,k)==(int)UB_ENC_MEMORY_MAX-1);
 key_of(100+UB_ENC_MEMORY_MAX+4,k);assert(enc_memory_find(&a,k)==0);
 {size_t n=enc_memory_format(&a,text,sizeof text);assert(n);enc_memory_parse(&b,text);assert(b.count==UB_ENC_MEMORY_MAX&&!b.rejected);}cases++;
 /* merge: the stick read late; RAM's own choices win, the file's others join after them */
 memset(&a,0,sizeof a);memset(&b,0,sizeof b);
 key_of(1,k);enc_memory_put(&a,k,UB_ST_ENC_CP1252);
 key_of(2,k);enc_memory_put(&b,k,UB_ST_ENC_CP1253);key_of(1,k);enc_memory_put(&b,k,UB_ST_ENC_CP1254);
 enc_memory_merge(&a,&b);
 assert(a.count==2&&a.e[0].enc==UB_ST_ENC_CP1252&&a.e[1].enc==UB_ST_ENC_CP1253);cases++;
 printf("encoding_memory_test passed: %u cases; names both ways, parse (header, CRLF, malformed lines, the newest of a key), format and back, put (new, unchanged, moved first, refused), the 400 limit oldest out, merge with RAM's choices first\n",cases);
 return 0;
}
