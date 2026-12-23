/* gunzip.c on streams zlib makes, whole and in pieces, and http_util.c's
 * use of it. */
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#include "check.h"
#include "../../components/gunzip.c"

typedef struct {
    char buf[70000];
    size_t len;
} got_t;

static bool take(void *ctx, const uint8_t *p, size_t n)
{
    got_t *g = ctx;
    if (g->len + n > sizeof(g->buf)) {
        return false;
    }
    memcpy(g->buf + g->len, p, n);
    g->len += n;
    return true;
}

static size_t pack(const char *in, size_t len, uint8_t *out, size_t cap, bool extras)
{
    z_stream s = { 0 };
    deflateInit2(&s, 9, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY);
    gz_header h = { .name = (Bytef *)"navn.json", .comment = (Bytef *)"hei", .extra = (Bytef *)"abcde",
                    .extra_len = 5, .hcrc = 1 };
    if (extras) {
        deflateSetHeader(&s, &h);
    }
    s.next_in = (Bytef *)in;
    s.avail_in = (uInt)len;
    s.next_out = out;
    s.avail_out = (uInt)cap;
    deflate(&s, Z_FINISH);
    const size_t n = cap - s.avail_out;
    deflateEnd(&s);
    return n;
}

static int feed(const uint8_t *in, size_t len, size_t piece, got_t *g)
{
    gunzip_t *z = gunzip_open();
    g->len = 0;
    int r = 0;
    for (size_t at = 0; at < len && r >= 0; at += piece) {
        r = gunzip_feed(z, in + at, len - at < piece ? len - at : piece, take, g);
    }
    gunzip_close(z);
    return r;
}

void test_gunzip(void)
{
    static char text[60000];
    static uint8_t gz[70000];
    static got_t g;
    for (size_t i = 0; i < sizeof(text); i++) {
        text[i] = (char)("{\"temp\": 1234567890}"[(i * i / 7) % 20]);
    }
    for (int extras = 0; extras < 2; extras++) {
        const size_t n = pack(text, sizeof(text), gz, sizeof(gz), extras);
        const size_t pieces[] = { 1, 7, 512, sizeof(gz) };
        for (size_t p = 0; p < 4; p++) {
            CHECK_INT(feed(gz, n, pieces[p], &g), 1);
            CHECK(g.len == sizeof(text) && memcmp(g.buf, text, g.len) == 0);
        }
        CHECK_INT(feed(gz, n / 2, 512, &g), 0); /* cut short: not ended */
        CHECK_INT(feed(gz, 5, 1, &g), 0);
    }
    CHECK_INT(feed((const uint8_t *)"{\"a\": 1}", 8, 8, &g), -1); /* not gzip */
    size_t n = pack(text, sizeof(text), gz, sizeof(gz), false);
    gz[3] = 0x80; /* a flag there is none of */
    CHECK_INT(feed(gz, n, 512, &g), -1);
    gz[3] = 0;
    memset(gz + 10, 0xFF, 40);
    CHECK_INT(feed(gz, n, 512, &g), -1);
}
