/* Framed PCM output for the Audio benchmark.
 *
 * Raw binary cannot share the benchmark UART safely with BENCH/CHECK text.
 * Instead each block is emitted as a self-checking ASCII packet; the host
 * reconstructs a standard WAV with host/extract_wav.py. The benchmark sentinel
 * remains the final line in the complete stream.
 *
 *   AUDIO WAV rate=<dec> channels=1 bits=16
 *   AUDIO PCM seq=<dec> frames=<dec> crc=<8hex> words=<8hex per 2 frames>
 *   AUDIO: DONE frames=<dec> crc=<8hex>
 *
 * `words` uses the console's proven 32-bit register-hex printer. Each token is
 * uint16(sample[2*i]) | uint32(uint16(sample[2*i+1])) << 16; the host converts
 * the word back to little-endian bytes. A final odd frame has a zero high half.
 */
#ifndef RVP_AUDIO_STREAM_H
#define RVP_AUDIO_STREAM_H

#include <stdint.h>
#include "audio_crc32.h"

typedef struct {
    unsigned rate_hz;
    unsigned frames;
    unsigned sequence;
    audio_crc32_t crc;
} audio_stream_t;

void audio_stream_begin(audio_stream_t *stream, unsigned rate_hz);
void audio_stream_block(audio_stream_t *stream,
                        const int16_t *samples, unsigned frames);
uint32_t audio_stream_end(audio_stream_t *stream);

#endif /* RVP_AUDIO_STREAM_H */
