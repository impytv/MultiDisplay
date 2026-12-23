#include <stdlib.h>

#include "gunzip.h"
#include "png_decode.h"

/* The header (RFC 1952): ten fixed bytes, then what the flags say. */
#define F_HCRC    0x02
#define F_EXTRA   0x04
#define F_NAME    0x08
#define F_COMMENT 0x10
#define F_UNKNOWN 0xE0

typedef enum { G_FIXED, G_EXTRA_LEN, G_EXTRA, G_NAME, G_COMMENT, G_HCRC, G_BODY } part_t;

struct gunzip {
    png_zs_t *z;
    part_t part;
    uint8_t flags;
    uint32_t n;     /* bytes seen of this part */
    uint32_t extra; /* the extra field's length */
};

gunzip_t *gunzip_open(void)
{
    gunzip_t *g = calloc(1, sizeof(*g));
    if (g != NULL && (g->z = png_zs_open(true)) == NULL) {
        free(g);
        g = NULL;
    }
    return g;
}

/* The first part from `p` on that the flags say is there. */
static part_t next_part(const gunzip_t *g, part_t p)
{
    if (p <= G_EXTRA_LEN && (g->flags & F_EXTRA)) {
        return G_EXTRA_LEN;
    }
    if (p <= G_NAME && (g->flags & F_NAME)) {
        return G_NAME;
    }
    if (p <= G_COMMENT && (g->flags & F_COMMENT)) {
        return G_COMMENT;
    }
    if (p <= G_HCRC && (g->flags & F_HCRC)) {
        return G_HCRC;
    }
    return G_BODY;
}

/* One byte of the header; false if it isn't gzip. */
static bool header_byte(gunzip_t *g, uint8_t b)
{
    static const uint8_t magic[3] = { 0x1F, 0x8B, 8 }; /* 8: deflate */
    const uint32_t i = g->n++;
    bool done = false;
    switch (g->part) {
    case G_FIXED:
        if (i < 3 && b != magic[i]) {
            return false;
        }
        if (i == 3) {
            g->flags = b;
            if (b & F_UNKNOWN) {
                return false;
            }
        }
        done = i == 9;
        break;
    case G_EXTRA_LEN:
        g->extra |= (uint32_t)b << (8 * i);
        done = i == 1;
        break;
    case G_EXTRA:
        done = i + 1 == g->extra;
        break;
    case G_NAME:
    case G_COMMENT:
        done = b == 0;
        break;
    case G_HCRC:
        done = i == 1;
        break;
    case G_BODY:
        break;
    }
    if (done) {
        g->n = 0;
        g->part = g->part == G_EXTRA_LEN && g->extra > 0 ? G_EXTRA
                : g->part <= G_EXTRA && g->part != G_FIXED ? next_part(g, G_NAME)
                                                            : next_part(g, (part_t)(g->part + 1));
    }
    return true;
}

int gunzip_feed(gunzip_t *g, const uint8_t *in, size_t len, bool (*out)(void *ctx, const uint8_t *p, size_t n),
                void *ctx)
{
    while (len > 0 && g->part != G_BODY) {
        if (!header_byte(g, *in)) {
            return -1;
        }
        in++;
        len--;
    }
    return g->part == G_BODY && len > 0 ? png_zs_feed(g->z, in, len, out, ctx) : 0;
}

void gunzip_close(gunzip_t *g)
{
    if (g != NULL) {
        png_zs_close(g->z);
        free(g);
    }
}
