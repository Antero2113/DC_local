#define _POSIX_C_SOURCE 200809L            // включаем POSIX-API (getopt, fork, pipe, waitpid и т.п.)

#include <errno.h>                         // errno (например, EINTR при waitpid)
#include <fcntl.h>                         // fcntl, F_SETFL, O_NONBLOCK
#include <stdarg.h>                        // va_list для функции логирования с переменным числом аргументов
#include <stdio.h>                         // snprintf, fopen, fputs, fflush
#include <stdlib.h>                        // strtol
#include <string.h>                        // strcmp, memset, memcpy
#include <sys/types.h>                     // pid_t
#include <sys/wait.h>                      // waitpid
#include <unistd.h>                        // getpid, getppid, close, fork, pipe

#include "common.h"                        // имена лог-файлов events.log / pipes.log
#include "ipc.h"                           // структуры сообщений и прототипы IPC
#include "pa2345.h"                        // форматы логирования и прототипы request_cs/release_cs/print
#include "proc.h"                          // контекст процесса Proc и прототипы часов

static FILE *events_log_file;              // файл событий events.log (общий для процесса)
static FILE *pipes_log_file;               // файл описания каналов pipes.log

static int g_mutexl = 0;                   // 1 — включён режим критической секции (--mutexl)
static int g_children = 0;                 // число дочерних процессов X (id 1..X)
static timestamp_t g_req_ts = 0;           // отметка Лэмпорта собственного текущего запроса (0 — нет)
static timestamp_t g_other_ts[MAX_IDS];    // очередь: отметка последнего запроса от каждого процесса
static int g_replies = 0;                  // сколько CS_REPLY получено для текущего запроса
static int g_replied[MAX_IDS];             // от кого уже получен CS_REPLY для текущего запроса
static int g_done[MAX_IDS];                // от кого уже получено DONE
static int g_done_count = 0;               // сколько DONE получено

static int format_event(char *buf, size_t size, const char *fmt, ...)  // сформировать и залогировать строку
{
    va_list ap;                            // список аргументов переменного числа
    int len;                               // длина получившейся строки

    va_start(ap, fmt);                     // начинаем разбор аргументов после fmt
    len = vsnprintf(buf, size, fmt, ap);   // форматируем строку в buf
    va_end(ap);                            // завершаем разбор

    if (len < 0)                           // ошибка форматирования
        return 0;                          // считаем длину нулевой
    if ((size_t)len >= size)               // строка обрезана буфером
        len = (int)size - 1;               // корректируем длину

    fputs(buf, stdout);                    // печатаем событие на терминал
    fflush(stdout);                        // сбрасываем буфер stdout
    if (events_log_file != NULL) {         // если файл событий открыт
        fputs(buf, events_log_file);       // пишем событие в events.log
        fflush(events_log_file);           // сбрасываем буфер файла
    }
    return len;                            // возвращаем длину строки (для payload)
}

static void log_pipe(const char *fmt, ...)  // записать строку в pipes.log
{
    va_list ap;                            // список аргументов

    if (pipes_log_file == NULL)            // если файл каналов не открыт
        return;                            // ничего не делаем

    va_start(ap, fmt);                     // начинаем разбор аргументов
    vfprintf(pipes_log_file, fmt, ap);     // печатаем в pipes.log
    va_end(ap);                            // завершаем разбор
    fflush(pipes_log_file);                // сбрасываем буфер
}

static void init_message(Message *msg, MessageType type, const void *payload,  // инициализировать сообщение
                         uint16_t payload_len, timestamp_t local_time)          // с длиной payload и отметкой
{
    memset(msg, 0, sizeof(*msg));          // обнуляем всю структуру сообщения
    msg->s_header.s_magic = MESSAGE_MAGIC; // проставляем сигнатуру
    msg->s_header.s_type = (int16_t)type;  // проставляем тип сообщения
    msg->s_header.s_local_time = local_time;  // проставляем отметку времени отправителя
    msg->s_header.s_payload_len = payload_len;  // проставляем длину полезной нагрузки
    if (payload != NULL && payload_len > 0)     // если payload не пуст
        memcpy(msg->s_payload, payload, payload_len);  // копируем payload в сообщение
}

static void cs_broadcast(Proc *self, Message *m)  // разослать CS-сообщение всем дочерним процессам
{
    local_id dst;                          // индекс получателя

    for (dst = 1; dst < (local_id)self->n; dst++) {  // перебираем только детей (id >= 1)
        if (dst == self->id)               // себя пропускаем
            continue;
        send(self, dst, m);                // отправляем сообщение процессу dst
    }
}

