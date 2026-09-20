/* Framed .jpg byte output (README section "Output streaming").
 *
 * The encoder never holds the whole file: entropy-coded bytes accumulate in a
 * small buffer that is drained at MCU-row boundaries (and whenever it passes
 * half capacity). Draining updates the file CRC, counts the bytes and hands
 * them to a platform sink:
 *
 *   target  jpeg_stream_emit() prints one ASCII-hex packet (jpeg_stream.c),
 *           and only when JPEG_EMIT_JPG=1 -- raw binary never shares the BENCH
 *           console, exactly like sw/audio's framed PCM;
 *   host    main_host.c defines jpeg_stream_emit() and writes the file.
 *
 * The CRC/counting path is therefore identical on both, which is what makes
 * the host `file_crc`/`file_bytes` goldens transferable. Draining happens
 * outside every measured region.
 */
#ifndef RVP_JPEG_STREAM_H
#define RVP_JPEG_STREAM_H

#include <stdint.h>
#include "jpeg_crc32.h"

typedef struct {
    uint8_t *buf;
    unsigned cap;
    unsigned len;
    unsigned overflow;     /* bytes that did not fit: a fatal acceptance CHECK */
    unsigned high_water;   /* largest fill seen, for the memory-budget record  */
    unsigned sequence;
    uint32_t total;        /* bytes handed to the sink so far                  */
    jpeg_crc32_t crc;
} jpeg_stream_t;

void jpeg_stream_begin(jpeg_stream_t *s, uint8_t *buf, unsigned cap);
void jpeg_stream_flush(jpeg_stream_t *s);
uint32_t jpeg_stream_end(jpeg_stream_t *s);

/* Platform sink; see the header comment. Called only from jpeg_stream_flush(),
 * never with len == 0. */
void jpeg_stream_emit(jpeg_stream_t *s, const uint8_t *bytes, unsigned len);

/* Hot path: one byte into the buffer. The capacity test is the runtime
 * assertion that the MCU-row worst case really fits (README memory budget). */
static inline void jpeg_stream_put(jpeg_stream_t *s, unsigned byte)
{
    if (s->len < s->cap)
        s->buf[s->len++] = (uint8_t)byte;
    else
        s->overflow++;
}

static inline void jpeg_stream_put16(jpeg_stream_t *s, unsigned value)
{
    jpeg_stream_put(s, (value >> 8) & 0xffu);       /* JPEG markers are big-endian */
    jpeg_stream_put(s, value & 0xffu);
}

static inline void jpeg_stream_write(jpeg_stream_t *s, const uint8_t *p,
                                     unsigned len)
{
    while (len--)
        jpeg_stream_put(s, *p++);
}

#endif /* RVP_JPEG_STREAM_H */
