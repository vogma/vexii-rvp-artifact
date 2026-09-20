/* Host build of the SAME JPEG stage sources the target runs (../src with
 * BENCH_IMPL_SCALAR and -DJPEG_HOST, ../data tables). Bit-exactness of the
 * fixed-point C is what makes these goldens transfer to every target variant
 * (../README.md).
 *
 *   ./jpeg_host golden           run the encode, write ../data/jpeg_golden.{h,c}
 *   ./jpeg_host jpg <out.jpg>    write the encoded file for eyeballing/decoding
 *   ./jpeg_host stats            per-stage range/honesty numbers
 *
 * -DJPEG_HOST makes jpeg_stream.c call the sink below instead of the target's
 * ASCII packet printer; everything upstream of it -- including the file CRC
 * and byte count -- is the same code the target executes.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "huffman.h"
#include "jpeg.h"
#include "jpeg_crc32.h"
#include "jpeg_input.h"
#include "jpeg_stream.h"

#define JPEG_OUT_CAP    8192u
#define JPEG_OUT_DRAIN  4096u

static unsigned char file_bytes[1u << 20];
static unsigned file_len;

void jpeg_stream_emit(jpeg_stream_t *s, const uint8_t *bytes, unsigned len)
{
    (void)s;
    if (file_len + len > sizeof(file_bytes)) {
        fprintf(stderr, "host file buffer overflow\n");
        exit(1);
    }
    memcpy(file_bytes + file_len, bytes, len);
    file_len += len;
}

typedef struct {
    uint32_t color_crc, dct_crc, quant_crc, file_crc;
    unsigned file_len;
    unsigned high_water;         /* largest buffer fill before a drain      */
    unsigned row_bytes_max;      /* largest entropy output for one MCU row  */
    int coef_peak;               /* largest |DCT coefficient| seen          */
    int quant_peak;              /* largest |quantised coefficient| seen    */
    unsigned nonzero, eob_blocks, zrl;
    unsigned dc_cat_max, ac_size_max;
    long ycc_min[3], ycc_max[3];
} result_t;

static jpeg_block_t ycc[JPEG_BLOCKS_PER_MCU] __attribute__((aligned(8)));
static jpeg_block_t coef[JPEG_BLOCKS_PER_MCU] __attribute__((aligned(8)));
static jpeg_block_t quant[JPEG_BLOCKS_PER_MCU] __attribute__((aligned(8)));
static uint8_t out_buf[JPEG_OUT_CAP];

static unsigned size_of(int v)
{
    unsigned n = 0;
    unsigned a = (unsigned)(v < 0 ? -v : v);
    while (a) { a >>= 1; n++; }
    return n;
}

static void collect(result_t *r, unsigned block)
{
    const unsigned plane = block < 4 ? 0 : block - 3;
    unsigned run = 0;
    for (unsigned k = 0; k < 64; k++) {
        const int c = coef[block][k];
        const int q = quant[block][k];
        if (ycc[block][k] < r->ycc_min[plane]) r->ycc_min[plane] = ycc[block][k];
        if (ycc[block][k] > r->ycc_max[plane]) r->ycc_max[plane] = ycc[block][k];
        if (abs(c) > r->coef_peak) r->coef_peak = abs(c);
        if (abs(q) > r->quant_peak) r->quant_peak = abs(q);
        if (q) r->nonzero++;
        if (k == 0) {
            if (size_of(q) > r->dc_cat_max) r->dc_cat_max = size_of(q);
            continue;
        }
        if (q == 0) {
            run++;
            continue;
        }
        while (run > 15) { r->zrl++; run -= 16; }
        if (size_of(q) > r->ac_size_max) r->ac_size_max = size_of(q);
        run = 0;
    }
    if (run) r->eob_blocks++;
}

