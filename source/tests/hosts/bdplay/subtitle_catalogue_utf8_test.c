/* Real catalogue scan: a name longer than the 128-byte item label is cut on a
 * UTF-8 character boundary (the native CTK drops a label with a split tail). */
#define _GNU_SOURCE
#define UB_HOST_TEST 1
#include "tests/hosts/bdplay/bdplay_units.h"
#include "tests/hosts/bdplay/picker_world.h"
#include <assert.h>
#include <string.h>

static const char *names[8];static unsigned next_name,generated,generated_dirs;
int UFS_OpenDir(const char *path,uint32_t *handle){(void)path;*handle=7;next_name=0;return 0;}
int UFS_ReadDir(uint32_t handle,void *record,void **result){
 unsigned char *r=record;(void)handle;
 /* generated: files f<generated-1>.srt .. f000.srt in descending (raw
  * directory) order, then one folder at the very end. */
 /* generated_dirs: folders !Folder000.. that sort before ".." (CP-3). */
 if(generated_dirs){
  if(next_name==generated_dirs){*result=0;return 0;}
  r[10]=4;snprintf((char *)r+11,32,"!Folder%03u",next_name++);*result=record;return 0;
 }
 if(generated){
  if(next_name>generated){*result=0;return 0;}
  if(next_name==generated){r[10]=4;strcpy((char *)r+11,"zz folder");}
  else {r[10]=8;snprintf((char *)r+11,32,"F%03u.srt",generated-1-next_name);}
  next_name++;*result=record;return 0;
 }
 if(!names[next_name]){*result=0;return 0;}
 r[10]=8;strcpy((char *)r+11,names[next_name++]);*result=record;return 0;
}
int UFS_CloseDir(uint32_t handle){(void)handle;return 0;}
static void repeat(char *out,const char *prefix,const char *unit,unsigned count){
 strcpy(out,prefix);while(count--)strcat(out,unit);strcat(out,".srt");
}
static int valid_utf8(const char *s){
 const unsigned char *p=(const unsigned char *)s;
 while(*p){
  unsigned need=*p<0x80?0:*p>=0xf0?3:*p>=0xe0?2:*p>=0xc0?1:9;if(need==9)return 0;p++;
  while(need--){if((*p&0xc0)!=0x80)return 0;p++;}
 }
 return 1;
}
static const struct ub_item *find(const struct ub_catalogue *list,const char *full){
 for(uint32_t i=0;i<list->count;i++)if(!strcmp(list->items[i].path,full))return &list->items[i];
 return 0;
}
int main(void){
 picker_world();
 static struct ub_catalogue list;char two[240],three[240],whole[240],split[240],ascii[240],invalid[240],full[300];
 const char *all[6]={two,three,whole,split,ascii,invalid};const size_t expected[6]={126,125,127,125,127,127};unsigned cases=0;
 repeat(two,"ab","\xc4\x85",70);             /* byte 126 is the first half of a 2-byte character */
 repeat(three,"ab","\xe2\x82\xac",50);       /* bytes 125..126 are 2/3 of a 3-byte character */
 repeat(whole,"abc","\xf0\x9f\x98\x80",35);  /* bytes 123..126 are a whole 4-byte character */
 repeat(split,"a","\xf0\x9f\x98\x80",35);    /* bytes 125..126 are 2/4 of a 4-byte character */
 repeat(ascii,"","x",140);
 strcpy(invalid,"zz");for(int i=0;i<130;i++)strcat(invalid,"\x85");strcat(invalid,".srt"); /* not UTF-8: untouched */
 for(int i=0;i<6;i++){names[i]=all[i];}
 names[6]=0;
 assert(scan_catalogue("/mnt/usb/sub",&list,0)==UB_OK&&list.count==7);
 for(int i=0;i<6;i++){
  const struct ub_item *item;snprintf(full,sizeof full,"/mnt/usb/sub/%s",all[i]);item=find(&list,full);
  assert(item&&item->kind==UB_KIND_FILE);                 /* full path is kept for selection */
  size_t n=strlen(item->name);assert(n<UB_NAME_BYTES&&!strncmp(item->name,all[i],n));
  if(i<5)assert(valid_utf8(item->name));
  assert(n==expected[i]);cases++;
 }
 /* Short names are copied unchanged. */
 names[0]="Movie \xc4\x85\xe2\x82\xac.srt";names[1]=0;
 assert(scan_catalogue("/mnt/usb/sub",&list,0)==UB_OK&&list.count==2);
 assert(find(&list,"/mnt/usb/sub/Movie \xc4\x85\xe2\x82\xac.srt")&&
        !strcmp(find(&list,"/mnt/usb/sub/Movie \xc4\x85\xe2\x82\xac.srt")->name,"Movie \xc4\x85\xe2\x82\xac.srt"));cases++;
 /* More entries than the list holds: it shows the first ones in display
  * order (folders, then names), not the directory's own order. */
 generated=100;
 assert(scan_catalogue("/mnt/usb/sub",&list,0)==UB_LIMIT&&list.count==UB_MAX_ITEMS);
 assert(!strcmp(list.items[0].name,"..")&&!strcmp(list.items[1].name,"zz folder"));
 for(uint32_t i=2;i<UB_MAX_ITEMS;i++){char want[16];snprintf(want,sizeof want,"F%03u.srt",i-2);assert(!strcmp(list.items[i].name,want));}
 assert(strstr(list.message,"limited to its first 64 entries"));generated=0;cases++;
 /* The synthetic parent row stays first and survives the limit, even when
  * folder names sort before ".." (CP-3). */
 generated_dirs=3;
 assert(scan_catalogue("/mnt/usb/sub",&list,0)==UB_OK&&list.count==4);
 assert(!strcmp(list.items[0].name,"..")&&!strcmp(list.items[0].path,"/mnt/usb")&&!strcmp(list.items[1].name,"!Folder000"));cases++;
 generated_dirs=64;
 assert(scan_catalogue("/mnt/usb/sub",&list,0)==UB_LIMIT&&list.count==UB_MAX_ITEMS);
 assert(!strcmp(list.items[0].name,"..")&&!strcmp(list.items[0].path,"/mnt/usb"));
 for(uint32_t i=1;i<UB_MAX_ITEMS;i++){char want[16];snprintf(want,sizeof want,"!Folder%03u",i-1);assert(!strcmp(list.items[i].name,want));}
 generated_dirs=0;cases++;
 printf("subtitle_catalogue_utf8_test passed: %u cases; labels cut on UTF-8 boundaries, paths intact, parent row pinned\n",cases);
 return 0;
}
