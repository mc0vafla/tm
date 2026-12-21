CC      ?= gcc
CFLAGS  ?= -O2 -Wall -Wextra -Wpedantic -std=gnu11 -pipe
LDFLAGS ?=
TARGET  := tm

.PHONY: all clean

all: $(TARGET)

$(TARGET): main.c
	$(CC) $(CFLAGS) -o $@ $< $(LDFLAGS)

clean:
	rm -f $(TARGET)
