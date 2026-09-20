/* Incremental zlib-compatible CRC-32 for the streamed stage/file acceptance.
 *
 * A copy of sw/audio/src/audio_crc32.{h,c} (~40 lines), kept app-local so the
 * validated audio tree stays untouched; sw/common/bench.h has the one-shot
 * crc32_() but no incremental form. */
#ifndef RVP_JPEG_CRC32_H
#define RVP_JPEG_CRC32_H

#include <stdint.h>

typedef struct {
    uint32_t state;
} jpeg_crc32_t;

void jpeg_crc32_init(jpeg_crc32_t *crc);
void jpeg_crc32_update(jpeg_crc32_t *crc, const void *data, unsigned len);
uint32_t jpeg_crc32_final(const jpeg_crc32_t *crc);

#endif /* RVP_JPEG_CRC32_H */
