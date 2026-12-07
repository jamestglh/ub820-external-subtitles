/* The blob lane (platform/bus/blob.c, blob_reap.c): tests B1-B8 of the bus test plan on the host
 * with ASan, UBSan and the alignment sanitizer. B5 runs the handoff by mutation through the real
 * server and client; B7 kills a real publisher process. */
#include "tests/platform/bus/bus_fixture.h"
#include "platform/bus/blob.h"
#include "platform/os/sha256.h"

static struct ub_bus_peer self_peer(void) {
 struct ub_bus_peer p = {UB_BUS_ROLE_DISPSRV, (uint32_t)getpid(), 0};
 ub_bus_proc_birth(p.pid, &p.birth);
 return p;
}
static void name_of(char *out, size_t n, const struct ub_bus_peer *p, const struct ub_bus_blob_ref *r) {
 int k = snprintf(out, n, "%s/%u.%u.", UB_BUS_BLOB_DIR, p->pid, (uint32_t)p->birth);
 for (int i = 0; i < 32; i++) k += snprintf(out + k, n - (size_t)k, "%02x", r->sha256[i]);
}
static int files(void) {
 DIR *d = opendir(UB_BUS_BLOB_DIR); struct dirent *e; int n = 0;
 if (!d) return -1;
 while ((e = readdir(d))) n += e->d_name[0] != '.' || !strncmp(e->d_name, ".tmp-", 5);
 closedir(d);
 return n;
}
static uint8_t doc[70000], back[70000];

static void b1_b4(void) {
 struct ub_bus_blob_ref r, refs[9]; struct ub_bus_peer me = self_peer(); char path[300];
 for (unsigned i = 0; i < sizeof doc; i++) doc[i] = (uint8_t)(i * 7u + 3u);
 CASE("B1 round trip");
 CHECK(ub_bus_blob_put(doc, 5000, &r) == 0 && r.size == 5000 && r.reserved == 0);
 struct ub_sha256 s; char hex[65]; ub_sha256_init(&s); ub_sha256_feed(&s, doc, 5000); ub_sha256_end(&s, hex);
 char mine[65]; for (int i = 0; i < 32; i++) snprintf(mine + 2 * i, 3, "%02x", r.sha256[i]);
 CHECK(!strcmp(hex, mine));
 name_of(path, sizeof path, &me, &r);
 struct stat st; CHECK(!stat(path, &st) && S_ISREG(st.st_mode) && (st.st_mode & 0777) == 0600 && st.st_size == 5000);
 CHECK(ub_bus_blob_get(&me, &r, back, sizeof back) == 5000 && !memcmp(back, doc, 5000));
 CASE("B2 a corrupted byte");
 int fd = open(path, O_RDWR); char c = 0x55; CHECK(fd >= 0 && pwrite(fd, &c, 1, 100) == 1); close(fd);
 CHECK(ub_bus_blob_get(&me, &r, back, sizeof back) == -1);
 ub_bus_blob_drop(&r);
 CHECK(stat(path, &st) && files() == 0);
 CASE("B3 eight distinct documents; a ninth refused until a drop; content held costs nothing");
 for (int i = 0; i < 8; i++) { doc[0] = (uint8_t)i; CHECK(ub_bus_blob_put(doc, 100, &refs[i]) == 0); }
 doc[0] = 8;
 CHECK(ub_bus_blob_put(doc, 100, &refs[8]) == -1 && files() == 8);
 doc[0] = 3; CHECK(ub_bus_blob_put(doc, 100, &r) == 0 && !memcmp(&r, &refs[3], sizeof r) && files() == 8);
 ub_bus_blob_drop(&refs[0]);
 doc[0] = 8; CHECK(ub_bus_blob_put(doc, 100, &refs[8]) == 0 && files() == 8);
 CASE("B4 above 64 KiB");
 CHECK(ub_bus_blob_put(doc, 65537, &r) == -1 && ub_bus_blob_put(doc, 0, &r) == -1 && files() == 8);
 for (int i = 1; i < 9; i++) ub_bus_blob_drop(&refs[i]);
 CHECK(files() == 1);   /* refs[3] was held twice */
 ub_bus_blob_drop(&refs[3]);
 CHECK(files() == 0);
}

