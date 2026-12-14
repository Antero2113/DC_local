#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "common.h"
#include "ipc.h"
#include "pa2345.h"
#include "proc.h"

static FILE *events_log_file;
static FILE *pipes_log_file;

static int g_mutexl = 0;
static int g_children = 0;
static int g_requesting = 0;
static timestamp_t g_req_ts = 0;
static int g_replies = 0;
static int g_replied[MAX_IDS];
static int g_deferred[MAX_IDS];
static int g_done[MAX_IDS];
static int g_done_count = 0;

static int format_event(char *buf, size_t size, const char *fmt, ...)
{
    va_list ap;
    int len;

    va_start(ap, fmt);
    len = vsnprintf(buf, size, fmt, ap);
    va_end(ap);

    if (len < 0)
        return 0;
    if ((size_t)len >= size)
        len = (int)size - 1;

    fputs(buf, stdout);
    fflush(stdout);
    if (events_log_file != NULL) {
        fputs(buf, events_log_file);
        fflush(events_log_file);
    }
    return len;
}

static void log_pipe(const char *fmt, ...)
{
    va_list ap;

    if (pipes_log_file == NULL)
        return;

    va_start(ap, fmt);
    vfprintf(pipes_log_file, fmt, ap);
    va_end(ap);
    fflush(pipes_log_file);
}

static void init_message(Message *msg, MessageType type, const void *payload,
                         uint16_t payload_len, timestamp_t local_time)
{
    memset(msg, 0, sizeof(*msg));
    msg->s_header.s_magic = MESSAGE_MAGIC;
    msg->s_header.s_type = (int16_t)type;
    msg->s_header.s_local_time = local_time;
    msg->s_header.s_payload_len = payload_len;
    if (payload != NULL && payload_len > 0)
        memcpy(msg->s_payload, payload, payload_len);
}

static void cs_broadcast(Proc *self, Message *m)
{
    local_id dst;

    for (dst = 1; dst < (local_id)self->n; dst++) {
        if (dst == self->id)
            continue;
        send(self, dst, m);
    }
}

static void cs_reply(Proc *self, local_id dst)
{
    Message m;

    lamport_inc();
    init_message(&m, CS_REPLY, NULL, 0, get_lamport_time());
    send(self, dst, &m);
}

static void dispatch(Proc *self, Message *m, local_id from)
{
    switch (m->s_header.s_type) {
    case CS_REQUEST:
        if (!g_requesting ||
            m->s_header.s_local_time < g_req_ts ||
            (m->s_header.s_local_time == g_req_ts && from < self->id)) {
            cs_reply(self, from);
        } else {
            g_deferred[from] = 1;
        }
        break;
    case CS_REPLY:
        if (!g_replied[from]) {
            g_replied[from] = 1;
            g_replies++;
        }
        break;
    case DONE:
        if (from != PARENT_ID && !g_done[from]) {
            g_done[from] = 1;
            g_done_count++;
        }
        break;
    default:
        break;
    }
}

int request_cs(const void *selfv)
{
    Proc *self = (Proc *)selfv;

    if (!g_mutexl)
        return 0;

    lamport_inc();
    g_req_ts = get_lamport_time();
    g_requesting = 1;
    g_replies = 0;
    memset(g_replied, 0, sizeof(g_replied));

    {
        Message m;
        init_message(&m, CS_REQUEST, NULL, 0, g_req_ts);
        cs_broadcast(self, &m);
    }

    while (g_replies < g_children - 1) {
        Message m;
        if (receive_any(self, &m) != 0)
            return -1;
        dispatch(self, &m, self->last_from);
    }
    return 0;
}

int release_cs(const void *selfv)
{
    Proc *self = (Proc *)selfv;
    local_id j;

    if (!g_mutexl)
        return 0;

    g_requesting = 0;
    g_req_ts = 0;

    for (j = 1; j < (local_id)self->n; j++) {
        if (j == self->id)
            continue;
        if (g_deferred[j]) {
            g_deferred[j] = 0;
            cs_reply(self, j);
        }
    }
    return 0;
}

static int child_started_phase(Proc *self)
{
    char buf[MAX_PAYLOAD_LEN];
    Message msg;
    local_id from;
    int len;

    lamport_inc();
    len = format_event(buf, sizeof(buf), log_started_fmt,
                       (int)get_lamport_time(), (int)self->id,
                       (int)getpid(), (int)getppid(), 0);
    init_message(&msg, STARTED, buf, (uint16_t)len, get_lamport_time());
    if (send_multicast(self, &msg) != 0)
        return -1;

    for (from = 1; from < (local_id)self->n; from++) {
        Message reply;
        if (from == self->id)
            continue;
        if (receive(self, from, &reply) != 0 ||
            reply.s_header.s_type != STARTED)
            return -1;
    }

    format_event(buf, sizeof(buf), log_received_all_started_fmt,
                 (int)get_lamport_time(), (int)self->id);
    return 0;
}

static int child_work(Proc *self)
{
    char buf[MAX_PAYLOAD_LEN];
    int total = (int)self->id * 5;
    int i;

    for (i = 1; i <= total; i++) {
        if (g_mutexl && request_cs(self) != 0)
            return -1;
        snprintf(buf, sizeof(buf), log_loop_operation_fmt,
                 (int)self->id, i, total);
        print(buf);
        if (g_mutexl && release_cs(self) != 0)
            return -1;
    }
    return 0;
}

