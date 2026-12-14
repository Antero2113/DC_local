#ifndef __PA45_PROC__H                     // защита от повторного включения заголовка
#define __PA45_PROC__H                     // определяем макрос-страж

#include "ipc.h"                           // нужны типы local_id, timestamp_t, MAX_PROCESS_ID

#define MAX_IDS (MAX_PROCESS_ID + 1)       // максимальное число процессов (индексы 0..MAX_PROCESS_ID)

typedef struct {                           // контекст процесса распределённой системы
    local_id id;                           // локальный id процесса (0 — родитель, 1..X — дочерние)
    int n;                                 // общее число процессов в системе
    int rd[MAX_IDS];                       // дескрипторы чтения: rd[peer] — канал от peer к себе
    int wr[MAX_IDS];                       // дескрипторы записи: wr[peer] — канал от себя к peer
    local_id last_from;                    // id отправителя последнего сообщения из receive_any()
} Proc;                                    // имя типа контекста процесса

timestamp_t get_lamport_time(void);        // прототип: текущее значение часов Лэмпорта
void lamport_inc(void);                    // прототип: увеличить часы на 1 перед событием

#endif                                     // конец стража заголовка
