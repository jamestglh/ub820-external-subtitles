/* platform/os/sha256.h, the one SHA-256 of engage, its payloads and the pre-main loader: the FIPS 180-2
 * vectors (with one million 'a'), and the same digest whether a message is fed whole, byte by byte or in
 * random pieces (every length 0..1100, across the 55/56/64-byte padding edges). */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "platform/os/sha256.h"

static void digest(const void *p, size_t n, char out[65]) {
    struct ub_sha256 s;
    ub_sha256_init(&s);
    ub_sha256_feed(&s, p, n);
    ub_sha256_end(&s, out);
}

int main(void) {
    static const struct { const char *in, *out; } fips[] = {
        {"", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
        {"abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"},
        {"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"},
    };
    char a[65], b[65];
    for (size_t i = 0; i < sizeof fips / sizeof fips[0]; i++) {
        digest(fips[i].in, strlen(fips[i].in), a);
        assert(!strcmp(a, fips[i].out));
    }
    {
        static unsigned char m[1000];
        struct ub_sha256 s;
        memset(m, 'a', sizeof m);
        ub_sha256_init(&s);
        for (int i = 0; i < 1000; i++) ub_sha256_feed(&s, m, sizeof m);
        ub_sha256_end(&s, a);
        assert(!strcmp(a, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
    }
    static unsigned char data[1101];
    uint32_t x = 0x9e3779b9u;
    for (size_t i = 0; i < sizeof data; i++) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; data[i] = (unsigned char)x; }
    for (size_t len = 0; len < sizeof data; len++) {
        struct ub_sha256 s;
        digest(data, len, a);
        ub_sha256_init(&s);
        for (size_t i = 0; i < len; i++) ub_sha256_feed(&s, data + i, 1);
        ub_sha256_end(&s, b);
        assert(!strcmp(a, b));
        ub_sha256_init(&s);
        for (size_t off = 0; off < len;) {
            size_t k;
            x ^= x << 13; x ^= x >> 17; x ^= x << 5;
            k = 1 + x % 70;
            if (k > len - off) k = len - off;
            ub_sha256_feed(&s, data + off, k);
            off += k;
        }
        ub_sha256_end(&s, b);
        assert(!strcmp(a, b));
    }
    puts("sha256_test passed (FIPS 180-2 vectors, one million a, 1101 lengths whole = bytewise = random pieces)");
    return 0;
}
