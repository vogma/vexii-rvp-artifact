#include "audio_crc32.h"

void audio_crc32_init(audio_crc32_t *crc)
{
    crc->state = 0xffffffffu;
}

void audio_crc32_update(audio_crc32_t *crc, const void *data, unsigned len)
{
    static const uint32_t table[16] = {
        0x00000000u, 0x1db71064u, 0x3b6e20c8u, 0x26d930acu,
        0x76dc4190u, 0x6b6b51f4u, 0x4db26158u, 0x5005713cu,
        0xedb88320u, 0xf00f9344u, 0xd6d6a3e8u, 0xcb61b38cu,
        0x9b64c2b0u, 0x86d3d2d4u, 0xa00ae278u, 0xbdbdf21cu
    };
    const unsigned char *p = (const unsigned char *)data;
    uint32_t c = crc->state;
    while (len--) {
        c ^= *p++;
        c = (c >> 4) ^ table[c & 15u];
        c = (c >> 4) ^ table[c & 15u];
    }
    crc->state = c;
}

uint32_t audio_crc32_final(const audio_crc32_t *crc)
{
    return ~crc->state;
}
