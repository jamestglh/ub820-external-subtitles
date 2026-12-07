/* The external-subtitle engines of apl_meda_bdplay with Helper, as one unit: PGS
 * (pgs_mode.h with its source pgs_source.h) and TEXT (text_mode.h with text_source.h). Their state, threads and
 * logs live here, in the headers' file-scope statics; this unit alone includes them (build.py refuses a second
 * reader of a stateful header). TEXT keeps using PGS's platform, clock and file helpers, as it did when both
 * were included by one controller unit. The rest of bdplay reaches them through engines.h: the two engine
 * tables and the facade below, whose slots point at the engines' own static functions. */
#define _GNU_SOURCE
#include "features/subtitles/engines/engines.h"
#include "features/subtitles/engines/pgs_mode.h"
#include "features/subtitles/engines/text_mode.h"

_Static_assert(UB_ENGINES_TEXT_ENV_MS == UB_TEXT_ENV_MS, "engines.h names TEXT's environment cadence");

_Static_assert(UB_ENGINES_LOOK_MAX == sizeof ub_text_p.look, "TEXT keeps a look of the size the controller hands");

static int text_engine_start(const char *path,unsigned level,int32_t sync_ms,const int32_t attrs[5]){
 return ub_text_start_ms(path,UB_TEXT_OWN,level,sync_ms,attrs);
}
static int pgs_engine_start(const char *path,unsigned level,int32_t sync_ms,const int32_t attrs[5]){
 (void)attrs;return ub_pgs_start_ms(path,level,sync_ms);
}
const struct sub_engine ub_engine_text={UB_ENGINE_TEXT,"TEXT",ub_text_probe,text_engine_start,ub_text_stop,
 ub_text_level,ub_text_set_level,0,0,
 ub_text_set_sync_ms,ub_text_set_attrs,ub_text_engine_now,ub_text_line_ask,ub_text_line_answer,0,
 ub_text_choose_encoding,ub_text_choice_outcome,ub_text_choice_cancel,ub_text_clock_moved,
 UB_SRC_TEXT,&ub_text_source_ops,UB_TEXT_PREMAP_MS,UB_TEXT_UNMAP_IDLE_MS,ub_text_file_key,ub_text_enc_preset};
const struct sub_engine ub_engine_pgs={UB_ENGINE_PGS,"PGS",ub_pgs_probe,pgs_engine_start,ub_pgs_stop,
 ub_pgs_level,ub_pgs_set_level,ub_pgs_clock_for,ub_pgs_clock_coarse_for,
 ub_pgs_set_sync_ms,0,ub_pgs_engine_now,ub_pgs_line_ask,ub_pgs_line_answer,1,0,0,0,0,
 UB_SRC_PGS,&ub_pgs_source_ops,UB_PGS_PREMAP_MS,UB_PGS_UNMAP_IDLE_MS,0,0};

/* release: a thread that reads a platform without a lock of the controller (the presenter's FrameRate reader, a Draw hook's
 * bootstrap that starts TEXT's environment) sees the whole table once it sees the pointer */
static void eng_bind(const struct ub_pgs_platform *pgs,const struct ub_text_platform *text){
 __atomic_store_n(&ub_pgs_pf,pgs,__ATOMIC_RELEASE);__atomic_store_n(&ub_text_pf,text,__ATOMIC_RELEASE);
}
static void eng_bind_host(void (*post)(void)){__atomic_store_n(&ub_text_post_host,post,__ATOMIC_RELEASE);}
static void eng_bind_presenter(void (*wake)(void),int (*pgs_landing)(struct ub_pgs_landing *)){
 ub_pgs_src_wake_presenter=wake;ub_pgs_src_landing=pgs_landing;
 ub_text_src_wake_presenter=wake;
}
/* TEXT's kept Set_Attr record (the settings of the engine that holds the subtitle), under TEXT's lock */
static void eng_text_attrs(int32_t out[5]){
 uint32_t i;
 pthread_mutex_lock(&ub_text_ctl.lock);for(i=0;i<5;i++)out[i]=ub_text_ctl.attrs[i];pthread_mutex_unlock(&ub_text_ctl.lock);
}
static int eng_text_env_on(void){return (int)__atomic_load_n(&ub_text_env_on,__ATOMIC_ACQUIRE);}
/* bdplay's own memo: present at the observer's start, FrameRate is never asked (no writer in source/) */

const struct ub_engines ub_engines={
 eng_bind,eng_bind_host,eng_bind_presenter,
 ub_pgs_ms,ub_pgs_sleep_ms,ub_text_us_ms,
 ub_pgs_log,ub_text_log,
 ub_pgs_moc_now,ub_pgs_sup_name,
 ub_text_encoding_now,ub_text_choice_now,ub_text_green,ub_text_green_commit,eng_text_attrs,
 ub_text_style,ub_text_env_start,ub_text_env_step,eng_text_env_on,ub_text_room_take,ub_text_room_shown,
 ub_pgs_clock_snap
};
#ifdef UB_HOST_TEST
/* the seam test (separate units): TEXT's post to the host, as TEXT makes it */
void ub_engines_test_post(void) UB_ENGINES_API;
void ub_engines_test_post(void){ub_text_post();}
#endif
