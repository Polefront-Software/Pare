# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Polefront Software
#
# Builds the Pare C library, the command-line tool and the C tests.
#
#   make              library and CLI (build/libcpare.a, build/pare)
#   make test         C tests and CLI tests
#   make test-flac    FLAC round trip through ffmpeg (needs ffmpeg)
#   make check-table  regenerate the cosine table and compare (needs python3)
#   make compilers    determinism vectors with gcc and clang, -O0 and -O3
#   make vectors      rewrite Tests/Vectors/determinism.txt (only on purpose)
#   make bench        Tools/bench.py (needs python3 and ffmpeg)
#
# -ffp-contract=off is required (Spec 11.2). Do not add -ffast-math.

CC      ?= cc
OPT     ?= -O2
WARN    ?= -Wall -Wextra
CFLAGS  ?=
PARE_CFLAGS = -std=c11 $(OPT) $(WARN) -ffp-contract=off $(CFLAGS)
INC     = -ISources/CPare/include -ITests/CPareTestSupport/include
BUILD   ?= build
PYTHON  ?= python3

LIB_SRC = Sources/CPare/pare_analysis.c Sources/CPare/pare_core.c \
          Sources/CPare/pare_encoder.c Sources/CPare/pare_chunk.c \
          Sources/CPare/pare_sha256.c Sources/CPare/pare_costab.c
LIB_HDR = Sources/CPare/include/pare.h Sources/CPare/pare_internal.h
CLI_SRC = Sources/pare-cli/main.c Sources/pare-cli/wav.c
SUP_SRC = Tests/CPareTestSupport/pare_test_support.c
SUP_HDR = Tests/CPareTestSupport/include/pare_test_support.h

LIB_OBJ = $(LIB_SRC:%.c=$(BUILD)/obj/%.o)
SUP_OBJ = $(SUP_SRC:%.c=$(BUILD)/obj/%.o)
WAV_OBJ = $(BUILD)/obj/Sources/pare-cli/wav.o

.PHONY: all test test-c test-cli test-flac check-table vectors compilers bench clean

all: $(BUILD)/libcpare.a $(BUILD)/pare

$(BUILD)/obj/%.o: %.c $(LIB_HDR) $(SUP_HDR) Sources/pare-cli/wav.h
	@mkdir -p $(dir $@)
	$(CC) $(PARE_CFLAGS) $(INC) -c $< -o $@

$(BUILD)/libcpare.a: $(LIB_OBJ)
	@mkdir -p $(BUILD)
	rm -f $@
	ar rcs $@ $^

$(BUILD)/pare: $(CLI_SRC:%.c=$(BUILD)/obj/%.o) $(BUILD)/libcpare.a
	$(CC) $(PARE_CFLAGS) -o $@ $^

$(BUILD)/pare-tests: $(BUILD)/obj/Tests/CTests/test_main.o $(SUP_OBJ) $(WAV_OBJ) $(BUILD)/libcpare.a
	$(CC) $(PARE_CFLAGS) -o $@ $^ -lm

$(BUILD)/pare-gen: $(BUILD)/obj/Tests/tools/pare_gen.o $(SUP_OBJ) $(WAV_OBJ) $(BUILD)/libcpare.a
	$(CC) $(PARE_CFLAGS) -o $@ $^

test: test-c test-cli

test-c: $(BUILD)/pare-tests
	./$(BUILD)/pare-tests Tests/Vectors/determinism.txt

test-cli: $(BUILD)/pare $(BUILD)/pare-gen
	sh Tests/cli_test.sh $(BUILD)

test-flac: $(BUILD)/pare $(BUILD)/pare-gen
	$(PYTHON) Tests/flac_roundtrip.py $(BUILD)

check-table:
	@mkdir -p $(BUILD)
	$(PYTHON) Tools/gen_costab.py $(BUILD)/pare_costab_check.c
	cmp $(BUILD)/pare_costab_check.c Sources/CPare/pare_costab.c && echo "cosine table matches its generator"

vectors: $(BUILD)/pare-tests
	./$(BUILD)/pare-tests --write-vectors Tests/Vectors/determinism.txt

# Build the vector check with other compilers and optimisation levels and
# compare against the same stored file (Spec 14.3: debug and release).
compilers:
	@for cc in gcc clang; do for opt in -O0 -O3; do \
	  echo "== $$cc $$opt"; \
	  $(MAKE) -s BUILD=$(BUILD)/$$cc$$opt CC=$$cc OPT=$$opt $(BUILD)/$$cc$$opt/pare-tests >/dev/null || exit 1; \
	  ./$(BUILD)/$$cc$$opt/pare-tests --vectors-only Tests/Vectors/determinism.txt || exit 1; \
	done; done

bench: $(BUILD)/pare $(BUILD)/pare-gen
	$(PYTHON) Tools/bench.py --build $(BUILD)

clean:
	rm -rf $(BUILD)