static void cs_reply(Proc *self, local_id dst)  // ответить CS_REPLY процессу dst
{
    Message m;                             // буфер сообщения

    lamport_inc();                         // увеличиваем часы перед отправкой (событие отправки)
    init_message(&m, CS_REPLY, NULL, 0, get_lamport_time());  // формируем пустое CS_REPLY с новой отметкой
    send(self, dst, &m);                   // отправляем ответ
}

static int can_enter(Proc *self)           // можно ли войти в критическую секцию
{
    local_id j;                            // индекс проверяемого процесса

    if (g_replies < g_children - 1)        // если не от всех остальных детей получен REPLY
        return 0;                          // входить нельзя
    for (j = 1; j < (local_id)self->n; j++) {  // просматриваем очередь запросов
        if (j == self->id)                 // свой запрос пропускаем
            continue;
        if (g_other_ts[j] != 0 &&          // если от j есть запрос
            (g_other_ts[j] < g_req_ts ||   // и он раньше по отметке
             (g_other_ts[j] == g_req_ts && j < self->id)))  // или отметки равны, но id меньше
            return 0;                      // значит, не мы первые — ждём
    }
    return 1;                              // все ответы получены и наш запрос минимальный
}

static void dispatch(Proc *self, Message *m, local_id from)  // обработка принятого сообщения
{
    switch (m->s_header.s_type) {          // смотрим тип сообщения
    case CS_REQUEST:                       // пришёл запрос на вход в КС
        g_other_ts[from] = m->s_header.s_local_time;  // запоминаем отметку запроса в очередь
        cs_reply(self, from);              // по алгоритму Лэмпорта отвечаем немедленно
        break;                             // выходим из switch
    case CS_REPLY:                         // пришёл ответ на наш запрос
        if (!g_replied[from]) {            // если ещё не учитывали ответ от from
            g_replied[from] = 1;           // помечаем, что ответ получен
            g_replies++;                   // увеличиваем счётчик ответов
        }
        break;                             // выходим из switch
    case CS_RELEASE:                       // процесс from вышел из КС
        g_other_ts[from] = 0;              // убираем его запрос из очереди
        break;                             // выходим из switch
    case DONE:                             // процесс from завершил полезную работу
        if (from != PARENT_ID && !g_done[from]) {  // если это ребёнок и ещё не учитывали
            g_done[from] = 1;              // помечаем получение DONE
            g_done_count++;                // увеличиваем счётчик DONE
        }
        break;                             // выходим из switch
    default:                               // прочие типы (например, STARTED) игнорируем
        break;                             // выходим из switch
    }
}

int request_cs(const void *selfv)          // вход в критическую секцию (алгоритм Лэмпорта)
{
    Proc *self = (Proc *)selfv;            // восстанавливаем контекст процесса

    if (!g_mutexl)                         // если режим КС выключен
        return 0;                          // ничего не делаем

    lamport_inc();                         // увеличиваем часы перед событием отправки запроса
    g_req_ts = get_lamport_time();         // запоминаем отметку собственного запроса
    g_replies = 0;                         // сбрасываем счётчик ответов
    memset(g_replied, 0, sizeof(g_replied));  // сбрасываем отметки о полученных ответах
    g_other_ts[self->id] = g_req_ts;       // ставим свой запрос в очередь

    {
        Message m;                         // буфер сообщения
        init_message(&m, CS_REQUEST, NULL, 0, g_req_ts);  // формируем CS_REQUEST с нашей отметкой
        cs_broadcast(self, &m);            // рассылаем запрос всем детям
    }

    while (!can_enter(self)) {             // пока условия входа не выполнены
        Message m;                         // буфер принятого сообщения
        if (receive_any(self, &m) != 0)    // принимаем любое сообщение
            return -1;                     // ошибка приёма
        dispatch(self, &m, self->last_from);  // обрабатываем его
    }
    return 0;                              // критическая секция доступна
}

