/* Baseline sequential entropy coder and the JFIF marker segments.
 *
 * Per block: the DC difference against the per-component predictor as
 * (category, magnitude bits), then the 63 AC coefficients in zigzag order as
 * (run, size) symbols with ZRL for runs past 15 and EOB for a zero tail. The
 * Annex K code tables are expanded by the generator into (code, length) pairs
 * indexed by symbol, so encoding a symbol is one table read.
 *
 * This file is compiled from the SAME source in every IMPL -- it contains zero
 * draft-P opcodes by construction. That is the point: the app's headline
 * number is a real encoder, and the serial entropy stage is the Amdahl term
 * that the packed stages have to be measured against.
 */
#include "huffman.h"
#include "jpeg_tables.h"

void jpeg_huffman_begin(jpeg_huff_t *h)
{
    for (unsigned c = 0; c < JPEG_COMPONENTS; c++)
        h->dc_pred[c] = 0;
    jpeg_bits_init(&h->bits);
}

/* Magnitude bits for a non-zero coefficient: v for v > 0, v - 1 for v < 0,
 * taken modulo 2^size (T.81 Table F.1). */
static inline void put_value(jpeg_bits_t *b, jpeg_stream_t *s,
                             int32_t v, unsigned size)
{
    jpeg_bits_put(b, s, (uint32_t)(v < 0 ? v - 1 : v), size);
}

static void encode_block(jpeg_huff_t *h, jpeg_stream_t *s,
                         const int16_t *zz, unsigned comp, unsigned cls)
{
    const jpeg_huff_code_t *dc = jpeg_dc_code[cls];
    const jpeg_huff_code_t *ac = jpeg_ac_code[cls];
    jpeg_bits_t *b = &h->bits;
    const int32_t diff = zz[0] - h->dc_pred[comp];
    unsigned run = 0;

    h->dc_pred[comp] = zz[0];

    if (diff == 0) {
        jpeg_bits_put(b, s, dc[0].code, dc[0].len);
    } else {
        const unsigned size = jpeg_bits_size(diff);
        jpeg_bits_put(b, s, dc[size].code, dc[size].len);
        put_value(b, s, diff, size);
    }

    for (unsigned k = 1; k < 64; k++) {
        const int32_t v = zz[k];
        unsigned size;
        if (v == 0) {
            run++;
            continue;
        }
        while (run > 15u) {
            jpeg_bits_put(b, s, ac[0xf0].code, ac[0xf0].len);   /* ZRL */
            run -= 16u;
        }
        size = jpeg_bits_size(v);
        jpeg_bits_put(b, s, ac[(run << 4) | size].code,
                      ac[(run << 4) | size].len);
        put_value(b, s, v, size);
        run = 0;
    }
    if (run)
        jpeg_bits_put(b, s, ac[0x00].code, ac[0x00].len);       /* EOB */
}

void jpeg_huffman_mcu(jpeg_huff_t *h, jpeg_stream_t *s,
                      const jpeg_block_t blocks[JPEG_BLOCKS_PER_MCU])
{
    /* Y00 Y01 Y10 Y11 use component 0 and the luma tables; Cb and Cr use
     * components 1/2 and the chroma tables. */
    for (unsigned b = 0; b < JPEG_BLOCKS_PER_MCU; b++) {
        const unsigned comp = (b < 4u) ? 0u : (b - 3u);
        const unsigned cls = (b < 4u) ? 0u : 1u;
        encode_block(h, s, blocks[b], comp, cls);
    }
}

void jpeg_huffman_end(jpeg_huff_t *h, jpeg_stream_t *s)
{
    jpeg_bits_flush(&h->bits, s);
}

/* --- marker segments -------------------------------------------------------- */

#define M_SOI  0xffd8u
#define M_EOI  0xffd9u
#define M_SOF0 0xffc0u
#define M_DHT  0xffc4u
#define M_DQT  0xffdbu
#define M_SOS  0xffdau
#define M_APP0 0xffe0u