static result_t run_pipeline(int with_stats)
{
    jpeg_crc32_t crc_color, crc_dct, crc_quant;
    jpeg_stream_t stream;
    jpeg_huff_t huff;
    result_t r;

    memset(&r, 0, sizeof(r));
    for (unsigned p = 0; p < 3; p++) { r.ycc_min[p] = 1 << 20; r.ycc_max[p] = -(1 << 20); }
    file_len = 0;

    jpeg_crc32_init(&crc_color);
    jpeg_crc32_init(&crc_dct);
    jpeg_crc32_init(&crc_quant);
    jpeg_stream_begin(&stream, out_buf, JPEG_OUT_CAP);
    jpeg_huffman_begin(&huff);
    jpeg_write_headers(&stream);
    jpeg_stream_flush(&stream);

    for (unsigned my = 0; my < JPEG_MCU_ROWS; my++) {
        const unsigned row_start = file_len;
        for (unsigned mx = 0; mx < JPEG_MCU_COLS; mx++) {
            const uint16_t *src = jpeg_input_rgb565
                                + (my * JPEG_MCU_H) * JPEG_WIDTH
                                + mx * JPEG_MCU_W;
            jpeg_color_mcu(src, ycc);
            jpeg_dct_mcu(ycc, coef);
            jpeg_quant_mcu(coef, quant);
            jpeg_huffman_mcu(&huff, &stream, quant);

            jpeg_crc32_update(&crc_color, ycc, sizeof(ycc));
            jpeg_crc32_update(&crc_dct, coef, sizeof(coef));
            jpeg_crc32_update(&crc_quant, quant, sizeof(quant));
            if (with_stats)
                for (unsigned b = 0; b < JPEG_BLOCKS_PER_MCU; b++)
                    collect(&r, b);
            if (stream.len >= JPEG_OUT_DRAIN)
                jpeg_stream_flush(&stream);
        }
        jpeg_stream_flush(&stream);
        if (file_len - row_start > r.row_bytes_max)
            r.row_bytes_max = file_len - row_start;
    }

    jpeg_huffman_end(&huff, &stream);
    jpeg_write_eoi(&stream);
    r.file_crc = jpeg_stream_end(&stream);
    r.color_crc = jpeg_crc32_final(&crc_color);
    r.dct_crc = jpeg_crc32_final(&crc_dct);
    r.quant_crc = jpeg_crc32_final(&crc_quant);
    r.file_len = stream.total;
    r.high_water = stream.high_water;

    if (stream.overflow) {
        fprintf(stderr, "output buffer overflowed by %u bytes\n", stream.overflow);
        exit(1);
    }
    if (r.file_len != file_len) {
        fprintf(stderr, "stream/sink byte-count mismatch: %u != %u\n",
                r.file_len, file_len);
        exit(1);
    }
    return r;
}

static int check_input(void)
{
    jpeg_crc32_t crc;
    jpeg_crc32_init(&crc);
    jpeg_crc32_update(&crc, jpeg_input_rgb565, sizeof(jpeg_input_rgb565));
    const uint32_t got = jpeg_crc32_final(&crc);
    if (got != jpeg_input_crc32) {
        fprintf(stderr, "input CRC mismatch: %08x != %08x\n", got, jpeg_input_crc32);
        return 1;
    }
    return 0;
}

