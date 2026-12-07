/* The helper's memory of the encoding chosen for a subtitle file (SET_ENCODING, subtitle_ops.h),
 * with Helper's modules: sub/ub820_encodings.cfg on the
 * stick; bdplay's controller asks engage for a file's key (STORE_GET)
 * and hands the choice to TEXT before it decodes. No I/O here.
 *
 *   # UB820 Helper encodings v1
 *   enc=<64 hex> <name>
 *
 * The key is SHA-256 of all of the file's bytes (the same file renamed has the same key).
 * Newest first, at most UB_ENC_MEMORY_MAX lines; the oldest drops out. A name is one of
 * ub_enc_names (TEXT reads the same names), or "auto": the viewer was asked and kept Auto
 * ("Not now"), so the file is not asked again. Untrusted text: anything malformed is
 * skipped and counted. */
#ifndef UB_ENCODING_MEMORY_H
#define UB_ENCODING_MEMORY_H
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "features/subtitles/model/encodings.h"

#define UB_ENC_MEMORY_NAME "ub820_encodings.cfg"
#define UB_ENC_MEMORY_HEADER "# UB820 Helper encodings v1"
#define UB_ENC_MEMORY_MAX 400u
#define UB_ENC_AUTO 0u
/* the names on the stick, both ways (0 = auto; every other row is encodings.h's: its stick names are persisted,
 * never renamed) */
#define UB_ENC_ROW_NAME(v, st, p, w, a, u) {v, st},
static const struct { uint32_t enc; const char *name; } ub_enc_names[]={
 {UB_ENC_AUTO,"auto"}, UB_ENC_TABLE(UB_ENC_ROW_NAME)
};
#define UB_ENC_NAMES (sizeof ub_enc_names/sizeof *ub_enc_names)
static const char *ub_enc_name(uint32_t enc){
 for(unsigned i=0;i<UB_ENC_NAMES;i++)if(ub_enc_names[i].enc==enc)return ub_enc_names[i].name;
 return 0;
}
/* 0 and *enc, or -1 for a name no build knows */
static int ub_enc_from_name(const char *name,uint32_t *enc){
 for(unsigned i=0;i<UB_ENC_NAMES;i++)if(!strcmp(ub_enc_names[i].name,name)){*enc=ub_enc_names[i].enc;return 0;}
 return -1;
}
struct enc_entry { unsigned char key[32]; uint32_t enc; };
struct enc_memory {
 int known;            /* the stick's content known (read, or absent) */
 unsigned count,rejected;
 struct enc_entry e[UB_ENC_MEMORY_MAX];
};
static int enc_hex(char c){return c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:-1;}
/* "<64 hex>" into key; 0, else -1 */
static int enc_key_parse(const char *p,unsigned char key[32]){
 for(unsigned i=0;i<32;i++){int h=enc_hex(p[2*i]),l=enc_hex(p[2*i+1]);if(h<0||l<0)return -1;key[i]=(unsigned char)(h<<4|l);}
 return 0;
}
static int enc_memory_find(const struct enc_memory *m,const unsigned char key[32]){
 for(unsigned i=0;i<m->count;i++)if(!memcmp(m->e[i].key,key,32))return (int)i;
 return -1;
}
static void enc_memory_parse(struct enc_memory *m,const char *text){
 const char *p=text;
 m->count=0;m->rejected=0;
 while(*p){
  const char *nl=strchr(p,'\n');size_t n=nl?(size_t)(nl-p):strlen(p);char line[128];
  if(n>=sizeof line)m->rejected++;
  else{
   struct enc_entry v;size_t used=n;
   memcpy(line,p,n);line[n]=0;if(used&&line[used-1]=='\r')line[--used]=0;
   if(used&&line[0]!='#'){
    if(strncmp(line,"enc=",4)||used<4+64+2||line[4+64]!=' '||enc_key_parse(line+4,v.key)||ub_enc_from_name(line+4+65,&v.enc))m->rejected++;
    else if(enc_memory_find(m,v.key)<0&&m->count<UB_ENC_MEMORY_MAX)m->e[m->count++]=v;   /* the first (newest) wins */
   }
  }
  p+=n;if(*p=='\n')p++;
 }
}
/* Bytes written (without NUL), or 0 when the buffer is too small. */
static size_t enc_memory_format(const struct enc_memory *m,char *out,size_t cap){
 size_t used;int n=snprintf(out,cap,"%s\n",UB_ENC_MEMORY_HEADER);
 if(n<0||(size_t)n>=cap)return 0;
 used=(size_t)n;
 for(unsigned i=0;i<m->count;i++){
  const char *name=ub_enc_name(m->e[i].enc);char hex[65];
  if(!name)continue;
  for(unsigned k=0;k<32;k++)snprintf(hex+2*k,3,"%02x",m->e[i].key[k]);
  n=snprintf(out+used,cap-used,"enc=%s %s\n",hex,name);
  if(n<0||(size_t)n>=cap-used)return 0;
  used+=(size_t)n;
 }
 return used;
}
/* The file's choice becomes the newest; the oldest drops out beyond the limit. 1 changed,
 * 0 unchanged, -1 refused (an encoding with no name). */
static int enc_memory_put(struct enc_memory *m,const unsigned char key[32],uint32_t enc){
 int i=enc_memory_find(m,key);struct enc_entry v;
 if(!ub_enc_name(enc))return -1;
 if(i==0&&m->e[0].enc==enc)return 0;
 if(i>=0){memmove(&m->e[1],&m->e[0],(unsigned)i*sizeof *m->e);}
 else{if(m->count<UB_ENC_MEMORY_MAX)m->count++;memmove(&m->e[1],&m->e[0],(m->count-1)*sizeof *m->e);}
 memcpy(v.key,key,32);v.enc=enc;m->e[0]=v;
 return 1;
}
/* RAM was in effect while the stick's file was unreadable: the file's entries join it after
 * RAM's own (this run's choices win). */
static void enc_memory_merge(struct enc_memory *ram,const struct enc_memory *file){
 for(unsigned i=0;i<file->count&&ram->count<UB_ENC_MEMORY_MAX;i++)
  if(enc_memory_find(ram,file->e[i].key)<0)ram->e[ram->count++]=file->e[i];
}
#endif
