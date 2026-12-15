# Simple Makefile for gcc/clang on Linux and MinGW on Windows.
# Usage: make            build library, applications and tests
#        make test       build and run the tests
#        make clean

CC      ?= gcc
CFLAGS  ?= -std=c99 -O2 -Wall -Wextra -pedantic
CPPFLAGS += -Iinclude
AR      ?= ar
BUILD   ?= build

ifeq ($(OS),Windows_NT)
  EXE      := .exe
  APP_LIBS := -lshell32 -Wl,--stack,8388608
else
  EXE      :=
  APP_LIBS :=
endif

LIB_SRC := src/prx_util.c src/prx_parse.c src/prx_match.c src/prx_replace.c
LIB_OBJ := $(patsubst src/%.c,$(BUILD)/%.o,$(LIB_SRC))
LIB     := $(BUILD)/libplainregex.a

PRX     := $(BUILD)/prx$(EXE)
RENAME  := $(BUILD)/plain-rename$(EXE)
TEST    := $(BUILD)/test_plain_regex$(EXE)

all: $(LIB) $(PRX) $(RENAME) $(TEST)

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/%.o: src/%.c src/prx_internal.h include/plain_regex.h | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

$(LIB): $(LIB_OBJ)
	$(AR) rcs $@ $^

$(PRX): apps/prx_cli.c apps/platform.c apps/platform.h $(LIB)
	$(CC) $(CPPFLAGS) $(CFLAGS) apps/prx_cli.c apps/platform.c $(LIB) $(APP_LIBS) -o $@

$(RENAME): apps/plain_rename.c apps/platform.c apps/platform.h $(LIB)
	$(CC) $(CPPFLAGS) $(CFLAGS) apps/plain_rename.c apps/platform.c $(LIB) $(APP_LIBS) -o $@

$(TEST): tests/test_plain_regex.c $(LIB)
	$(CC) $(CPPFLAGS) $(CFLAGS) tests/test_plain_regex.c $(LIB) -o $@

test: $(TEST)
	$(TEST)

clean:
	rm -rf $(BUILD)

.PHONY: all test clean
