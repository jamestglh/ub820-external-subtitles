#define _GNU_SOURCE
#include "platform/supervisor/ub.h"
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <assert.h>
#include "features/subtitles/helper/english_text.h"

const struct ub_payload ub_payload_external_subtitles_native_text={0};
static const struct ub_payload_variant variants[]={
 {.firmware="1.82",.sha256="3ca762ac044acba426c45be240075f2644fc9f645a0fbbb1aabc4c8656dcec1d"},
 {.firmware="1.85",.sha256="d5b3a79dcaf3fbc9248131a5758db4edd8cc93139eef5c25c562f37ee823122b"}
};
static int settled=1,missing,bad_hash,bad_base,version185,installs,install_result,changes;
static int mixed_library,mixed_data,hash_error,wrong_variant,exe_reads;
const struct ub_payload_variant *ub_payload_variant(const struct ub_payload *payload,const char *hash){
 assert(payload==&ub_payload_external_subtitles_native_text);
 if(wrong_variant)return &variants[!version185];
 for(unsigned i=0;i<2;i++)if(!strcmp(variants[i].sha256,hash))return &variants[i];
 return 0;
}
int ub_settled(const char *name){assert(!strcmp(name,"apl_dispsrv"));return settled;}
void ub_changed(struct ub_part *part){(void)part;changes++;}
void ub_log(const char *module,int level,const char *format,...){(void)module;(void)level;(void)format;}
const char *ub_install_stage(void){return "test";}
int ub_install_payload(int pid,const struct ub_payload *payload){assert(pid==42 && payload==&ub_payload_external_subtitles_native_text);installs++;return install_result;}
uint32_t ub_map_base(int pid,const char *suffix,char *path,size_t size){
 assert(pid==42);snprintf(path,size,"/known%s",suffix);
 if(missing)return 0;
 if(!strcmp(suffix,"/libmulang.so"))return bad_base?0x10000000:0x29450000;
 assert(!strcmp(suffix,LANG_SUFFIX));return 0x41000000;
}
int ub_hash_file(const char *path,char result[65]){
 const char *hash;
 if(!strcmp(path,"/proc/42/exe")){exe_reads++;if(hash_error)return -1;hash=variants[version185].sha256;}
 else if(strstr(path,"libmulang.so"))hash=(version185^mixed_library)?"9856df99ec704146ecdd6019c8166b15c8a6b9550cf67624f429a56a363b1bb4":"dddd5af0fda3f8accde5a4006fe0160f9aa2292a2ae8fd973849af8071a8d8b5";
 else {assert(strstr(path,LANG_SUFFIX));hash=(version185^mixed_data)?"f83f9367d53cfea7dda8cd1d0536c9fb1699466138c20499d0e3be06c102e44e":LANG_SHA256;}
 if(bad_hash)hash="0000000000000000000000000000000000000000000000000000000000000000";
 strcpy(result,hash);return 0;
}
static struct ub_target target(void){struct ub_target t={0};t.pid=42;return t;}
/* M5: the part's prepare is its readiness in the batch; the core installs
 * (in the same stop as ui/menu), so prepare never installs anything. */
static int ready(struct ub_target *t){t->retry=0;english_text_prepare(0,t);return t->failed?-1:t->retry?0:1;}
int main(void){
 struct ub_target t=target();
 missing=1;for(int i=0;i<120;i++)assert(ready(&t)==0);assert(ready(&t)==-1&&!installs);missing=0;  /* not mapped: deferred, then out */
 t=target();bad_hash=1;assert(ready(&t)==-1&&!installs);bad_hash=0;
 t=target();bad_base=1;assert(ready(&t)==-1&&!installs);bad_base=0;
 for(version185=0;version185<=1;version185++){
  t=target();mixed_library=1;assert(ready(&t)==-1);mixed_library=0;
  t=target();mixed_data=1;assert(ready(&t)==-1);mixed_data=0;
  t=target();wrong_variant=1;assert(ready(&t)==-1);wrong_variant=0;
 }
 version185=0;t=target();hash_error=1;assert(ready(&t)==0&&!t.state[4]);hash_error=0;   /* exe unreadable: retried */
 for(version185=0;version185<=1;version185++){
  t=target();int reads_before=exe_reads;assert(ready(&t)==1&&t.state[4]==(version185?185:182));
  assert(ready(&t)==1&&exe_reads==reads_before+1);   /* the cohort stays bound to this instance */
  t.installed=1;english_text_step(0,&t);assert(t.state[0]==1);
 }
 assert(!installs&&!changes);
 (void)settled;(void)install_result;
 puts("native_text_supervisor_test passed: exact executable/mulang/data cohorts as batch readiness; deferred while unmapped, bounded; no install of its own");
 return 0;
}
