# Host build of the same stage sources the target runs (../src, ../data).
# See main_host.c for the modes; ../README.md step 1/acceptance for why the
# host build exists (bit-exactness transfers full-test-set accuracy).
#
#   make            build kws_host
#   make golden     run the 4 baked utterances, write ../data/golden.c
#   make testset    cache/testset.bin from the pinned tarball (~150 MB)
#   make acc        full test-set accuracy (builds testset if needed)
#   make featacc    inference-only accuracy on float-reference features
#                   (isolates requant semantics from the Q15 front end)

CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra
CFLAGS += -I../src

SRCS = main_host.c ../src/mfcc.c ../src/dscnn.c \
       ../data/weights.c ../data/mfcc_tables.c ../data/utterances.c
HDRS = ../src/kws.h ../src/dscnn.h ../data/kws_model.h

kws_host: $(SRCS) $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(SRCS)

.PHONY: golden acc featacc testset clean

golden: kws_host
	./kws_host golden

cache/testset.bin: make_testset_bin.py export_data.py
	./.venv/bin/python make_testset_bin.py

testset: cache/testset.bin

acc: kws_host cache/testset.bin
	./kws_host acc cache/testset.bin

cache/ref_testset_feats.bin: ref_feat_acc.py export_data.py cache/testset.bin
	./.venv/bin/python ref_feat_acc.py

featacc: kws_host cache/ref_testset_feats.bin
	./kws_host featacc cache/ref_testset_feats.bin

clean:
	rm -f kws_host