static void b6_b8(void) {
 struct ub_bus_blob_ref a, b, look, l2; struct ub_bus_peer me = self_peer(); char path[300];
 CASE("B6 a topic's document replaced and dropped before the reader opens it");
 doc[0] = 'A'; CHECK(ub_bus_blob_put(doc, 3000, &a) == 0);
 doc[0] = 'B'; CHECK(ub_bus_blob_put(doc, 3000, &b) == 0);
 ub_bus_blob_drop(&a);
 CHECK(ub_bus_blob_get(&me, &a, back, sizeof back) == -1 && ub_bus_blob_get(&me, &b, back, sizeof back) == 3000);
 ub_bus_blob_drop(&b);
 CASE("B8 equal documents share one file; the last drop unlinks");
 doc[0] = 'L';
 CHECK(ub_bus_blob_put(doc, 12000, &look) == 0 && ub_bus_blob_put(doc, 12000, &l2) == 0 && !memcmp(&look, &l2, sizeof look) && files() == 1);
 ub_bus_blob_drop(&look);
 CHECK(ub_bus_blob_get(&me, &l2, back, sizeof back) == 12000);
 ub_bus_blob_drop(&l2);
 CHECK(files() == 0 && ub_bus_blob_get(&me, &look, back, sizeof back) == -1);
 CASE("B8 strict get");
 CHECK(ub_bus_blob_put(doc, 12000, &look) == 0);
 name_of(path, sizeof path, &me, &look);
 struct ub_bus_blob_ref bad = look; bad.reserved = 1;
 CHECK(ub_bus_blob_get(&me, &bad, back, sizeof back) == -1);
 bad = look; bad.size = 0; CHECK(ub_bus_blob_get(&me, &bad, back, sizeof back) == -1);
 CHECK(ub_bus_blob_get(&me, &look, back, 11999) == -1);                        /* above the caller's buffer */
 bad = look; bad.size = 65537; CHECK(ub_bus_blob_get(&me, &bad, back, sizeof back) == -1);
 chmod(path, 0644); CHECK(ub_bus_blob_get(&me, &look, back, sizeof back) == -1);
 chmod(path, 0600); CHECK(ub_bus_blob_get(&me, &look, back, sizeof back) == 12000);
 CHECK(truncate(path, 11999) == 0 && ub_bus_blob_get(&me, &look, back, sizeof back) == -1);
 unlink(path);
 CHECK(symlink("/etc/hostname", path) == 0 && ub_bus_blob_get(&me, &look, back, sizeof back) == -1);
 unlink(path);
 CHECK(mkdir(path, 0700) == 0 && ub_bus_blob_get(&me, &look, back, sizeof back) == -1);
 rmdir(path);
 CHECK(mkfifo(path, 0600) == 0 && ub_bus_blob_get(&me, &look, back, sizeof back) == -1);   /* never blocks */
 unlink(path);
 if (geteuid() == 0) {   /* a file of another uid (only where the test may chown) */
  int fd = open(path, O_CREAT | O_WRONLY, 0600); CHECK(write(fd, doc, 12000) == 12000); close(fd);
  CHECK(chown(path, 1, 1) == 0 && ub_bus_blob_get(&me, &look, back, sizeof back) == -1);
  unlink(path);
 }
 ub_bus_blob_drop(&look);
}

/* B5: a draft queued behind back-pressure survives until its ticket is final */
static int b5_busy = 1, b5_read;
static void h_b5(struct ub_bus_call *c) {
 uint16_t len; const uint8_t *b = ub_bus_call_body(c, &len);
 struct ub_bus_blob_ref r;
 if (b5_busy) { ub_bus_busy(c, 10000); return; }
 memcpy(r.sha256, b, 32); r.size = ub_bus_get32(b + 32); r.reserved = ub_bus_get32(b + 36);
 /* the receiver reads the whole document before it answers */
 b5_read = ub_bus_blob_get(ub_bus_call_peer(c), &r, back, sizeof back);
 if (b5_read > 0) ub_bus_done(c, 0, 0, 0); else ub_bus_refuse(c, 1);
}
static void b5(void) {
 struct fx_client f; struct ub_bus_blob_ref r; uint8_t body[40]; uint32_t t; char path[300]; struct ub_bus_peer me = self_peer();
 CASE("B5 a draft behind back-pressure: kept until its ticket is final, then dropped");
 fx_reset(); fx_servers[0] = &fx_srv;
 CHECK(fx_open_as(&fx_srv, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_ENGAGE) == 0);
 handler = h_b5;
 CHECK(fx_client_open(&f, UB_BUS_SVC_ENGAGE, UB_BUS_ROLE_DISPSRV, UB_BUS_ROLE_ENGAGE, 0) == 0);
 doc[0] = 'D'; CHECK(ub_bus_blob_put(doc, 9000, &r) == 0);
 name_of(path, sizeof path, &me, &r);
 memcpy(body, r.sha256, 32); ub_bus_put32(body + 32, r.size); ub_bus_put32(body + 36, 0);
 CHECK(ub_bus_mutate(&f.c, OP_DONE, body, 40, 0, 0, &t) == 0);
 struct stat st;
 for (int i = 0; i < 20; i++) {   /* 200 s of BUSY: the publisher holds the document */
  advance(10000);
  const struct ub_bus_outcome *o = fx_last(&f, t);
  if (o && o->state != UB_BUS_M_QUEUED && o->state != UB_BUS_M_SENT && o->state != UB_BUS_M_UNKNOWN) ub_bus_blob_drop(&r);
 }
 CHECK(!stat(path, &st) && fx_last(&f, t)->state == UB_BUS_M_QUEUED);
 b5_busy = 0;
 advance(10000);
 CHECK(b5_read == 9000 && fx_last(&f, t)->state == UB_BUS_M_DONE);
 if (b5_read != 9000) printf("  b5_read %d state %d\n", b5_read, fx_last(&f, t)->state);
 ub_bus_blob_drop(&r);   /* final: the publisher drops it */
 CHECK(stat(path, &st) != 0);
 fx_client_close(&f);
 ub_bus_server_close(&fx_srv); fx_servers[0] = 0;
}

