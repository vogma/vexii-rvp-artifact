/* Baseline entropy coder: DC prediction + AC run/size, Annex K tables.
 * Scalar in EVERY build (no P opcodes by construction) -- it is the honest
 * Amdahl term of the app's per-stage split. See huffman.c. */
#ifndef RVP_JPEG_HUFFMAN_H
#define RVP_JPEG_HUFFMAN_H

#include <stdint.h>
#include "jpeg.h"
#include "jpeg_bits.h"
#include "jpeg_stream.h"

typedef struct {
    int32_t dc_pred[JPEG_COMPONENTS];   /* per-component DC predictor */
    jpeg_bits_t bits;
} jpeg_huff_t;

void jpeg_huffman_begin(jpeg_huff_t *h);

/* One MCU: the 6 zigzag-ordered quantised blocks, in interleave order. */
void jpeg_huffman_mcu(jpeg_huff_t *h, jpeg_stream_t *s,
                      const jpeg_block_t blocks[JPEG_BLOCKS_PER_MCU]);

/* Pad the last partial byte; call once after the final MCU. */
void jpeg_huffman_end(jpeg_huff_t *h, jpeg_stream_t *s);

/* Marker segments (SOI .. SOS) and the trailing EOI. Emitted once, outside
 * every measured region. */
void jpeg_write_headers(jpeg_stream_t *s);
void jpeg_write_eoi(jpeg_stream_t *s);

#endif /* RVP_JPEG_HUFFMAN_H */