static int write_golden(const result_t *r, const char *dir)
{
    char path[512];
    FILE *f;

    snprintf(path, sizeof(path), "%s/jpeg_golden.h", dir);
    f = fopen(path, "w");
    if (!f) { perror(path); return 1; }
    fprintf(f,
        "/* GENERATED by host/main_host.c (make -C host golden); do not edit. */\n"
        "#ifndef RVP_JPEG_GOLDEN_H\n#define RVP_JPEG_GOLDEN_H\n\n"
        "#include <stdint.h>\n\n"
        "extern const uint32_t jpeg_golden_color_crc;\n"
        "extern const uint32_t jpeg_golden_dct_crc;\n"
        "extern const uint32_t jpeg_golden_quant_crc;\n"
        "extern const uint32_t jpeg_golden_file_crc;\n"
        "extern const uint32_t jpeg_golden_file_bytes;\n\n"
        "#endif /* RVP_JPEG_GOLDEN_H */\n");
    fclose(f);

    snprintf(path, sizeof(path), "%s/jpeg_golden.c", dir);
    f = fopen(path, "w");
    if (!f) { perror(path); return 1; }
    fprintf(f,
        "/* GENERATED by host/main_host.c (make -C host golden); do not edit.\n"
        " * Host-scalar incremental CRCs of the per-MCU stage outputs (zlib\n"
        " * CRC-32 over the 6 int16[64] blocks in MCU interleave order,\n"
        " * little-endian), plus the complete .jpg byte stream, for input\n"
        " * crc32 %08x.\n"
        " * Regenerate after any data/ regeneration or numeric-contract change\n"
        " * in src/color.c, src/dct.c, src/quant.c or src/huffman.c.\n"
        " */\n"
        "#include \"jpeg_golden.h\"\n\n"
        "const uint32_t jpeg_golden_color_crc  = 0x%08xu;\n"
        "const uint32_t jpeg_golden_dct_crc    = 0x%08xu;\n"
        "const uint32_t jpeg_golden_quant_crc  = 0x%08xu;\n"
        "const uint32_t jpeg_golden_file_crc   = 0x%08xu;\n"
        "const uint32_t jpeg_golden_file_bytes = %uu;\n",
        jpeg_input_crc32, r->color_crc, r->dct_crc, r->quant_crc,
        r->file_crc, r->file_len);
    fclose(f);
    printf("golden: color=%08x dct=%08x quant=%08x file=%08x bytes=%u -> %s\n",
           r->color_crc, r->dct_crc, r->quant_crc, r->file_crc, r->file_len, dir);
    return 0;
}

static int write_jpg(const result_t *r, const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); return 1; }
    fwrite(file_bytes, 1, r->file_len, f);
    fclose(f);
    printf("wrote %s (%u bytes, crc32=%08x, %.2f bits/pixel)\n", path,
           r->file_len, r->file_crc, 8.0 * r->file_len / (double)JPEG_PIXELS);
    return 0;
}

static void stats(const result_t *r)
{
    static const char *plane[3] = { "Y", "Cb", "Cr" };
    for (unsigned p = 0; p < 3; p++)
        printf("%-3s range   [%4ld, %4ld]   (contract box +-128)\n",
               plane[p], r->ycc_min[p], r->ycc_max[p]);
    printf("dct     peak |coef| = %d   (generator bound %d, JPEG range %d)\n",
           r->coef_peak, 1024, JPEG_COEF_MAX);
    printf("quant   peak |q| = %d, DC category max = %u, AC size max = %u\n",
           r->quant_peak, r->dc_cat_max, r->ac_size_max);
    printf("entropy nonzero %u/%u coefficients (%.1f%%), %u blocks end in EOB "
           "(%.1f%%), %u ZRL\n",
           r->nonzero, JPEG_BLOCKS * 64u,
           100.0 * r->nonzero / (JPEG_BLOCKS * 64.0),
           r->eob_blocks, 100.0 * r->eob_blocks / (double)JPEG_BLOCKS, r->zrl);
    printf("output  %u bytes (%.2f bits/pixel), worst MCU row %u B, buffer "
           "high-water %u/%u B\n",
           r->file_len, 8.0 * r->file_len / (double)JPEG_PIXELS,
           r->row_bytes_max, r->high_water, JPEG_OUT_CAP);
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s golden | jpg <out.jpg> | stats\n", argv[0]);
        return 2;
    }
    if (check_input())
        return 1;
    const int want_stats = !strcmp(argv[1], "stats");
    result_t r = run_pipeline(want_stats);
    if (!strcmp(argv[1], "golden"))
        return write_golden(&r, "../data");
    if (!strcmp(argv[1], "jpg") && argc == 3)
        return write_jpg(&r, argv[2]);
    if (want_stats) {
        stats(&r);
        return 0;
    }
    fprintf(stderr, "unknown mode '%s'\n", argv[1]);
    return 2;
}
