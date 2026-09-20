/* Incremental zlib-compatible CRC-32 for block-streamed stage outputs. */
#ifndef RVP_AUDIO_CRC32_H
#define RVP_AUDIO_CRC32_H

#include <stdint.h>

typedef struct {
    uint32_t state;
} audio_crc32_t;

void audio_crc32_init(audio_crc32_t *crc);
void audio_crc32_update(audio_crc32_t *crc, const void *data, unsigned len);
uint32_t audio_crc32_final(const audio_crc32_t *crc);

#endif /* RVP_AUDIO_CRC32_H */
