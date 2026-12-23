#ifndef _GUNZIP_H_
#define _GUNZIP_H_

/* A gzip-compressed HTTP reply ("Content-Encoding: gzip") unpacked as it
 * arrives: MET's forecasts are some 13 times smaller that way. The
 * inflating is png_decode.h's png_zs_* (the ROM's tinfl on the display). */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct gunzip gunzip_t;

/* NULL without memory (43 KB of PSRAM while it is open). */
gunzip_t *gunzip_open(void);

/* The next `len` bytes of the reply; what comes out is handed to out()
 * (false from it stops). 1 once the stream has ended, 0 for more, -1 if it
 * is broken. The checksum after the stream isn't checked: a reply cut
 * short never ends, and TLS sees to the rest. */
int gunzip_feed(gunzip_t *g, const uint8_t *in, size_t len, bool (*out)(void *ctx, const uint8_t *p, size_t n),
                void *ctx);

void gunzip_close(gunzip_t *g);

#endif