static void write_dqt(jpeg_stream_t *s)
{
    /* One segment carrying both 8-bit tables, values in ZIGZAG order. */
    jpeg_stream_put16(s, M_DQT);
    jpeg_stream_put16(s, 2u + JPEG_QUANT_TABLES * (1u + 64u));
    for (unsigned t = 0; t < JPEG_QUANT_TABLES; t++) {
        jpeg_stream_put(s, t);                    /* Pq = 0 (8 bit), Tq = t */
        for (unsigned k = 0; k < 64; k++)
            jpeg_stream_put(s, jpeg_quant[t][jpeg_zigzag[k]]);
    }
}

static void write_dht_table(jpeg_stream_t *s, unsigned tc, unsigned th,
                            const uint8_t *bits, const uint8_t *vals,
                            unsigned nvals)
{
    jpeg_stream_put16(s, M_DHT);
    jpeg_stream_put16(s, 2u + 1u + 16u + nvals);
    jpeg_stream_put(s, (tc << 4) | th);
    jpeg_stream_write(s, bits, 16u);
    jpeg_stream_write(s, vals, nvals);
}

void jpeg_write_headers(jpeg_stream_t *s)
{
    jpeg_stream_put16(s, M_SOI);

    /* APP0 / JFIF 1.01, no density information, no thumbnail. */
    jpeg_stream_put16(s, M_APP0);
    jpeg_stream_put16(s, 16u);
    jpeg_stream_put(s, 'J'); jpeg_stream_put(s, 'F');
    jpeg_stream_put(s, 'I'); jpeg_stream_put(s, 'F');
    jpeg_stream_put(s, 0u);
    jpeg_stream_put(s, 1u); jpeg_stream_put(s, 1u);   /* version 1.01      */
    jpeg_stream_put(s, 0u);                           /* units: aspect only */
    jpeg_stream_put16(s, 1u); jpeg_stream_put16(s, 1u);
    jpeg_stream_put(s, 0u); jpeg_stream_put(s, 0u);   /* no thumbnail       */

    write_dqt(s);

    /* SOF0: baseline DCT, 8-bit, 3 components, 4:2:0 (luma 2x2 sampling). */
    jpeg_stream_put16(s, M_SOF0);
    jpeg_stream_put16(s, 8u + 3u * JPEG_COMPONENTS);
    jpeg_stream_put(s, 8u);
    jpeg_stream_put16(s, JPEG_HEIGHT);
    jpeg_stream_put16(s, JPEG_WIDTH);
    jpeg_stream_put(s, JPEG_COMPONENTS);
    jpeg_stream_put(s, 1u); jpeg_stream_put(s, 0x22u); jpeg_stream_put(s, 0u);
    jpeg_stream_put(s, 2u); jpeg_stream_put(s, 0x11u); jpeg_stream_put(s, 1u);
    jpeg_stream_put(s, 3u); jpeg_stream_put(s, 0x11u); jpeg_stream_put(s, 1u);

    for (unsigned c = 0; c < JPEG_HUFF_CLASSES; c++) {
        write_dht_table(s, 0u, c, jpeg_dc_bits[c], jpeg_dc_vals[c],
                        sizeof(jpeg_dc_vals[c]));
        write_dht_table(s, 1u, c, jpeg_ac_bits[c], jpeg_ac_vals[c],
                        sizeof(jpeg_ac_vals[c]));
    }

    /* SOS: single interleaved scan, Ss=0 Se=63 Ah=Al=0 (sequential). */
    jpeg_stream_put16(s, M_SOS);
    jpeg_stream_put16(s, 6u + 2u * JPEG_COMPONENTS);
    jpeg_stream_put(s, JPEG_COMPONENTS);
    jpeg_stream_put(s, 1u); jpeg_stream_put(s, 0x00u);
    jpeg_stream_put(s, 2u); jpeg_stream_put(s, 0x11u);
    jpeg_stream_put(s, 3u); jpeg_stream_put(s, 0x11u);
    jpeg_stream_put(s, 0u); jpeg_stream_put(s, 63u); jpeg_stream_put(s, 0u);
}

void jpeg_write_eoi(jpeg_stream_t *s)
{
    jpeg_stream_put16(s, M_EOI);
}
