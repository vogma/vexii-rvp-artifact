# Host build of the same stage sources the target runs (../src, ../data).
# See main_host.c for the modes; ../README.md for why the host build exists
# (bit-exact fixed-point C makes the host goldens transfer to every variant).
#
#   make            build jpeg_host
#   make golden     encode the baked photo, write ../data/jpeg_golden.{h,c}
#   make jpg        write jpeg_host.jpg and validate it with extract_jpg.py
#   make stats      per-stage range / entropy / output-size sanity numbers
#   make check      selftests of both generators and the extractor

CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra
CFLAGS += -DBENCH_IMPL_SCALAR -DJPEG_HOST -I../src -I../data

# The optional Pillow decode check in extract_jpg.py wants an interpreter that
# has Pillow; prefer a local venv if one was made (see ../README.md), and fall
# back to the system python, where that check reports itself as skipped.
PYTHON ?= $(shell test -x .venv/bin/python && echo .venv/bin/python || echo python3)

SRCS = main_host.c ../src/color.c ../src/dct.c ../src/quant.c \
       ../src/huffman.c ../src/jpeg_stream.c ../src/jpeg_crc32.c \
       ../data/jpeg_input.c ../data/jpeg_tables.c
HDRS = ../src/jpeg.h ../src/jpeg_bits.h ../src/huffman.h \
       ../src/jpeg_stream.h ../src/jpeg_crc32.h \
       ../data/jpeg_input.h ../data/jpeg_tables.h

jpeg_host: $(SRCS) $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(SRCS) -lm

.PHONY: golden jpg stats check clean

golden: jpeg_host
	./jpeg_host golden

jpg: jpeg_host
	./jpeg_host jpg jpeg_host.jpg
	$(PYTHON) extract_jpg.py --check-file jpeg_host.jpg

stats: jpeg_host
	./jpeg_host stats

check:
	$(PYTHON) gen_tables.py --selftest
	$(PYTHON) prepare_input.py --selftest
	$(PYTHON) extract_jpg.py --selftest

clean:
	rm -f jpeg_host jpeg_host.jpg
