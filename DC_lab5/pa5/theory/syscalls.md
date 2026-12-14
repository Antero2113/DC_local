# Шпаргалка: системные вызовы, функции и типы данных (лабораторные №4–№5)

Краткий справочник по всему, что используется в реализациях pa4 (алгоритм Лэмпорта) и pa5 (алгоритм Рикарта-Агравалы): системные вызовы, функции стандартных библиотек, типы данных и константы, с указанием заголовочного файла, сигнатуры, назначения и места применения.

---

## 1. Процессы

### `pid_t fork(void)`
- Заголовок: `<unistd.h>`, тип `pid_t` из `<sys/types.h>`.
- Создаёт копию текущего процесса (дочерний процесс).
- Возвращает: `0` — в дочернем процессе; `> 0` — pid ребёнка в родителе; `-1` — ошибка.
- В lab4/lab5: родитель в цикле `for (id = 1; id < n; id++)` порождает `X` детей. Внутри ребёнка запоминается `self.id = id` и выполняется `break`.
- Особенность: `libruntime.so` перехватывает `fork` и присваивает ребёнку внутренний `self_id` (равный порядковому номеру), а также инициализирует разделяемые структуры.

### `pid_t getpid(void)`
- Заголовок: `<unistd.h>`.
- Возвращает идентификатор текущего процесса.
- Применение: вывод `pid` в строке `log_started_fmt`.

### `pid_t getppid(void)`
- Заголовок: `<unistd.h>`.
- Возвращает идентификатор родительского процесса.
- Применение: вывод `parent` в строке `log_started_fmt`.

---

## 2. Неименованные каналы (pipe)

### `int pipe(int fd[2])`
- Заголовок: `<unistd.h>`.
- Создаёт однонаправленный канал: `fd[0]` — конец чтения, `fd[1]` — конец записи.
- Возвращает: `0` — успех, `-1` — ошибка.
- В lab4/lab5: создаётся по одному каналу на каждую упорядоченную пару процессов (полносвязная топология): `N·(N−1)` каналов. Матрицы `rd[dst][src]` и `wr[src][dst]` хранят соответствующие дескрипторы.

---

## 3. Управление файловыми дескрипторами

### `int fcntl(int fd, int cmd, ... /* int arg */)`
- Заголовок: `<fcntl.h>`.
- Управляет флагами дескриптора. Используется команда `F_SETFL` для установки флагов состояния файла.
- Ключевой флаг: `O_NONBLOCK` — неблокирующий режим ввода-вывода.
- Возвращает: `0`/значение — успех, `-1` — ошибка.
- В lab4/lab5: после `pipe()` оба конца переводятся в неблокирующий режим:
  `fcntl(fds[0], F_SETFL, O_NONBLOCK); fcntl(fds[1], F_SETFL, O_NONBLOCK);`

### `int close(int fd)`
- Заголовок: `<unistd.h>`.
- Закрывает файловый дескриптор.
- Возвращает: `0` — успех, `-1` — ошибка.
- В lab4/lab5: каждый процесс закрывает дескрипторы чужих каналов после `fork()`; в конце работы закрывает свои каналы (`close_channels`).

---

## 4. Ввод-вывод в дескрипторы

### `ssize_t read(int fd, void *buf, size_t count)`
- Заголовок: `<unistd.h>`; тип `ssize_t` из `<sys/types.h>`.
- Читает до `count` байт из `fd` в `buf`.
- Возвращает: `> 0` — число прочитанных байт; `0` — EOF (партнёр закрыл канал); `-1` — ошибка (`errno`).
- В неблокирующем режиме при отсутствии данных возвращает `-1` с `errno == EAGAIN`/`EWOULDBLOCK`.
- В lab4/lab5: используется в `read_full()` внутри `receive()`/`receive_any()`; сообщение читается по частям (сначала заголовок, затем payload).

### `ssize_t write(int fd, const void *buf, size_t count)`
- Заголовок: `<unistd.h>`.
- Записывает до `count` байт из `buf` в `fd`.
- Возвращает: `> 0` — число записанных байт; `-1` — ошибка (`errno`).
- В неблокирующем режиме при переполнении канала — `EAGAIN`/`EWOULDBLOCK`.
- В lab4/lab5: используется в `write_full()` внутри `send()`/`send_multicast()`; при `EAGAIN` делается пауза и повтор.

---

## 5. Ожидание завершения потомков

### `pid_t waitpid(pid_t pid, int *status, int options)`
- Заголовок: `<sys/wait.h>`.
- Ожидает завершения дочернего процесса с указанным `pid`; при `options == 0` блокирует до его завершения.
- Возвращает: pid завершившегося процесса; `-1` — ошибка (например, `EINTR`).
- В lab4/lab5: родитель после получения `DONE` от всех детей вызывает `waitpid()` для каждого ребёнка и корректно закрывает каналы.

