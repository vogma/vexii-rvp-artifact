# Host build of the same stage sources the target runs (../src, ../data).
# See main_host.c for the modes; ../README.md for why the host build exists
# (bit-exact fixed-point C makes the host goldens transfer to every variant).
#
#   make            build audio_host
#   make golden     run the baked second, write ../data/audio_golden.{h,c}
#   make wav        write audio_host.wav (listening check)
#   make stats      per-stage level/limiter-engagement sanity numbers

CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra
CFLAGS += -DBENCH_IMPL_SCALAR -I../src -I../data

SRCS = main_host.c ../src/eq.c ../src/resampler.c ../src/limiter.c \
       ../src/audio_crc32.c ../data/audio_input.c ../data/audio_coeffs.c
HDRS = ../src/audio.h ../src/audio_q15.h ../src/audio_crc32.h \
       ../data/audio_input.h ../data/audio_coeffs.h

audio_host: $(SRCS) $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(SRCS) -lm

.PHONY: golden wav stats clean

golden: audio_host
	./audio_host golden

wav: audio_host
	./audio_host wav audio_host.wav

stats: audio_host
	./audio_host stats

clean:
	rm -f audio_host audio_host.wav
