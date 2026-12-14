CC ?= clang
CFLAGS ?= -std=c99 -Wall -pedantic
LDLIBS = -L. -lruntime

SOURCES = ipc.c pa4.c

pa4: $(SOURCES) common.h ipc.h pa2345.h proc.h
	$(CC) $(CFLAGS) $(SOURCES) $(LDLIBS) -o pa4

clean:
	rm -f pa4 events.log pipes.log

.PHONY: clean