int release_cs(const void *selfv)          // выход из критической секции
{
    Proc *self = (Proc *)selfv;            // восстанавливаем контекст процесса

    if (!g_mutexl)                         // если режим КС выключен
        return 0;                          // ничего не делаем

    g_other_ts[self->id] = 0;              // убираем свой запрос из очереди
    g_req_ts = 0;                          // обнуляем отметку своего запроса

    {
        Message m;                         // буфер сообщения
        lamport_inc();                     // увеличиваем часы перед событием отправки
        init_message(&m, CS_RELEASE, NULL, 0, get_lamport_time());  // формируем CS_RELEASE
        cs_broadcast(self, &m);            // сообщаем всем о выходе из КС
    }
    return 0;                              // успех
}

static int child_started_phase(Proc *self)  // фаза синхронизации запуска (STARTED)
{
    char buf[MAX_PAYLOAD_LEN];             // буфер для строки лога/payload
    Message msg;                           // буфер сообщения
    local_id from;                         // индекс отправителя
    int len;                               // длина строки

    lamport_inc();                         // увеличиваем часы перед отправкой STARTED
    len = format_event(buf, sizeof(buf), log_started_fmt,  // формируем и логируем строку STARTED
                       (int)get_lamport_time(), (int)self->id,  // отметка времени и id процесса
                       (int)getpid(), (int)getppid(), 0);  // pid, pid родителя и баланс (0 — нет баланса)
    init_message(&msg, STARTED, buf, (uint16_t)len, get_lamport_time());  // готовим сообщение STARTED
    if (send_multicast(self, &msg) != 0)   // рассылаем STARTED всем процессам
        return -1;                         // ошибка рассылки

    for (from = 1; from < (local_id)self->n; from++) {  // ждём STARTED от остальных детей
        Message reply;                     // буфер принятого сообщения
        if (from == self->id)              // свой процесс пропускаем
            continue;
        if (receive(self, from, &reply) != 0 ||  // принимаем сообщение от from
            reply.s_header.s_type != STARTED)    // и проверяем, что это STARTED
            return -1;                     // иначе ошибка
    }

    format_event(buf, sizeof(buf), log_received_all_started_fmt,  // логируем получение всех STARTED
                 (int)get_lamport_time(), (int)self->id);  // отметка времени и id
    return 0;                              // фаза завершена
}

static int child_work(Proc *self)          // полезная работа дочернего процесса
{
    char buf[MAX_PAYLOAD_LEN];             // буфер для строки вывода
    int total = (int)self->id * 5;         // всего итераций: N = id * 5
    int i;                                 // счётчик итераций

    for (i = 1; i <= total; i++) {         // выполняем total итераций (нумерация с 1)
        if (g_mutexl && request_cs(self) != 0)  // при --mutexl входим в критическую секцию
            return -1;                     // ошибка входа
        snprintf(buf, sizeof(buf), log_loop_operation_fmt,  // формируем строку итерации
                 (int)self->id, i, total);  // id процесса, номер итерации, всего итераций
        print(buf);                        // печатаем строку через библиотеку
        if (g_mutexl && release_cs(self) != 0)  // при --mutexl выходим из критической секции
            return -1;                     // ошибка выхода
    }
    return 0;                              // работа завершена
}

static int child_done_phase(Proc *self)    // фаза синхронизации завершения (DONE)
{
    char buf[MAX_PAYLOAD_LEN];             // буфер для строки лога/payload
    Message done;                          // буфер сообщения DONE
    int len;                               // длина строки

    lamport_inc();                         // увеличиваем часы перед отправкой DONE
    len = format_event(buf, sizeof(buf), log_done_fmt,  // формируем и логируем строку DONE
                       (int)get_lamport_time(), (int)self->id, 0);  // отметка времени, id, баланс 0
    init_message(&done, DONE, buf, (uint16_t)len, get_lamport_time());  // готовим сообщение DONE
    if (send_multicast(self, &done) != 0)  // рассылаем DONE всем процессам
        return -1;                         // ошибка рассылки

    while (g_done_count < g_children - 1) {  // пока не получили DONE от всех остальных детей
        Message m;                         // буфер принятого сообщения
        if (receive_any(self, &m) != 0)    // принимаем любое сообщение
            return -1;                     // ошибка приёма
        dispatch(self, &m, self->last_from);  // обрабатываем (в т.ч. отвечаем на CS_REQUEST)
    }

    format_event(buf, sizeof(buf), log_received_all_done_fmt,  // логируем получение всех DONE
                 (int)get_lamport_time(), (int)self->id);  // отметка времени и id
    return 0;                              // фаза завершена
}

