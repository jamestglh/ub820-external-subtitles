/* bdplay_ufs_imports' negative control: a libufs call spelled through a macro (the object check still sees it) */
#include <stdint.h>
#define UB_FIXTURE_CALL(name) UFS_##name
extern int UFS_Close(uint32_t);
int ub_fixture_macro(void) { return UB_FIXTURE_CALL(Close)(1); }
