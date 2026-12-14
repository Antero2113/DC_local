#define _POSIX_C_SOURCE 200809L            // включаем POSIX-функции (nanosleep, read/write и т.п.)

#include <errno.h>                         // коды ошибок errno (EINTR, EAGAIN, EWOULDBLOCK)
#include <string.h>                        // memcpy и прочее
#include <time.h>                          // struct timespec и nanosleep
#include <unistd.h>                        // read, write, close

#include "ipc.h"                           // структуры сообщений и прототипы IPC
#include "proc.h"                          // контекст процесса Proc и прототипы часов

#define WOULD_BLOCK (-2)                   // спец-код: в неблокирующем канале сейчас нет данных

static const struct timespec poll_delay = {0, 1000000L};  // пауза 1 мс между опросами каналов
static timestamp_t lamport_time = 0;                       // часы Лэмпорта процесса (стартуют с 0)

timestamp_t get_lamport_time(void)         // получить текущую отметку логического времени
{
    return lamport_time;                   // возвращаем текущее значение часов
}

void lamport_inc(void)                     // увеличить часы на 1 перед событием
{
    lamport_time++;                        // инкремент часов
}

static timestamp_t lamport_max(timestamp_t a, timestamp_t b)  // максимум из двух отметок
{
    return (a > b) ? a : b;                // возвращаем большее значение
}

static int write_full(int fd, const void *buf, size_t len)  // записать ровно len байт в канал
{
    const char *p = (const char *)buf;     // указатель на исходные байты
    size_t done = 0;                       // сколько байт уже записано

    while (done < len) {                   // пока не записан весь буфер
        ssize_t n = write(fd, p + done, len - done);  // одна попытка записи остатка
        if (n < 0) {                       // если системный вызов вернул ошибку
            if (errno == EINTR)            // прервано сигналом
                continue;                  // повторяем запись
            if (errno == EAGAIN || errno == EWOULDBLOCK) {  // канал переполнен (неблокирующий режим)
                nanosleep(&poll_delay, NULL);               // небольшая пауза
                continue;                                   // пробуем снова
            }
            return -1;                     // прочая ошибка — неудача
        }
        done += (size_t)n;                 // учитываем фактически записанные байты
    }
    return 0;                              // буфер записан полностью
}

static int read_full(int fd, void *buf, size_t len)  // прочитать ровно len байт из канала
{
    char *p = (char *)buf;                 // указатель на буфер приёма
    size_t done = 0;                       // сколько байт уже прочитано

    while (done < len) {                   // пока не прочитан весь буфер
        ssize_t n = read(fd, p + done, len - done);  // одна попытка чтения остатка
        if (n < 0) {                       // если системный вызов вернул ошибку
            if (errno == EINTR)            // прервано сигналом
                continue;                  // повторяем чтение
            if (errno == EAGAIN || errno == EWOULDBLOCK) {  // данных нет (неблокирующий режим)
                if (done == 0)             // если ещё ничего не прочитано
                    return WOULD_BLOCK;    // сообщаем «пока пусто»
                continue;                  // иначе дочитываем оставшиеся байты
            }
            return -1;                     // прочая ошибка — неудача
        }
        if (n == 0)                        // вернулся 0 — партнёр закрыл канал
            return (done == 0) ? 1 : -1;   // 1 — чистый EOF на границе, -1 — обрыв внутри сообщения
        done += (size_t)n;                 // учитываем фактически прочитанные байты
    }
    return 0;                              // буфер прочитан полностью
}

static int write_message(Proc *p, local_id dst, const Message *msg)  // записать сообщение процессу dst
{
    if (write_full(p->wr[dst], &msg->s_header, sizeof(msg->s_header)) != 0)  // пишем заголовок
        return -1;                         // ошибка записи заголовка
    if (msg->s_header.s_payload_len > 0 &&  // если у сообщения есть полезная нагрузка
        write_full(p->wr[dst], msg->s_payload,  // пишем payload
                   msg->s_header.s_payload_len) != 0)
        return -1;                         // ошибка записи payload
    return 0;                              // сообщение записано целиком
}

int send(void *self, local_id dst, const Message *msg)  // отправить сообщение процессу dst
{
    Proc *p = (Proc *)self;                // восстанавливаем контекст процесса

    if (p == NULL || msg == NULL)          // защита от нулевых указателей
        return -1;
    if (dst < 0 || dst >= (local_id)p->n || dst == p->id)  // проверка корректности адресата
        return -1;
    if (p->wr[dst] < 0)                    // если канал к dst не открыт
        return -1;

    return write_message(p, dst, msg);     // записываем сообщение (метку времени задал вызывающий)
}

