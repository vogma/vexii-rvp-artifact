/* JPEG benchmark -- entry point.
 *
 * One baked QVGA RGB565 photograph through RGB->YCbCr (4:2:0) -> 8x8 DCT ->
 * quantise+zigzag -> Huffman, MCU by MCU, into a valid baseline .jpg
 * (README.md). Each stage is a measured region per MCU, accumulated over the
 * 300 MCUs and reported once; CRC bookkeeping, buffer draining and the marker
 * segments all stay outside the timed intervals.
 *
 * Acceptance: the input .rodata CRC, incremental per-stage CRCs against the
 * host goldens (data/jpeg_golden.c, generated from the SAME stage sources),
 * the complete file CRC and byte count, and the output-buffer overflow guard.
 */
#include "bench.h"
#include "huffman.h"
#include "jpeg.h"
#include "jpeg_crc32.h"
#include "jpeg_golden.h"
#include "jpeg_input.h"
#include "jpeg_stream.h"

/* Entropy bytes are streamed per MCU row and never stored whole. The buffer
 * holds a whole row's worst case with room to spare; jpeg_stream_put()'s
 * capacity test turns any surprise into a failed CHECK instead of a stray
 * write, and the drain threshold bounds the fill independently of content. */
#define JPEG_OUT_CAP    8192u
#define JPEG_OUT_DRAIN  4096u

static jpeg_block_t ycc[JPEG_BLOCKS_PER_MCU] __attribute__((aligned(8)));
static jpeg_block_t coef[JPEG_BLOCKS_PER_MCU] __attribute__((aligned(8)));
static jpeg_block_t quant[JPEG_BLOCKS_PER_MCU] __attribute__((aligned(8)));
static uint8_t out_buf[JPEG_OUT_CAP];

int main(void)
{
    bench_t b, tot_color, tot_dct, tot_quant, tot_huff, tot_all;
    jpeg_crc32_t crc_color, crc_dct, crc_quant;
    jpeg_stream_t stream;
    jpeg_huff_t huff;
    uint32_t file_crc;

    bench_banner();

    bench_reset(&tot_color);
    bench_reset(&tot_dct);
    bench_reset(&tot_quant);
    bench_reset(&tot_huff);
    bench_reset(&tot_all);
    jpeg_crc32_init(&crc_color);
    jpeg_crc32_init(&crc_dct);
    jpeg_crc32_init(&crc_quant);

    jpeg_stream_begin(&stream, out_buf, JPEG_OUT_CAP);
    jpeg_huffman_begin(&huff);
    jpeg_write_headers(&stream);
    jpeg_stream_flush(&stream);

    for (unsigned my = 0; my < JPEG_MCU_ROWS; my++) {
        for (unsigned mx = 0; mx < JPEG_MCU_COLS; mx++) {
            const uint16_t *src = jpeg_input_rgb565
                                + (my * JPEG_MCU_H) * JPEG_WIDTH
                                + mx * JPEG_MCU_W;

            bench_start(&b);
            jpeg_color_mcu(src, ycc);
            bench_stop(&b);
            bench_accumulate(&tot_color, &b);
            bench_accumulate(&tot_all, &b);

            bench_start(&b);
            jpeg_dct_mcu(ycc, coef);
            bench_stop(&b);
            bench_accumulate(&tot_dct, &b);
            bench_accumulate(&tot_all, &b);

            bench_start(&b);
            jpeg_quant_mcu(coef, quant);
            bench_stop(&b);
            bench_accumulate(&tot_quant, &b);
            bench_accumulate(&tot_all, &b);

            bench_start(&b);
            jpeg_huffman_mcu(&huff, &stream, quant);
            bench_stop(&b);
            bench_accumulate(&tot_huff, &b);
            bench_accumulate(&tot_all, &b);

            jpeg_crc32_update(&crc_color, ycc, sizeof(ycc));
            jpeg_crc32_update(&crc_dct, coef, sizeof(coef));
            jpeg_crc32_update(&crc_quant, quant, sizeof(quant));
            if (stream.len >= JPEG_OUT_DRAIN)
                jpeg_stream_flush(&stream);
        }
        jpeg_stream_flush(&stream);
    }

    jpeg_huffman_end(&huff, &stream);
    jpeg_write_eoi(&stream);
    file_crc = jpeg_stream_end(&stream);

    bench_report("rgb2ycbcr", &tot_color, JPEG_PIXELS);
    bench_report("dct", &tot_dct, JPEG_BLOCKS);
    bench_report("quant", &tot_quant, JPEG_BLOCKS);
    bench_report("huffman", &tot_huff, JPEG_BLOCKS);
    bench_report("total", &tot_all, JPEG_PIXELS);

    bench_check_crc("input", jpeg_input_rgb565, sizeof(jpeg_input_rgb565),
                    jpeg_input_crc32);
    bench_check_crc32("color", jpeg_crc32_final(&crc_color),
                      jpeg_golden_color_crc);
    bench_check_crc32("dct", jpeg_crc32_final(&crc_dct), jpeg_golden_dct_crc);
    bench_check_crc32("quant", jpeg_crc32_final(&crc_quant),
                      jpeg_golden_quant_crc);
    bench_check_crc32("file", file_crc, jpeg_golden_file_crc);
    bench_check_u32("file_bytes", stream.total, jpeg_golden_file_bytes);
    bench_check_u32("buf_overflow", stream.overflow, 0u);

    return bench_finish();
}
