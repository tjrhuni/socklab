CC      := gcc
CFLAGS  := -std=c11 -D_GNU_SOURCE -Wall -Wextra -O2 -g -Iinclude
DEPFLAGS := -MMD -MP
LDLIBS  := -lncursesw -lpthread

BIN     := socklab
SRCS    := $(wildcard src/*.c src/*/*.c)
OBJS    := $(SRCS:src/%.c=build/%.o)

DEMO_SRCS := $(wildcard demo/*.c)
DEMO_BINS := $(DEMO_SRCS:demo/%.c=build/demo/%)

.PHONY: all demo clean

all: $(BIN)

$(BIN): $(OBJS)
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)

build/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(DEPFLAGS) -c -o $@ $<

demo: $(DEMO_BINS)

build/demo/%: demo/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(DEPFLAGS) -o $@ $< -lpthread

clean:
	rm -rf build $(BIN)

-include $(OBJS:.o=.d) $(DEMO_BINS:=.d)
