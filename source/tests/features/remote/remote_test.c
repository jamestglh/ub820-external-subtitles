/* Host test of the remote module: what it offers on engage's SYSTEM topic (the Netflix
 * and INTERNET options and the REMOTE_KEYS flag, which the overlay manager's button policy reads),
 * a Netflix choice through SYS_SET_OPTION applied and staged, and the firmware identity rules the
 * module relies on. The real SYSTEM owner and CONFIG domain, engage's loop without a store. */
#include <unistd.h>
#include "features/remote/module.c"
#include "platform/bus/bus.h"
#include "platform/bus/ops.h"
#include "platform/store/store_wire.h"
#include <stdlib.h>

static int failures;
#define CHECK(c) do{if(!(c)){printf("FAIL %s:%d: %s\n",__FILE__,__LINE__,#c);failures++;}}while(0)
struct ub_module *const ub_modules[]={&ub_module_remote,0};
const struct ub_payload ub_payload_remote_keys;
static struct ub_sys_snapshot snap;
static const struct ub_sys_option_rec *rec(uint16_t id){
 uint8_t body[UB_SYS_TOPIC_MAX];uint16_t n=ub_sys_render(body,sizeof body);
 if(!n||ub_sys_topic_get(body,n,&snap))return 0;
 for(unsigned i=0;i<snap.hdr.option_count;i++)if(snap.opt[i].id==id)return &snap.opt[i];
 return 0;
}

int main(void){
 const struct ub_sys_option_rec *r;
 ub_sys_init();ub_config_load();
 /* no apl_mgr on the host: no variant of keys.c, the options are not offered and act as stock */
 netflix_key=UB_SYS_NETFLIX_HELPER;start(&ub_module_remote);
 CHECK(!keys_ok&&netflix_key==UB_SYS_NETFLIX_STOCK&&internet_key==UB_SYS_INTERNET_STOCK);
 r=rec(UB_SYS_O_NETFLIX_KEY);CHECK(r&&!r->avail&&r->value==UB_SYS_NETFLIX_STOCK);
 CHECK(!(snap.hdr.flags&UB_SYS_F_REMOTE_KEYS));
 r=rec(UB_SYS_O_INTERNET_KEY);CHECK(r&&!r->avail);
 /* with keys.c's variant: offered, REMOTE_KEYS set */
 keys_ok=1;ub_sys_avail(UB_SYS_O_NETFLIX_KEY,1);ub_sys_avail(UB_SYS_O_INTERNET_KEY,1);ub_sys_flag(UB_SYS_F_REMOTE_KEYS,1);
 /* a choice as SYS_SET_OPTION applies it (the SYSTEM owner stages it), the module logs what it does */
 ub_config_stage(&options[0],UB_SYS_NETFLIX_HELPER,UB_STORE_NOW,1);set(&options[0],UB_SYS_NETFLIX_HELPER,1);
 r=rec(UB_SYS_O_NETFLIX_KEY);CHECK(r&&r->avail&&r->value==UB_SYS_NETFLIX_HELPER&&(snap.hdr.flags&UB_SYS_F_REMOTE_KEYS));
 /* INTERNET is read-only on the bus (modules.cfg only) */
 CHECK(ub_sys_option_class(UB_SYS_O_INTERNET_KEY)==UB_SYS_C_READONLY);
 CHECK(ub_firmware_match("a7692f0fa0e7e3dfb3cd90c69a7e9120204ab2c9b55ae3eea9b22e6425b6fbc3","a7692f0fa0e7e3dfb3cd90c69a7e9120204ab2c9b55ae3eea9b22e6425b6fbc3")==182);
 CHECK(ub_firmware_match("fefee7cc5b3a1e4d1ebed3248cb554c9ff434f1667d5e571d12b030aafe5d89e","a7692f0fa0e7e3dfb3cd90c69a7e9120204ab2c9b55ae3eea9b22e6425b6fbc3")==185);
 CHECK(ub_firmware_match("fefee7cc5b3a1e4d1ebed3248cb554c9ff434f1667d5e571d12b030aafe5d89e","3ca762ac044acba426c45be240075f2644fc9f645a0fbbb1aabc4c8656dcec1d")==0);
 CHECK(ub_firmware_match("eeb1b73b4c2b2857000000000000000000000000000000000000000000000000",UB_SHA256_APL_MGR)==0);
 /* apl_bdv 1.85: a data-only match, accepted for step() but NOT injectable */
 CHECK(ub_firmware_match("07f150cf640cf63a91a25994197ae26fb91f755e38b8a8313ee9c00a9280899f","0eed5038db1c678b14cf666752c1c02db6c884ec1229329b9867f4342544714d")==185);
 CHECK(ub_firmware_injectable("07f150cf640cf63a91a25994197ae26fb91f755e38b8a8313ee9c00a9280899f","0eed5038db1c678b14cf666752c1c02db6c884ec1229329b9867f4342544714d")==0);
 CHECK(ub_firmware_injectable("0eed5038db1c678b14cf666752c1c02db6c884ec1229329b9867f4342544714d","0eed5038db1c678b14cf666752c1c02db6c884ec1229329b9867f4342544714d")==1);
 /* payload variants: the exact hash picks its variant, a code-identical 1.85
  * build of the 1.82 pin takes the 1.82 one, anything else none */
 {static const struct ub_payload_variant vs[2]={
   {"1.82","a7692f0fa0e7e3dfb3cd90c69a7e9120204ab2c9b55ae3eea9b22e6425b6fbc3",0,0,0,0,0,0,0},
   {"1.85","eeb1b73b4c2b2857aae7699c8f74eaefdb77fd4aeaf79eea579b55aeb76a8ca0",0,0,0,0,0,0,0}};
  struct ub_payload pl={"x","a7692f0fa0e7e3dfb3cd90c69a7e9120204ab2c9b55ae3eea9b22e6425b6fbc3",0,0,vs,2,0,0},none={"x","",0,0,0,0,0,0};
  CHECK(ub_payload_variant(&pl,"a7692f0fa0e7e3dfb3cd90c69a7e9120204ab2c9b55ae3eea9b22e6425b6fbc3")==&vs[0]);
  CHECK(ub_payload_variant(&pl,"eeb1b73b4c2b2857aae7699c8f74eaefdb77fd4aeaf79eea579b55aeb76a8ca0")==&vs[1]);
  CHECK(ub_payload_variant(&pl,"fefee7cc5b3a1e4d1ebed3248cb554c9ff434f1667d5e571d12b030aafe5d89e")==&vs[0]);
  CHECK(ub_payload_variant(&pl,"07f150cf640cf63a91a25994197ae26fb91f755e38b8a8313ee9c00a9280899f")==0);
  CHECK(ub_payload_variant(&none,"a7692f0fa0e7e3dfb3cd90c69a7e9120204ab2c9b55ae3eea9b22e6425b6fbc3")==0);}
 /* a code-identical 1.85 file IS injectable */
 CHECK(ub_firmware_injectable("fefee7cc5b3a1e4d1ebed3248cb554c9ff434f1667d5e571d12b030aafe5d89e","a7692f0fa0e7e3dfb3cd90c69a7e9120204ab2c9b55ae3eea9b22e6425b6fbc3")==1);
 fflush(stdout); /* the runner shows stdout, then stderr (the log): the result goes last */
 fprintf(stderr,"%s (%d failures)\n",failures?"remote_test FAILED":"remote_test passed",failures);
 return failures!=0;
}