static int child_done_phase(Proc *self)
{
    char buf[MAX_PAYLOAD_LEN];
    Message done;
    int len;

    lamport_inc();
    len = format_event(buf, sizeof(buf), log_done_fmt,
                       (int)get_lamport_time(), (int)self->id, 0);
    init_message(&done, DONE, buf, (uint16_t)len, get_lamport_time());
    if (send_multicast(self, &done) != 0)
        return -1;

    while (g_done_count < g_children - 1) {
        Message m;
        if (receive_any(self, &m) != 0)
            return -1;
        dispatch(self, &m, self->last_from);
    }

    format_event(buf, sizeof(buf), log_received_all_done_fmt,
                 (int)get_lamport_time(), (int)self->id);
    return 0;
}

static int parent_wait_started(Proc *self)
{
    local_id from;

    for (from = 1; from < (local_id)self->n; from++) {
        Message msg;
        if (receive(self, from, &msg) != 0 ||
            msg.s_header.s_type != STARTED)
            return -1;
    }
    return 0;
}

static int parent_wait_done(Proc *self)
{
    local_id from;

    for (from = 1; from < (local_id)self->n; from++) {
        Message msg;
        if (receive(self, from, &msg) != 0 ||
            msg.s_header.s_type != DONE)
            return -1;
    }
    return 0;
}

static void close_channels(Proc *self)
{
    local_id peer;

    for (peer = 0; peer < (local_id)self->n; peer++) {
        if (self->rd[peer] >= 0)
            close(self->rd[peer]);
        if (self->wr[peer] >= 0)
            close(self->wr[peer]);
        self->rd[peer] = -1;
        self->wr[peer] = -1;
    }
}

int main(int argc, char **argv)
{
    long x = -1;
    int i;
    int is_child = 0;
    pid_t pids[MAX_IDS];
    int rd[MAX_IDS][MAX_IDS];
    int wr[MAX_IDS][MAX_IDS];
    local_id n;
    local_id id;
    Proc self;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--mutexl") == 0)
            g_mutexl = 1;
        else if (strcmp(argv[i], "-p") == 0 && i + 1 < argc)
            x = strtol(argv[++i], NULL, 10);
    }

    if (x < 1 || x > MAX_PROCESS_ID)
        return 1;

    n = (local_id)(x + 1);
    g_children = (int)x;

    events_log_file = fopen(events_log, "a");
    pipes_log_file = fopen(pipes_log, "a");

    for (id = 0; id < n; id++) {
        local_id j;
        for (j = 0; j < n; j++)
            rd[id][j] = wr[id][j] = -1;
    }

    {
        local_id src;
        for (src = 0; src < n; src++) {
            local_id dst;
            for (dst = 0; dst < n; dst++) {
                int fds[2];
                if (src == dst)
                    continue;
                if (pipe(fds) != 0)
                    return 1;
                fcntl(fds[0], F_SETFL, O_NONBLOCK);
                fcntl(fds[1], F_SETFL, O_NONBLOCK);
                rd[dst][src] = fds[0];
                wr[src][dst] = fds[1];
                log_pipe("Pipe from %d to %d: read end fd %d, write end fd %d\n",
                         (int)src, (int)dst, fds[0], fds[1]);
            }
        }
    }

    memset(&self, 0, sizeof(self));
    self.n = n;
    self.id = PARENT_ID;
    for (id = 0; id < n; id++)
        pids[id] = 0;

    for (id = 1; id < n; id++) {
        pid_t pid = fork();
        if (pid < 0)
            return 1;
        if (pid == 0) {
            self.id = id;
            is_child = 1;
            break;
        }
        pids[id] = pid;
    }

    {
        local_id owner;
        for (owner = 0; owner < n; owner++) {
            local_id peer;
            for (peer = 0; peer < n; peer++) {
                if (owner == peer)
                    continue;
                if (owner != self.id) {
                    if (rd[owner][peer] >= 0)
                        close(rd[owner][peer]);
                    if (wr[owner][peer] >= 0)
                        close(wr[owner][peer]);
                    rd[owner][peer] = -1;
                    wr[owner][peer] = -1;
                }
            }
        }
    }

    for (id = 0; id < n; id++) {
        self.rd[id] = (id == self.id) ? -1 : rd[self.id][id];
        self.wr[id] = (id == self.id) ? -1 : wr[self.id][id];
    }

    for (id = 0; id < n; id++) {
        if (id != self.id && self.rd[id] >= 0)
            log_pipe("Process %d keeps read end fd %d for messages from process %d\n",
                     (int)self.id, self.rd[id], (int)id);
        if (id != self.id && self.wr[id] >= 0)
            log_pipe("Process %d keeps write end fd %d for messages to process %d\n",
                     (int)self.id, self.wr[id], (int)id);
    }

    if (is_child) {
        int result = 0;

        if (child_started_phase(&self) != 0)
            result = 1;
        else if (child_work(&self) != 0)
            result = 1;
        else if (child_done_phase(&self) != 0)
            result = 1;

        close_channels(&self);
        if (pipes_log_file != NULL)
            fclose(pipes_log_file);
        if (events_log_file != NULL)
            fclose(events_log_file);
        return result;
    } else {
        int result = 0;

        if (parent_wait_started(&self) != 0)
            result = 1;
        else if (parent_wait_done(&self) != 0)
            result = 1;

        for (id = 1; id < n; id++) {
            int status;
            while (waitpid(pids[id], &status, 0) != pids[id]) {
                if (errno != EINTR)
                    break;
            }
        }

        close_channels(&self);
        if (pipes_log_file != NULL)
            fclose(pipes_log_file);
        if (events_log_file != NULL)
            fclose(events_log_file);
        return result;
    }
}