static int parent_wait_started(Proc *self)  // родитель ждёт STARTED от всех детей
{
    local_id from;                         // индекс ребёнка

    for (from = 1; from < (local_id)self->n; from++) {  // по всем детям
        Message msg;                       // буфер сообщения
        if (receive(self, from, &msg) != 0 ||  // принимаем сообщение от from
            msg.s_header.s_type != STARTED)    // и проверяем тип
            return -1;                     // ошибка
    }
    return 0;                              // все STARTED получены
}

static int parent_wait_done(Proc *self)    // родитель ждёт DONE от всех детей
{
    local_id from;                         // индекс ребёнка

    for (from = 1; from < (local_id)self->n; from++) {  // по всем детям
        Message msg;                       // буфер сообщения
        if (receive(self, from, &msg) != 0 ||  // принимаем сообщение от from
            msg.s_header.s_type != DONE)       // и проверяем тип
            return -1;                     // ошибка
    }
    return 0;                              // все DONE получены
}

static void close_channels(Proc *self)     // закрыть все каналы процесса
{
    local_id peer;                         // индекс партнёра

    for (peer = 0; peer < (local_id)self->n; peer++) {  // по всем процессам
        if (self->rd[peer] >= 0)           // если открыт дескриптор чтения
            close(self->rd[peer]);         // закрываем его
        if (self->wr[peer] >= 0)           // если открыт дескриптор записи
            close(self->wr[peer]);         // закрываем его
        self->rd[peer] = -1;               // помечаем чтение как закрытое
        self->wr[peer] = -1;               // помечаем запись как закрытую
    }
}

