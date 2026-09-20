#include "jpeg_stream.h"
#include "jpeg.h"

#ifndef JPEG_EMIT_JPG
#define JPEG_EMIT_JPG 0
#endif

#if !defined(JPEG_HOST) && JPEG_EMIT_JPG
#include "console.h"
#define JPEG_PRINT 1
#else
#define JPEG_PRINT 0
#endif

void jpeg_stream_begin(jpeg_stream_t *s, uint8_t *buf, unsigned cap)
{
    s->buf = buf;
    s->cap = cap;
    s->len = 0;
    s->overflow = 0;
    s->high_water = 0;
    s->sequence = 0;
    s->total = 0;
    jpeg_crc32_init(&s->crc);
#if JPEG_PRINT
    /* Static geometry, not the file size: the length is only known after the
     * last MCU row, and it is what the DONE sentinel below carries. */
    puts_("JPEG FILE width="); putdec_(JPEG_WIDTH);
    puts_(" height=");         putdec_(JPEG_HEIGHT);
    puts_(" quality=");        putdec_(JPEG_QUALITY);
    putc_('\n');
#endif
}

void jpeg_stream_flush(jpeg_stream_t *s)
{
    if (s->len == 0)
        return;
    if (s->len > s->high_water)
        s->high_water = s->len;
    jpeg_crc32_update(&s->crc, s->buf, s->len);
    s->total += s->len;
    jpeg_stream_emit(s, s->buf, s->len);
    s->sequence++;
    s->len = 0;
}

uint32_t jpeg_stream_end(jpeg_stream_t *s)
{
    uint32_t crc;
    jpeg_stream_flush(s);
    crc = jpeg_crc32_final(&s->crc);
#if JPEG_PRINT
    puts_("JPEG: DONE bytes="); putdec_(s->total);
    puts_(" crc=");             puthex32_(crc);
    putc_('\n');
#endif
    return crc;
}

#ifndef JPEG_HOST
/* --- target sink: ASCII-hex packets on the shared BENCH console ------------ */

void jpeg_stream_emit(jpeg_stream_t *s, const uint8_t *bytes, unsigned len)
{
#if JPEG_PRINT
    jpeg_crc32_t packet;
    jpeg_crc32_init(&packet);
    jpeg_crc32_update(&packet, bytes, len);

    puts_("JPEG BIN seq="); putdec_(s->sequence);
    puts_(" bytes=");       putdec_(len);
    puts_(" crc=");         puthex32_(jpeg_crc32_final(&packet));
    puts_(" words=");
    /* Four stream bytes per little-endian word, through the console's proven
     * register-hex printer; a short tail pads with zeros and is trimmed by
     * bytes= on the host side. */
    for (unsigned i = 0; i < len; i += 4) {
        uint32_t word = bytes[i];
        if (i + 1 < len) word |= (uint32_t)bytes[i + 1] << 8;
        if (i + 2 < len) word |= (uint32_t)bytes[i + 2] << 16;
        if (i + 3 < len) word |= (uint32_t)bytes[i + 3] << 24;
        puthex32_(word);
    }
    putc_('\n');
#else
    (void)s; (void)bytes; (void)len;
#endif
}

#endif /* !JPEG_HOST */