---

## 6. Задержки

### `int nanosleep(const struct timespec *req, struct timespec *rem)`
- Заголовок: `<time.h>`.
- Приостанавливает выполнение на время `req`; `rem` может быть `NULL`.
- Возвращает: `0` — успех, `-1` — ошибка (например, прерывание сигналом).
- В lab4/lab5: `static const struct timespec poll_delay = {0, 1000000L};` — пауза 1 мс между опросами неблокирующих каналов (чтобы не «жечь» CPU).

### `struct timespec`
- Заголовок: `<time.h>`.
- Поля: `time_t tv_sec` (секунды), `long tv_nsec` (наносекунды).
- Применение: задание интервала `poll_delay`.

---

## 7. Обработка ошибок

- `errno` — глобальная переменная с кодом последней ошибки; заголовок `<errno.h>`.
- `EINTR` — системный вызов прерван сигналом; в циклах чтения/записи/ожидания делается повтор.
- `EAGAIN`, `EWOULDBLOCK` — операция не может быть выполнена сейчас (неблокирующий режим); в `read_full`/`write_full` обрабатываются паузой и повтором.

---

## 8. Функции стандартного ввода-вывода (`<stdio.h>`)

| Функция | Назначение | Применение в lab4/lab5 |
|---|---|---|
| `FILE *fopen(const char *path, const char *mode)` | открыть файл | `fopen(events_log, "a")`, `fopen(pipes_log, "a")` |
| `int fclose(FILE *stream)` | закрыть файл | закрытие логов при завершении |
| `int fputs(const char *s, FILE *stream)` | записать строку | запись событий в stdout и `events.log` |
| `int fflush(FILE *stream)` | сбросить буфер | после каждой записи в лог/на терминал |
| `int vfprintf(FILE *stream, const char *fmt, va_list ap)` | форматированный вывод | `log_pipe()` пишет в `pipes.log` |
| `int vsnprintf(char *str, size_t size, const char *fmt, va_list ap)` | форматирование в буфер | `format_event()` формирует строку события |
| `int snprintf(char *str, size_t size, const char *fmt, ...)` | форматирование в буфер | `child_work()` формирует строку итерации |
| `int fprintf(FILE *stream, const char *fmt, ...)` | форматированный вывод | (в коде лабораторных не используется) |

---

## 9. Строки, память, числа (`<string.h>`, `<stdlib.h>`)

| Функция | Сигнатура | Назначение | Применение |
|---|---|---|---|
| `memcpy` | `void *memcpy(void *dst, const void *src, size_t n)` | копирование памяти | копирование payload в `init_message()` |
| `memset` | `void *memset(void *s, int c, size_t n)` | заполнение памяти | обнуление `Message`, массивов флагов |
| `strcmp` | `int strcmp(const char *a, const char *b)` | сравнение строк | разбор аргументов (`--mutexl`, `-p`) |
| `strtol` | `long strtol(const char *s, char **end, int base)` | строка → число | разбор числа процессов из `-p` |
| `strlen` | `size_t strlen(const char *s)` | длина строки | (используется косвенно) |

---

## 10. Переменное число аргументов (`<stdarg.h>`)

- `va_list ap` — список аргументов.
- `void va_start(va_list ap, last)` — инициализация списка после последнего именованного аргумента.
- `void va_end(va_list ap)` — завершение работы со списком.
- Применение: `format_event()` и `log_pipe()` — функции логирования с переменным числом аргументов.

---

## 11. Типы данных

### Базовые целочисленные (`<stdint.h>`, `<sys/types.h>`)

| Тип | Размер | Назначение |
|---|---|---|
| `int8_t` / `uint8_t` | 1 байт | знаковые/беззнаковые байты |
| `int16_t` / `uint16_t` | 2 байта | знаковые/беззнаковые 16-битные |
| `ssize_t` | — | результат `read`/`write` |
| `size_t` | — | размеры буферов |
| `pid_t` | — | идентификатор процесса |

### Типы из выданных заголовков (`ipc.h`, `pa2345.h`)

| Тип | Определение | Назначение |
|---|---|---|
| `local_id` | `int8_t` | локальный идентификатор процесса (0 — родитель, 1..X — дети) |
| `timestamp_t` | `int16_t` | отметка логического времени |
| `MessageType` | `enum` | типы сообщений: `STARTED`, `DONE`, `ACK`, `STOP`, `TRANSFER`, `BALANCE_HISTORY`, `CS_REQUEST`, `CS_REPLY`, `CS_RELEASE` |
| `MessageHeader` | `struct __attribute__((packed))` | `s_magic`, `s_payload_len`, `s_type`, `s_local_time` |
| `Message` | `struct __attribute__((packed))` | `MessageHeader s_header` + `char s_payload[MAX_PAYLOAD_LEN]` |
| `balance_t` | `int16_t` | денежный баланс (используется только в pa2/pa3) |