/* B7: engage's reap */
static int pup[2], pdown[2];
static int publisher(void *arg) {
 struct ub_bus_blob_ref a, b; uint64_t birth; char tmp[300];
 (void)arg;
 bus_child_fds(pup[1], pdown[0]);
 doc[0] = 'X'; if (ub_bus_blob_put(doc, 1000, &a)) return 1;
 doc[0] = 'Y'; if (ub_bus_blob_put(doc, 1000, &b)) return 2;
 ub_bus_proc_birth((uint32_t)getpid(), &birth);
 snprintf(tmp, sizeof tmp, "%s/.tmp-%d.%u-0", UB_BUS_BLOB_DIR, (int)getpid(), (uint32_t)birth);
 int fd = open(tmp, O_CREAT | O_WRONLY | O_EXCL, 0600); if (fd < 0) return 3; close(fd);
 bus_signal(pup[1]);
 bus_await(pdown[0]);   /* killed here */
 return 0;
}
static int eio(uint32_t pid, uint64_t *b) { (void)pid; (void)b; return -1; }
static void b7(void) {
 struct ub_bus_blob_ref mine;
 CASE("B7 a dead publisher's documents and temporaries reaped; live ones kept; nothing on an inconclusive read");
 doc[0] = 'M'; CHECK(ub_bus_blob_put(doc, 500, &mine) == 0);
 CHECK(pipe(pup) == 0 && pipe(pdown) == 0);
 pid_t p = bus_fork(publisher, 0);
 CHECK(bus_await(pup[0]) == 0 && files() == 4);
 kill(p, SIGKILL); CHECK(bus_wait(p) == 128 + SIGKILL);
 /* a file of a previous engage incarnation: this pid with another birth */
 char old[300]; snprintf(old, sizeof old, "%s/%d.1.%064d", UB_BUS_BLOB_DIR, (int)getpid(), 0);
 int fd = open(old, O_CREAT | O_WRONLY, 0600); close(fd);
 char other[300]; snprintf(other, sizeof other, "%s/unrelated-name", UB_BUS_BLOB_DIR);
 fd = open(other, O_CREAT | O_WRONLY, 0600); close(fd);
 CHECK(files() == 6);
 ub_bus_test.proc_birth = eio;
 ub_bus_blob_reap();
 ub_bus_test.proc_birth = 0;
 CHECK(files() == 6);
 ub_bus_blob_reap();
 CHECK(files() == 2);   /* this process's own document and the name the reaper does not know */
 struct ub_bus_peer me = self_peer();
 CHECK(ub_bus_blob_get(&me, &mine, back, sizeof back) == 500);
 ub_bus_blob_drop(&mine); unlink(other);
 CHECK(files() == 0);
 close(pup[0]); close(pup[1]); close(pdown[0]); close(pdown[1]);
}

int main(void) {
 bus_test_setup();
 fx_servers[0] = 0;
 b1_b4();
 b6_b8();
 b5();
 b7();
 return bus_test_end("bus_blob_test", "B1-B8: round trip, corruption, 8 distinct documents with shared content, size limits, "
                     "handoff behind back-pressure, replaced topic documents, strict get, reap of dead publishers");
}
