/* The lifecycle contract's frozen headers (hosts/bdplay/lifecycle.h, features/subtitles/model/subtitle_ops.h).
 * Run by tests/run_tests.py: host unit lifecycle_check (sanitizers), ARM under qemu and payload-style PIC with
 * -DUB_FREESTANDING (job lifecycle_headers). */
#include "hosts/bdplay/lifecycle.h"
#include "features/subtitles/model/subtitle_ops.h"
#ifndef UB_FREESTANDING
#include <stdio.h>
#endif
int ub_lifecycle_check(void) {
 int fail = 0;
 struct ub_life_view v = {0};
 fail += sizeof v != 32 || offsetof(struct ub_life_view, quiesce) != 24;
 fail += UB_LIFE_OPENING != 1 || UB_LIFE_ENDING != 3 || UB_OPEN_ABANDONED != 4 || UB_OPEN_INVALID != 5;
 fail += (UB_SUB_EDIT_COMMIT >> 8) != 0x04u || UB_SUB_DEFER_PICK_MS != 14000u;
 fail += UB_BDPLAY_LOADED_VA != 0x434e8u || UB_BDPLAY_OPEN_RUNNING_VA != 0x4350du;
 fail += UB_CONTENT_PARTIAL != 4;
 return fail;
}
#ifndef UB_FREESTANDING
int main(void) {
 int f = ub_lifecycle_check();
 printf("lifecycle_check %s (ub_open_job %u B)\n", f ? "FAILED" : "passed", (unsigned)sizeof(struct ub_open_job));
 return f != 0;
}
#endif