### Собственный тип (`proc.h`)

| Тип | Поля | Назначение |
|---|---|---|
| `Proc` | `id`, `n`, `rd[MAX_IDS]`, `wr[MAX_IDS]`, `last_from` | контекст процесса: идентификатор, число процессов, дескрипторы чтения/записи, отправитель последнего принятого сообщения |

---

## 12. Константы и макросы

| Имя | Источник | Значение/смысл |
|---|---|---|
| `_POSIX_C_SOURCE` | определение в начале `.c` | `200809L` — включает POSIX-функции |
| `MESSAGE_MAGIC` | `ipc.h` | `0xAFAF` — сигнатура сообщения |
| `MAX_MESSAGE_LEN` | `ipc.h` | `4096` — максимальная длина сообщения |
| `MAX_PAYLOAD_LEN` | `ipc.h` | `MAX_MESSAGE_LEN - sizeof(MessageHeader)` |
| `PARENT_ID` | `ipc.h` | `0` — идентификатор родителя |
| `MAX_PROCESS_ID` | `ipc.h` | `15` — максимальный локальный id |
| `MAX_IDS` | `proc.h` | `MAX_PROCESS_ID + 1` — размер массивов дескрипторов |
| `O_NONBLOCK` | `<fcntl.h>` | флаг неблокирующего режима |
| `F_SETFL` | `<fcntl.h>` | команда `fcntl` для установки флагов |
| `NULL` | `<stddef.h>` | нулевой указатель |
| `WOULD_BLOCK` | `ipc.c` (свой) | `-2` — «в канале нет данных сейчас» |
| `events_log`, `pipes_log` | `common.h` | имена файлов `events.log`, `pipes.log` |

---

## 13. Функции IPC и протокола (реализованы/предоставлены)

| Функция | Источник | Назначение |
|---|---|---|
| `int send(void *self, local_id dst, const Message *msg)` | реализовано | отправить сообщение процессу `dst` |
| `int send_multicast(void *self, const Message *msg)` | реализовано | разослать сообщение всем, кроме себя |
| `int receive(void *self, local_id from, Message *msg)` | реализовано | принять сообщение от процесса `from` |
| `int receive_any(void *self, Message *msg)` | реализовано | принять сообщение от любого процесса; запоминает `last_from` |
| `timestamp_t get_lamport_time(void)` | реализовано | текущее значение часов Лэмпорта |
| `void lamport_inc(void)` | реализовано | увеличить часы на 1 перед событием |
| `int request_cs(const void *self)` | реализовано | вход в критическую секцию |
| `int release_cs(const void *self)` | реализовано | выход из критической секции |
| `void print(const char *s)` | `libruntime.so` | вывод строки (пишет в поток `stderr`) |
| `timestamp_t get_physical_time(void)` | `libruntime.so` | физическое время (в lab4/5 не используется) |
| `void print_history(const AllHistory *h)` | `libruntime.so` | печать истории балансов (pa2/pa3) |

---

## 14. Мини-сводка «что где объявлено»

| Заголовок | Что даёт |
|---|---|
| `<unistd.h>` | `fork`, `pipe`, `close`, `read`, `write`, `getpid`, `getppid` |
| `<sys/types.h>` | `pid_t`, `ssize_t`, `size_t` |
| `<sys/wait.h>` | `waitpid` |
| `<fcntl.h>` | `fcntl`, `F_SETFL`, `O_NONBLOCK` |
| `<time.h>` | `nanosleep`, `struct timespec` |
| `<errno.h>` | `errno`, `EINTR`, `EAGAIN`, `EWOULDBLOCK` |
| `<stdio.h>` | `FILE`, `fopen`, `fclose`, `fputs`, `fflush`, `vfprintf`, `vsnprintf`, `snprintf` |
| `<stdlib.h>` | `strtol` |
| `<string.h>` | `memcpy`, `memset`, `strcmp`, `strlen` |
| `<stdarg.h>` | `va_list`, `va_start`, `va_end` |
| `<stdint.h>` | `int8_t`, `uint8_t`, `int16_t`, `uint16_t` |
| `ipc.h` | `local_id`, `timestamp_t`, `MessageType`, `MessageHeader`, `Message`, IPC-прототипы |
| `pa2345.h` | форматы логирования, `print`, `request_cs`, `release_cs` |
| `common.h` | имена лог-файлов |
| `proc.h` | `Proc`, `MAX_IDS`, прототипы часов |