int main(int argc, char **argv)            // точка входа программы
{
    long x = -1;                           // число дочерних процессов X (из -p)
    int i;                                 // индекс аргумента
    int is_child = 0;                      // признак дочернего процесса
    pid_t pids[MAX_IDS];                   // pid дочерних процессов
    int rd[MAX_IDS][MAX_IDS];              // матрица дескрипторов чтения rd[dst][src]
    int wr[MAX_IDS][MAX_IDS];              // матрица дескрипторов записи wr[src][dst]
    local_id n;                            // общее число процессов N = X + 1
    local_id id;                           // индекс процесса
    Proc self;                             // контекст текущего процесса

    for (i = 1; i < argc; i++) {           // разбираем аргументы командной строки
        if (strcmp(argv[i], "--mutexl") == 0)  // если включён режим критической секции
            g_mutexl = 1;                  // запоминаем это
        else if (strcmp(argv[i], "-p") == 0 && i + 1 < argc)  // если задано число детей
            x = strtol(argv[++i], NULL, 10);  // читаем X и переходим к следующему аргументу
    }

    if (x < 1 || x > MAX_PROCESS_ID)       // проверяем корректность X
        return 1;                          // ошибка аргументов

    n = (local_id)(x + 1);                 // общее число процессов
    g_children = (int)x;                   // запоминаем число детей

    events_log_file = fopen(events_log, "a");  // открываем events.log на дозапись
    pipes_log_file = fopen(pipes_log, "a");    // открываем pipes.log на дозапись

    for (id = 0; id < n; id++) {           // инициализируем матрицы дескрипторов
        local_id j;                        // индекс столбца
        for (j = 0; j < n; j++)            // по всем столбцам
            rd[id][j] = wr[id][j] = -1;    // значение -1 означает «канал отсутствует»
    }

    {
        local_id src;                      // индекс отправителя канала
        for (src = 0; src < n; src++) {    // по всем процессам-источникам
            local_id dst;                  // индекс получателя канала
            for (dst = 0; dst < n; dst++) {  // по всем процессам-получателям
                int fds[2];                // пара дескрипторов канала
                if (src == dst)            // канал в самого себя не нужен
                    continue;
                if (pipe(fds) != 0)        // создаём неименованный канал
                    return 1;              // ошибка создания канала
                fcntl(fds[0], F_SETFL, O_NONBLOCK);  // делаем конец чтения неблокирующим
                fcntl(fds[1], F_SETFL, O_NONBLOCK);  // делаем конец записи неблокирующим
                rd[dst][src] = fds[0];     // процесс dst читает от src из fds[0]
                wr[src][dst] = fds[1];     // процесс src пишет dst в fds[1]
                log_pipe("Pipe from %d to %d: read end fd %d, write end fd %d\n",  // пишем в pipes.log
                         (int)src, (int)dst, fds[0], fds[1]);  // параметры канала
            }
        }
    }

    memset(&self, 0, sizeof(self));        // обнуляем контекст процесса
    self.n = n;                            // записываем число процессов
    self.id = PARENT_ID;                   // по умолчанию это родитель (id 0)
    for (id = 0; id < n; id++)             // инициализируем массив pid
        pids[id] = 0;                      // нулями

    for (id = 1; id < n; id++) {           // создаём X дочерних процессов
        pid_t pid = fork();                // системный вызов fork
        if (pid < 0)                       // ошибка fork
            return 1;                      // завершаемся с ошибкой
        if (pid == 0) {                    // это дочерний процесс
            self.id = id;                  // присваиваем ему локальный id
            is_child = 1;                  // помечаем, что мы ребёнок
            break;                         // выходим из цикла создания
        }
        pids[id] = pid;                    // родитель запоминает pid ребёнка
    }

    {
        local_id owner;                    // индекс владельца каналов
        for (owner = 0; owner < n; owner++) {  // по всем владельцам
            local_id peer;                 // индекс партнёра
            for (peer = 0; peer < n; peer++) {  // по всем партнёрам
                if (owner == peer)         // диагональ пропускаем
                    continue;
                if (owner != self.id) {    // чужие каналы закрываем
                    if (rd[owner][peer] >= 0)  // если дескриптор чтения открыт
                        close(rd[owner][peer]);  // закрываем
                    if (wr[owner][peer] >= 0)  // если дескриптор записи открыт
                        close(wr[owner][peer]);  // закрываем
                    rd[owner][peer] = -1;  // помечаем как закрытый
                    wr[owner][peer] = -1;  // помечаем как закрытый
                }
            }
        }
    }

    for (id = 0; id < n; id++) {           // формируем рабочие массивы дескрипторов процесса
        self.rd[id] = (id == self.id) ? -1 : rd[self.id][id];  // читаем от партнёров
        self.wr[id] = (id == self.id) ? -1 : wr[self.id][id];  // пишем партнёрам
    }

    for (id = 0; id < n; id++) {           // логируем оставшиеся дескрипторы в pipes.log
        if (id != self.id && self.rd[id] >= 0)  // если оставлен канал чтения
            log_pipe("Process %d keeps read end fd %d for messages from process %d\n",  // строка лога
                     (int)self.id, self.rd[id], (int)id);  // процесс, дескриптор, отправитель
        if (id != self.id && self.wr[id] >= 0)  // если оставлен канал записи
            log_pipe("Process %d keeps write end fd %d for messages to process %d\n",  // строка лога
                     (int)self.id, self.wr[id], (int)id);  // процесс, дескриптор, получатель
    }

    if (is_child) {                        // ветка дочернего процесса
        int result = 0;                    // код возврата

        if (child_started_phase(&self) != 0)  // фаза STARTED
            result = 1;                    // ошибка фазы
        else if (child_work(&self) != 0)   // полезная работа с критической секцией
            result = 1;                    // ошибка работы
        else if (child_done_phase(&self) != 0)  // фаза DONE
            result = 1;                    // ошибка фазы

        close_channels(&self);             // закрываем каналы
        if (pipes_log_file != NULL)        // если открыт pipes.log
            fclose(pipes_log_file);        // закрываем его
        if (events_log_file != NULL)       // если открыт events.log
            fclose(events_log_file);       // закрываем его
        return result;                     // завершаем дочерний процесс
    } else {                               // ветка родителя
        int result = 0;                    // код возврата

        if (parent_wait_started(&self) != 0)  // ждём STARTED от всех детей
            result = 1;                    // ошибка ожидания
        else if (parent_wait_done(&self) != 0)  // ждём DONE от всех детей
            result = 1;                    // ошибка ожидания

        for (id = 1; id < n; id++) {       // дожидаемся завершения каждого ребёнка
            int status;                    // статус завершения
            while (waitpid(pids[id], &status, 0) != pids[id]) {  // вызываем waitpid
                if (errno != EINTR)        // если прервано не сигналом
                    break;                 // прекращаем ожидание
            }
        }

        close_channels(&self);             // закрываем каналы родителя
        if (pipes_log_file != NULL)        // если открыт pipes.log
            fclose(pipes_log_file);        // закрываем его
        if (events_log_file != NULL)       // если открыт events.log
            fclose(events_log_file);       // закрываем его
        return result;                     // завершаем родителя
    }
}
