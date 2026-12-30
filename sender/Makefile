CC      ?= gcc
CFLAGS  ?= -O2 -g -Wall -Wextra -std=gnu11
LDLIBS  := -ljack -lpthread -lm

all: guitar-monitor-tx tests/tone_src

guitar-monitor-tx: src/guitar-monitor-tx.c
	$(CC) $(CFLAGS) -o $@ $< $(LDLIBS)

tests/tone_src: tests/tone_src.c
	$(CC) $(CFLAGS) -o $@ $< $(LDLIBS)

test: all
	python3 tests/run_tests.py

clean:
	rm -f guitar-monitor-tx tests/tone_src
	rm -rf tests/out

.PHONY: all test clean
