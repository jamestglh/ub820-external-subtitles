/* The overlay manager's button policy (CL0) from engage's SYSTEM topic (hosts/dispsrv/hooks.c
 * ub_button_policy; test U5). It is never read from marker files the
 * modules wrote: UB_NETFLIX_HELPER / UB_NETFLIX_OFF / UB_INTERNET_SUBS by the remote module, and
 * only while its key payload ran (keys.c's variant found), UB_EXTSUB_ENABLED by the subtitles
 * module. The policy from the topic equals that mapping for all 2 x 3 x 2 x 2 combinations (the
 * payload running, Netflix, INTERNET, external subtitles); before any snapshot it is 0, and a link
 * that went down keeps the last snapshot's (the markers outlived a stopped helper too). */
#include "tests/hosts/dispsrv/menu_fixture.h"

static uint32_t markers(int keys, int netflix, int internet, int extsub) {
 uint32_t p = 0;
 if (keys && netflix == UB_SYS_NETFLIX_HELPER) p |= UB_KEY_NETFLIX_HELPER;
 if (keys && netflix == UB_SYS_NETFLIX_NOTHING) p |= UB_KEY_NETFLIX_OFF;
 if (keys && internet == UB_SYS_INTERNET_SUBTITLES) p |= UB_KEY_INTERNET_SUBS;
 if (extsub) p |= UB_KEY_EXTSUB_ENABLED;
 return p;
}
int main(void) {
 static const int netflix[] = {UB_SYS_NETFLIX_STOCK, UB_SYS_NETFLIX_NOTHING, UB_SYS_NETFLIX_HELPER};
 static const int internet[] = {UB_SYS_INTERNET_STOCK, UB_SYS_INTERNET_SUBTITLES};
 unsigned cases = 0;
 int32_t v[UB_SYS_O_LAST + 1];
 assert(!hl.model.have_sys && ub_button_policy(&hl.model) == 0);
 for (int keys = 0; keys < 2; keys++)
  for (unsigned n = 0; n < 3; n++)
   for (unsigned i = 0; i < 2; i++)
    for (int extsub = 0; extsub < 2; extsub++) {
     for (unsigned k = 0; k <= UB_SYS_O_LAST; k++) v[k] = -1;
     v[UB_SYS_O_NETFLIX_KEY] = netflix[n] - UB_SYS_NETFLIX_STOCK; v[UB_SYS_O_INTERNET_KEY] = internet[i] - UB_SYS_INTERNET_STOCK;
     sys_feed_init((keys ? UB_SYS_F_REMOTE_KEYS : 0u) | (extsub ? UB_SYS_F_EXTSUB : 0u), UB_SYS_LOG_MENU, v);
     sys_feed_send();
     assert(ub_button_policy(&hl.model) == markers(keys, netflix[n], internet[i], extsub));
     cases++;
    }
 /* the link down: the last snapshot's policy stays */
 helper_model_link(&hl.model, 0);
 assert(ub_button_policy(&hl.model) == markers(1, UB_SYS_NETFLIX_HELPER, UB_SYS_INTERNET_SUBTITLES, 1));
 printf("button_policy_test passed (%u combinations, before a snapshot, link down)\n", cases);
 return 0;
}
