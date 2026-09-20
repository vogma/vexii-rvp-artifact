#include "audio_stream.h"
#include "console.h"

#ifndef AUDIO_EMIT_WAV
#define AUDIO_EMIT_WAV 0
#endif

void audio_stream_begin(audio_stream_t *stream, unsigned rate_hz)
{
    stream->rate_hz = rate_hz;
    stream->frames = 0;
    stream->sequence = 0;
    audio_crc32_init(&stream->crc);
#if AUDIO_EMIT_WAV
    puts_("AUDIO WAV rate="); putdec_(rate_hz);
    puts_(" channels=1 bits=16\n");
#endif
}

void audio_stream_block(audio_stream_t *stream,
                        const int16_t *samples, unsigned frames)
{
    audio_crc32_t block_crc;
    audio_crc32_init(&block_crc);
    audio_crc32_update(&block_crc, samples, frames * sizeof(*samples));
    audio_crc32_update(&stream->crc, samples, frames * sizeof(*samples));

#if AUDIO_EMIT_WAV
    puts_("AUDIO PCM seq="); putdec_(stream->sequence);
    puts_(" frames="); putdec_(frames);
    puts_(" crc="); puthex32_(audio_crc32_final(&block_crc));
    puts_(" words=");
    for (unsigned i = 0; i < frames; i += 2) {
        uint32_t word = (uint16_t)samples[i];
        if (i + 1 < frames)
            word |= (uint32_t)(uint16_t)samples[i + 1] << 16;
        puthex32_(word);
    }
    putc_('\n');
#else
    (void)block_crc;
#endif

    stream->frames += frames;
    stream->sequence++;
}

uint32_t audio_stream_end(audio_stream_t *stream)
{
    uint32_t crc = audio_crc32_final(&stream->crc);
#if AUDIO_EMIT_WAV
    puts_("AUDIO: DONE frames="); putdec_(stream->frames);
    puts_(" crc="); puthex32_(crc); putc_('\n');
#endif
    return crc;
}
