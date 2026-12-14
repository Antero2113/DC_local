CC ?= clang
CFLAGS ?= -std=c99 -Wall -pedantic
LDLIBS = -L. -lruntime

SOURCES = ipc.c pa5.c

pa5: $(SOURCES) common.h ipc.h pa2345.h proc.h
	$(CC) $(CFLAGS) $(SOURCES) $(LDLIBS) -o pa5

clean:
	rm -f pa5 events.log pipes.log

.PHONY: clean
