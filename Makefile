CC      ?= gcc
CFLAGS  ?= -O2 -Wall -Wextra -Wpedantic -std=gnu11 -pipe
LDFLAGS ?=
TARGET  := tm
PREFIX  ?= /usr/local

ifeq ($(RELEASE),1)
    CFLAGS  += -O3 -flto -DNDEBUG
    LDFLAGS += -flto -s
endif

.PHONY: all debug release clean install uninstall size

all: $(TARGET)

$(TARGET): main.c
	$(CC) $(CFLAGS) -o $@ $< $(LDFLAGS)

debug: CFLAGS := -O0 -g3 -Wall -Wextra -std=gnu11 -fsanitize=address,undefined
debug: LDFLAGS := -fsanitize=address,undefined
debug: $(TARGET)

release:
	$(MAKE) clean
	$(MAKE) RELEASE=1

size: $(TARGET)
	@size $(TARGET)
	@ls -lh $(TARGET)

install: $(TARGET)
	install -d $(DESTDIR)$(PREFIX)/bin
	install -m 755 $(TARGET) $(DESTDIR)$(PREFIX)/bin/$(TARGET)

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/$(TARGET)

clean:
	rm -f $(TARGET)
