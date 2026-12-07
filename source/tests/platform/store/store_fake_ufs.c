/* A scripted stand-in for the ufs tool, executed by the store's runner in store_core_test. It speaks
 * the record grammar of the real tool: BEGIN carries the opcode; a mode-v
 * probe op sends P_VOLUME (the expected volume, or a discovered one: lba 2048, digest 0xabcd) and then
 * P_PROBE (rc = FAT32, aux = 1); mode r sends P_PROBE (0, 0).
 *
 * Each run takes the next line of /tmp/fake/plan (by a counter in /tmp/fake/count); no line = "ok".
 * Its well-formed lines write only traces the real tool can emit (platform/store/ufs_grammar.h); gap,
 * noprobe, nobegin, noreplaced, badrc, gap2, skiplast and raw break the grammar or its exit rule on purpose.
 * It logs its argv and what it inherited to /tmp/fake/log, then behaves as the line says:
 *   ok                 every op as the real tool would on the fake stick /tmp/fake/stick
 *   sleep MS           sleeps, then ok              hold   waits until /tmp/fake/release exists, then ok
 *   holdexit           ok, then writes /tmp/fake/endack (every record, END included, delivered) and waits
 *                      for /tmp/fake/release before it exits
 *   probefail MM       the first check fails with MM: P_CHECK_FAIL, END 13, exit 13
 *   holdprobefail MM   hold, then probefail MM
 *   lateprobefail MM   probefail MM, then the records end before the process does: fd 3 closed, /tmp/fake/endack
 *                      written, the exit only once /tmp/fake/exitgo exists (an EOF the owner can read while
 *                      the child cannot be reaped yet: the kernel's own window between the two, held open)
 *   latefail MM        the first check passes, then op 0's next check site fails with MM (CLOSE_SRC for
 *                      a read, OPEN_BACK for a write, MKDIR for a mkdir; END 13, exit 13)
 *   exit N             exits N, no record
 *   hold127            no record; writes /tmp/fake/endack, waits for /tmp/fake/release, exits 127 (an exec
 *                      failure the owner processes only when the test lets it)
 *   unknown            the first write op: INTENT, its rename (R1, or R2 for a new target) fails, END 10
 *   holdunknown        hold, then as unknown
 *   failed             the first write op ends 14 after STAGED
 *   restored           the first write op: INTENT (R1), R2 fails, rolled back: END 15
 *   die_before_intent / die_after_intent   the first write op stops there and the process kills itself
 *   die                a read or load op kills the process after its BEGIN (and the run's P_PROBE): a child
 *                      that dies mid-op, no END, no exit status of its own
 *   holdlatefail MM    hold, then latefail MM (the attachment changes while the tool waits)
 *   noprobe            as ok without the P_PROBE record          gap   as ok with record 1 skipped
 *   nobegin            as ok without any P_BEGIN               noreplaced   writes end 0 without P_REPLACED
 *   badrc              the first op's P_END carries class 77   skiplast     exit 0 after the first op only
 *   gap2               as ok with op 1's P_BEGIN skipped       closehold    records, close fd 3, then hold
 *   raw EXIT R...      writes the records R (phase.op.call.rc.aux, decimal or 0x..) in order, exits EXIT
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>
#include "platform/store/ufs_abi.h"
#include "platform/store/ufs_grammar.h"

static uint32_t token;
static uint8_t n, cur_op;
static int skip_n = -1, no_probe, probed, no_begin, no_replaced, gap2;
static void rec(uint8_t phase, uint8_t call, int32_t rc, uint32_t aux) {
 struct ub_ufs_record r = {token, n, cur_op, phase, call, rc, aux};
 uint8_t b[16];
 if (phase == UB_UFS_P_PROBE && no_probe) return;
 if (phase == UB_UFS_P_BEGIN && no_begin) return;
 if (phase == UB_UFS_P_REPLACED && no_replaced) return;
 if (phase == UB_UFS_P_BEGIN && gap2 && cur_op == 1) { n++; return; }   /* a lost record: a gap */
 ub_ufs_record_put(b, &r);
 if ((int)n == skip_n) { n++; return; }                  /* a lost record: a gap */
 if (write(3, b, 16) != 16) {}
 n++;
}
static int copy(const char *from, const char *to) {
 char buf[65536];
 int a = open(from, O_RDONLY), b;
 ssize_t k;
 if (a < 0) return -1;
 b = open(to, O_WRONLY | O_CREAT | O_TRUNC, 0600);
 if (b < 0) { close(a); return -1; }
 while ((k = read(a, buf, sizeof buf)) > 0) if (write(b, buf, (size_t)k) != k) { close(a); close(b); return -1; }
 close(a);
 return close(b);
}
static void stick_path(char *out, size_t cap, const char *p, const char *suffix) {
 snprintf(out, cap, "/tmp/fake/stick/%s%s", p + strlen(UB_UFS_STICK_PREFIX), suffix);
}
static void hold(void) { while (access("/tmp/fake/release", F_OK)) usleep(10000); }
static int late_exit;
/* lateprobefail: the exit code, returned only after fd 3 closed and /tmp/fake/exitgo appeared */
static int leave_late(int code) {
 FILE *ack;
 if (!late_exit) return code;
 close(3);
 ack = fopen("/tmp/fake/endack", "w");
 if (ack) fclose(ack);
 while (access("/tmp/fake/exitgo", F_OK)) usleep(10000);
 return code;
}
static uint8_t opcode(const char *op) {
 if (!strncmp(op, "probe", 5)) return UB_UFS_OP_PROBE;
 if (!strncmp(op, "read", 4)) return UB_UFS_OP_READ;
 if (!strncmp(op, "load", 4)) return UB_UFS_OP_LOAD;
 if (!strncmp(op, "write", 5)) return UB_UFS_OP_WRITE;
 return UB_UFS_OP_MKDIR;
}
int main(int argc, char **argv) {
 char plan[1024] = "ok", line[1024], word[32] = "ok", logline[1400];
 int count = 0, arg = 0, worst = 0, stop = 0, extra = 0;
 char mode;
 struct ub_ufs_media expect;
 FILE *f;
 /* which run is this */
 f = fopen("/tmp/fake/count", "r"); if (f) { if (fscanf(f, "%d", &count) != 1) count = 0; fclose(f); }
 f = fopen("/tmp/fake/count", "w"); if (f) { fprintf(f, "%d\n", count + 1); fclose(f); }
 f = fopen("/tmp/fake/plan", "r");
 if (f) { for (int i = 0; i <= count && fgets(line, sizeof line, f); i++) if (i == count) snprintf(plan, sizeof plan, "%s", line); fclose(f); }
 sscanf(plan, "%31s %d", word, &arg);
 /* what it inherited */
 {
  char l[128] = {0};
  struct stat st;
  int pipe3 = !fstat(3, &st) && S_ISFIFO(st.st_mode);
  ssize_t k = readlink("/proc/self/fd/4", l, sizeof l - 1);
  DIR *d = opendir("/proc/self/fd");
  struct dirent *e;
  while (d && (e = readdir(d))) { int fd = atoi(e->d_name); if (e->d_name[0] >= '0' && e->d_name[0] <= '9' && fd > 4 && fd != dirfd(d)) extra++; }
  if (d) closedir(d);
  snprintf(logline, sizeof logline, "run %d plan=%s fd3pipe=%d fd4=%s extra=%d argv:", count, word, pipe3, k > 0 ? l : "-", extra);
  for (int i = 1; i < argc; i++) { strncat(logline, " ", sizeof logline - strlen(logline) - 1); strncat(logline, argv[i], sizeof logline - strlen(logline) - 1); }
  f = fopen("/tmp/fake/log", "a"); if (f) { fprintf(f, "%s\n", logline); fclose(f); }
 }
 if (argc < 6) return 2;
 mode = argv[2][0];
 token = (uint32_t)strtoul(argv[3], 0, 16);
 {
  uint8_t raw[32];
  memset(&expect, 0, sizeof expect);
  if (!ub_ufs_hex_get(raw, argv[4])) ub_ufs_media_get(raw, &expect);
 }
 if (!strcmp(word, "raw")) {                             /* a scripted record stream */
  char *save = 0, *tok = strtok_r(plan, " \n", &save);
  tok = strtok_r(0, " \n", &save);                       /* EXIT */
  arg = tok ? (int)strtol(tok, 0, 0) : 0;
  while ((tok = strtok_r(0, " \n", &save))) {
   long v[5] = {0, 0, 0, 0, 0};
   char *p = tok;
   for (int k = 0; k < 5 && *p; k++) { v[k] = strtol(p, &p, 0); if (*p == '.') p++; }
   cur_op = (uint8_t)v[1];
   rec((uint8_t)v[0], (uint8_t)v[2], (int32_t)v[3], (uint32_t)v[4]);
  }
  return arg;
 }
 if (!strcmp(word, "exit")) return arg;
 if (!strcmp(word, "hold127")) {
  FILE *ack = fopen("/tmp/fake/endack", "w");
  if (ack) fclose(ack);
  hold();
  return 127;
 }
 if (!strcmp(word, "sleep")) usleep((useconds_t)arg * 1000u);
 if (!strcmp(word, "hold") || !strcmp(word, "holdunknown") || !strcmp(word, "holdprobefail") || !strcmp(word, "holdlatefail")) hold();
 if (!strcmp(word, "holdunknown")) snprintf(word, sizeof word, "unknown");
 if (!strcmp(word, "holdprobefail")) snprintf(word, sizeof word, "probefail");
 if (!strcmp(word, "lateprobefail")) { late_exit = 1; snprintf(word, sizeof word, "probefail"); }
 if (!strcmp(word, "holdlatefail")) snprintf(word, sizeof word, "latefail");
 if (!strcmp(word, "nobegin")) no_begin = 1;
 if (!strcmp(word, "noreplaced")) no_replaced = 1;
 if (!strcmp(word, "gap2")) gap2 = 1;
 if (!strcmp(word, "noprobe")) no_probe = 1;
 if (!strcmp(word, "gap")) skip_n = 1;
 for (int i = 5; i < argc && !stop;) {
  const char *op = argv[i];
  int bang = op[strlen(op) - 1] == '!', cls = 0;
  uint8_t code = opcode(op);
  char a[300], b[300];
  rec(UB_UFS_P_BEGIN, 0, 0, code);
  if (!probed) {
   if (!strcmp(word, "probefail")) { rec(UB_UFS_P_CHECK_FAIL, UB_UFS_GRAM_FIRST_CHECK[code], 0, (uint32_t)arg); rec(UB_UFS_P_END, 0, 13, 0); return leave_late(13); }
   if (mode == 'v' && code == UB_UFS_OP_PROBE) {
    int known = expect.flags & UB_UFS_ID_VOLUME;
    rec(UB_UFS_P_VOLUME, 0, (int32_t)(known ? expect.vol_lba : 2048u), known ? expect.vbr_digest : 0xabcdu);
   }
   if (mode == 'v') rec(UB_UFS_P_PROBE, UB_UFS_GRAM_FIRST_CHECK[code], UB_UFS_FS_FAT32, 1);   /* the op's first check */
   else rec(UB_UFS_P_PROBE, UB_UFS_GRAM_FIRST_CHECK[code], 0, 0);
   probed = 1;
   if (!strcmp(word, "latefail")) {                   /* the op's next check site (ufs_grammar.h) */
    uint8_t site = code == UB_UFS_OP_WRITE ? UB_UFS_C_OPEN_BACK : code == UB_UFS_OP_MKDIR ? UB_UFS_C_MKDIR : UB_UFS_C_CLOSE_SRC;
    rec(UB_UFS_P_CHECK_FAIL, site, 0, (uint32_t)arg); rec(UB_UFS_P_END, 0, 13, 0); return 13;
   }
  }
  if (code == UB_UFS_OP_PROBE) { i += 1; }
  else if (code == UB_UFS_OP_READ || code == UB_UFS_OP_LOAD) {
   if (!strcmp(word, "die")) kill(getpid(), SIGKILL);
   stick_path(a, sizeof a, argv[i + 1], "");
   if (!copy(a, argv[i + 2])) cls = 0;
   else {
    stick_path(b, sizeof b, argv[i + 1], ".old");
    if (code == UB_UFS_OP_LOAD && !access(b, F_OK)) {
     if (mode == 'v') { rec(UB_UFS_P_FROM_OLD, UB_UFS_C_OPEN_OLD, 0, 0); cls = copy(b, argv[i + 2]) ? 14 : 0; }
     else cls = 14;
    } else cls = 12;
   }
   i += 3;
  } else if (code == UB_UFS_OP_WRITE) {
   stick_path(b, sizeof b, argv[i + 2], "");
   if (access(argv[i + 1], F_OK)) cls = 14;              /* the RAM source is gone: W1a, 14 */
   else {
    int exists = !access(b, F_OK);
    rec(UB_UFS_P_STAGED, UB_UFS_C_CLOSE_BACK, 0, 0);
    if (!strcmp(word, "failed")) cls = 14;
    else if (!strcmp(word, "die_before_intent")) { kill(getpid(), SIGKILL); }
    else {
     uint8_t intent = exists || !strcmp(word, "restored") ? UB_UFS_C_RENAME_R1 : UB_UFS_C_RENAME_R2;
     rec(UB_UFS_P_REPLACE_INTENT, intent, 0, 0);
     if (!strcmp(word, "die_after_intent")) kill(getpid(), SIGKILL);
     if (!strcmp(word, "unknown")) { rec(UB_UFS_P_CALL_FAIL, intent, -1, 0); cls = 10; }   /* the intent's rename */
     else if (!strcmp(word, "restored")) { rec(UB_UFS_P_CALL_FAIL, UB_UFS_C_RENAME_R2, -1, 0); cls = 15; }
     else {
      cls = copy(argv[i + 1], b) ? 10 : 0;
      if (!cls) rec(UB_UFS_P_REPLACED, UB_UFS_C_RENAME_R2, 0, 0);
      else {                                             /* R2 failed; after R1 the rollback failed too */
       rec(UB_UFS_P_CALL_FAIL, UB_UFS_C_RENAME_R2, -1, 0);
       if (intent == UB_UFS_C_RENAME_R1) rec(UB_UFS_P_CALL_FAIL, UB_UFS_C_RENAME_BACK, -1, 0);
      }
     }
    }
   }
   i += 3;
  } else if (code == UB_UFS_OP_MKDIR) { stick_path(a, sizeof a, argv[i + 1], ""); mkdir(a, 0700); i += 2; }
  else return 2;
  rec(UB_UFS_P_END, 0, !strcmp(word, "badrc") && cur_op == 0 ? 77 : cls, 0);
  if (cls && cls != 12 && !worst) worst = cls;
  if (!strcmp(word, "skiplast")) return 0;
  if (!strcmp(word, "closehold") && i >= argc) { close(3); hold(); }
  if (cls == 10 || cls == 13 || cls == 15 || (bang && cls)) stop = 1;
  cur_op++;
 }
 if (!strcmp(word, "holdexit")) {                       /* the acknowledgment comes after the last record */
  FILE *ack = fopen("/tmp/fake/endack", "w");
  if (ack) fclose(ack);
  hold();
 }
 return worst;
}
