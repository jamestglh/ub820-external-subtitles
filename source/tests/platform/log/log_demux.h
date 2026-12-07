/* The tests' reader of the one RAM log (platform/log/log.h): the byte demux of one channel, the grammar
 * the device tools' log demux follows (keep the lines whose envelope "<digits>.<digit> <channel>: " names the
 * channel, after optional spaces; strip exactly the envelope; no decoding). One copy for every test that
 * reads a channel back (log_lines_test, the engines' and the lifecycle's tests). */
#ifndef UB_TEST_LOG_DEMUX_H
#define UB_TEST_LOG_DEMUX_H
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* The length of the envelope of channel at p (n bytes of one line), or 0. */
static size_t ub_test_log_envelope(const char *p, size_t n, const char *channel) {
 size_t i = 0, c = strlen(channel);
 while (i < n && p[i] == ' ') i++;
 if (i >= n || p[i] < '0' || p[i] > '9') return 0;
 while (i < n && p[i] >= '0' && p[i] <= '9') i++;
 if (i + 2 > n || p[i] != '.' || p[i + 1] < '0' || p[i + 1] > '9') return 0;
 i += 2;
 if (i + 1 + c + 2 > n || p[i] != ' ' || memcmp(p + i + 1, channel, c) || p[i + 1 + c] != ':' || p[i + 2 + c] != ' ') return 0;
 return i + 3 + c;
}
/* The bytes of channel in log[0..n) into out (room for n bytes): their count. */
static size_t ub_test_log_demux(const char *log, size_t n, const char *channel, char *out) {
 size_t used = 0;
 for (size_t at = 0; at < n;) {
  const char *nl = memchr(log + at, '\n', n - at);
  size_t end = nl ? (size_t)(nl - log) + 1 : n, e = ub_test_log_envelope(log + at, end - at, channel);
  if (e) { memcpy(out + used, log + at + e, end - at - e); used += end - at - e; }
  at = end;
 }
 return used;
}
/* channel's bytes of the file at path (its first min(cap, 2 MiB) - 1 bytes), NUL-terminated: their count. */
static size_t ub_test_log_channel(const char *path, const char *channel, char *out, size_t cap) {
 static char raw[1 << 21];
 size_t n = 0, got, lim = (cap < sizeof raw ? cap : sizeof raw) - 1;
 ssize_t r;
 int fd = open(path, O_RDONLY | O_CLOEXEC);
 if (fd >= 0) {
  while (n < lim && (r = read(fd, raw + n, lim - n)) > 0) n += (size_t)r;
  close(fd);
 }
 got = ub_test_log_demux(raw, n, channel, out);
 out[got] = 0;
 return got;
}
/* The identity lines of payload in the log at path written by this process as proc (channel "<proc>[<pid>]",
 * body "Helper <version> build 0x<id> payload <payload>"): their count. */
static unsigned ub_test_log_identities(const char *path, const char *proc, const char *payload) {
 static char body[1 << 16];
 char channel[48], tail[96];
 unsigned k = 0;
 const char *p;
 snprintf(channel, sizeof channel, "%s[%d]", proc, (int)getpid());
 snprintf(tail, sizeof tail, " payload %s", payload);
 (void)ub_test_log_channel(path, channel, body, sizeof body);
 for (p = body; *p;) {
  const char *nl = strchr(p, '\n'), *end = nl ? nl : p + strlen(p);
  size_t n = (size_t)(end - p), t = strlen(tail);
  k += n > t && !strncmp(p, "Helper ", 7) && !memcmp(end - t, tail, t);
  p = nl ? nl + 1 : end;
 }
 return k;
}
#endif
