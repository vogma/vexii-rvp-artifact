/* Entropy-coded bit packer with JPEG byte stuffing (T.81 F.1.2.3).
 *
 * Bits are pushed MSB-first into a 32-bit accumulator and drained a byte at a
 * time into the output stream; a 0xFF byte in entropy-coded data is followed
 * by a stuffed 0x00 so it can never be mistaken for a marker. The accumulator
 * never holds more than 7 + 16 bits, so no push can overflow it.
 *
 * This lives in a header because it is the innermost loop of the huffman
 * stage and must inline into it; the stage is scalar in every IMPL by design.
 */
#ifndef RVP_JPEG_BITS_H
#define RVP_JPEG_BITS_H

#include <stdint.h>
#include "jpeg_stream.h"

typedef struct {
    uint32_t acc;
    unsigned nbits;
} jpeg_bits_t;

static inline void jpeg_bits_init(jpeg_bits_t *b)
{
    b->acc = 0;
    b->nbits = 0;
}

static inline void jpeg_bits_put(jpeg_bits_t *b, jpeg_stream_t *s,
                                 uint32_t code, unsigned len)
{
    b->acc = (b->acc << len) | (code & ((1u << len) - 1u));
    b->nbits += len;
    while (b->nbits >= 8u) {
        unsigned byte;
        b->nbits -= 8u;
        byte = (b->acc >> b->nbits) & 0xffu;
        jpeg_stream_put(s, byte);
        if (byte == 0xffu)
            jpeg_stream_put(s, 0x00u);      /* byte stuffing */
    }
}

/* Pad the final partial byte with 1-bits (T.81 F.1.2.3) so the scan ends on a
 * byte boundary before EOI. */
static inline void jpeg_bits_flush(jpeg_bits_t *b, jpeg_stream_t *s)
{
    if (b->nbits) {
        const unsigned pad = 8u - b->nbits;
        jpeg_bits_put(b, s, (1u << pad) - 1u, pad);
    }
}

/* Magnitude category: the number of significant bits of |v|, v != 0. Zbb is in
 * -march, so this is one clz -- no loop, and nothing the packed extension is
 * asked to help with. */
static inline unsigned jpeg_bits_size(int32_t v)
{
    const uint32_t a = (uint32_t)(v < 0 ? -v : v);
    return 32u - (unsigned)__builtin_clz(a);
}

#endif /* RVP_JPEG_BITS_H */
