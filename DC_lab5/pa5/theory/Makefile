CC ?= clang                                    # компилятор по умолчанию (можно переопределить: make CC=gcc)
CFLAGS ?= -std=c99 -Wall -pedantic             # флаги компиляции, как в задании
LDLIBS = -L. -lruntime                         # искать libruntime.so в текущем каталоге и линковать её

SOURCES = ipc.c pa5.c                          # исходники, реализованные в рамках работы

pa5: $(SOURCES) common.h ipc.h pa2345.h proc.h # цель: исполняемый файл и его зависимости (заголовки)
	$(CC) $(CFLAGS) $(SOURCES) $(LDLIBS) -o pa5  # команда сборки pa5

clean:                                         # цель очистки
	rm -f pa5 events.log pipes.log             # удаляем бинарник и лог-файлы

.PHONY: clean                                  # clean — это действие, а не файл