int send_multicast(void *self, const Message *msg)  // групповая рассылка всем, кроме себя
{
    Proc *p = (Proc *)self;                // контекст процесса
    local_id dst;                          // индекс получателя

    if (p == NULL || msg == NULL)          // защита от нулевых указателей
        return -1;

    for (dst = 0; dst < (local_id)p->n; dst++) {  // перебираем все процессы
        if (dst == p->id)                  // себя пропускаем
            continue;
        if (write_message(p, dst, msg) != 0)  // шлём одну и ту же копию всем
            return -1;                     // при ошибке прекращаем рассылку
    }
    return 0;                              // успех
}

int receive(void *self, local_id from, Message *msg)  // принять сообщение от процесса from
{
    Proc *p = (Proc *)self;                // контекст процесса
    int r;                                 // результат внутренних операций

    if (p == NULL || msg == NULL)          // защита от нулевых указателей
        return -1;
    if (from < 0 || from >= (local_id)p->n || from == p->id)  // проверка отправителя
        return -1;
    if (p->rd[from] < 0)                   // канал от from не открыт
        return -1;

    for (;;) {                             // ждём заголовок сообщения
        r = read_full(p->rd[from], &msg->s_header, sizeof(msg->s_header));  // попытка чтения заголовка
        if (r == WOULD_BLOCK) {            // данных пока нет
            nanosleep(&poll_delay, NULL);  // пауза
            continue;                      // повтор
        }
        if (r != 0)                        // EOF или ошибка
            return -1;
        break;                             // заголовок получен
    }

    if (msg->s_header.s_magic != MESSAGE_MAGIC ||  // проверяем сигнатуру сообщения
        msg->s_header.s_payload_len > MAX_PAYLOAD_LEN)  // и допустимую длину payload
        return -1;

    lamport_time = lamport_max(lamport_time, msg->s_header.s_local_time) + 1;  // правило приёма Лэмпорта

    for (;;) {                             // читаем payload
        r = read_full(p->rd[from], msg->s_payload,  // попытка чтения payload
                      msg->s_header.s_payload_len);
        if (r == WOULD_BLOCK) {            // данных пока нет
            nanosleep(&poll_delay, NULL);  // пауза
            continue;                      // повтор
        }
        if (r != 0)                        // EOF или ошибка
            return -1;
        break;                             // payload получен
    }
    return 0;                              // сообщение принято целиком
}

int receive_any(void *self, Message *msg)  // принять сообщение от любого процесса
{
    Proc *p = (Proc *)self;                // контекст процесса

    if (p == NULL || msg == NULL)          // защита от нулевых указателей
        return -1;

    for (;;) {                             // крутим опрос, пока не получим сообщение
        local_id from;                     // индекс проверяемого отправителя

        for (from = 0; from < (local_id)p->n; from++) {  // по всем каналам
            int r;                         // результат чтения

            if (from == p->id || p->rd[from] < 0)  // свой канал и закрытые пропускаем
                continue;

            r = read_full(p->rd[from], &msg->s_header,  // пробуем прочитать заголовок
                          sizeof(msg->s_header));
            if (r == WOULD_BLOCK)          // в этом канале пусто
                continue;                  // проверяем следующий канал
            if (r == 1) {                  // партнёр закрыл канал (EOF на границе сообщения)
                close(p->rd[from]);        // закрываем дескриптор
                p->rd[from] = -1;          // помечаем канал недоступным
                continue;                  // проверяем следующий канал
            }
            if (r != 0)                    // ошибка чтения
                return -1;

            if (msg->s_header.s_magic != MESSAGE_MAGIC ||  // проверка сигнатуры
                msg->s_header.s_payload_len > MAX_PAYLOAD_LEN)  // и длины payload
                return -1;

            lamport_time =                 // правило приёма Лэмпорта
                lamport_max(lamport_time, msg->s_header.s_local_time) + 1;

            for (;;) {                     // дочитываем payload
                r = read_full(p->rd[from], msg->s_payload,  // попытка чтения
                              msg->s_header.s_payload_len);
                if (r == WOULD_BLOCK) {    // данных пока нет
                    nanosleep(&poll_delay, NULL);  // пауза
                    continue;              // повтор
                }
                if (r != 0)                // EOF или ошибка
                    return -1;
                break;                     // payload получен
            }

            p->last_from = from;           // запоминаем, от кого пришло сообщение
            return 0;                      // успех
        }
        nanosleep(&poll_delay, NULL);      // ни в одном канале нет данных — пауза и повтор
    }
}
