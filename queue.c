#include "queue.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <errno.h>
#include <sys/socket.h>
#include <sys/un.h>

#include "debug.h"
#include "virtmem.h"
#include "scheduler.h"
#include "log.h"

static uint32_t PID = 0;   // so e usado pela thread command_worker
static uint32_t start_time_ms = 0;

void reset_time(void) {
    start_time_ms = 0;
    start_time_ms = now_ms();
}

uint32_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ((uint32_t)(uint64_t)ts.tv_sec * 1000
         + (uint64_t)ts.tv_nsec / 1000000) - start_time_ms;
}

void queue_init(queue_t *q) {
    q->head = q->tail = NULL;
    q->size = 0;
    pthread_mutex_init(&q->lock, NULL);
    pthread_cond_init(&q->not_empty, NULL);
}

void queue_destroy(queue_t *q) {
    pthread_mutex_destroy(&q->lock);
    pthread_cond_destroy(&q->not_empty);
}

pcb_t *new_pcb(pid_t pid, uint32_t sockfd, uint32_t time_ms, int num_vpages) {
    pcb_t *new_task = malloc(sizeof(pcb_t));
    if (!new_task) return NULL;

    new_task->pid = pid;
    new_task->status = TASK_COMMAND;
    new_task->slice_start_ms = 0;
    new_task->sockfd = sockfd;
    new_task->time_ms = time_ms;
    new_task->ellapsed_time_ms = 0;
    new_task->last_update_time_ms = 0;

    new_task->pages_served = 1;
    new_task->level = 0;
    new_task->level_used_ms = 0;
    new_task->boost_epoch = 0;
    new_task->block_until_ms = 0;
    new_task->ready_since_ms = 0;
    new_task->wait_ms = 0;
    new_task->last_core = -1;

    new_task->requested_pages.count = 0;
    for (int i = 0; i < MAX_PAGES; i++) new_task->requested_pages.ids[i] = 0;
    /* Índices 1..N e índice 0 para compatibilidade com o cenário fornecido. */
    if (create_page_table(&new_task->page_table, num_vpages + 1) < 0) {
        free(new_task);
        return NULL;
    }
    return new_task;
}

int enqueue_pcb(queue_t* q, pcb_t* task) {
    queue_elem_t* elem = malloc(sizeof(queue_elem_t));
    if (!elem) return 0;

    elem->pcb = task;
    elem->next = NULL;

    if (q->tail) {
        q->tail->next = elem;
    } else {
        q->head = elem;
    }
    q->tail = elem;
    q->size++;
    return 1;
}

pcb_t* dequeue_pcb(queue_t* q) {
    if (!q || !q->head) return NULL;

    queue_elem_t* node = q->head;
    pcb_t* task = node->pcb;

    q->head = node->next;
    if (!q->head)
        q->tail = NULL;

    free(node);
    q->size--;
    return task;
}

queue_elem_t *remove_queue_elem(queue_t* q, queue_elem_t* elem) {
    queue_elem_t* it = q->head;
    queue_elem_t* prev = NULL;
    while (it != NULL) {
        if (it == elem) {
            if (prev) {
                prev->next = it->next;
            } else {
                q->head = it->next;
            }
            if (it == q->tail) {
                q->tail = prev;
            }
            q->size--;
            return it;
        }
        prev = it;
        it = it->next;
    }
    LOG("Queue element not found in queue\n");
    return NULL;
}

/**
 * @brief Set up the server socket for the scheduler.
 *
 * Creates a UNIX domain socket, binds it to SOCKET_PATH, sets it to listen and
 * to non-blocking mode.
 *
 * @return the server file descriptor on success, or -1 on failure
 */
int setup_server_socket(const char *socket_path) {
    int server_fd;
    struct sockaddr_un addr;

    unlink(socket_path);

    if ((server_fd = socket(AF_UNIX, SOCK_STREAM, 0)) < 0) {
        perror("socket");
        return -1;
    }

    memset(&addr, 0, sizeof(struct sockaddr_un));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, SOCKET_PATH, sizeof(addr.sun_path) - 1);

    if (bind(server_fd, (struct sockaddr *) &addr, sizeof(struct sockaddr_un)) < 0) {
        perror("bind");
        close(server_fd);
        return -1;
    }

    if (listen(server_fd, MAX_CLIENTS) < 0) {
        perror("listen");
        close(server_fd);
        return -1;
    }

    int flags = fcntl(server_fd, F_GETFL, 0);
    if (flags != -1) {
        if (fcntl(server_fd, F_SETFL, flags | O_NONBLOCK) == -1) {
            perror("fcntl: set non-blocking");
        }
    }
    return server_fd;
}

/**
 * When using read() we can get partial reads, so loop until the full message arrives.
 * @return bytes read, 0 if no data available (non-blocking), -1 on error / peer closed
 */
ssize_t receive_msg(int sockfd, void *msg, ssize_t msg_len) {
    ssize_t want = msg_len;
    ssize_t off = 0;

    while (off < want) {
        ssize_t n = read(sockfd, ((char*)msg) + off, want - off);
        if (n > 0) {
            off += n;
            if (off == want) return off;
        }
        if (n == 0)  return -1; // peer closed
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
            perror("read");
            return -1;
        }
    }
    return off;
}

/**
 * @brief Rotina da thread command_worker: aceita ligacoes novas e le os pedidos
 * (RUN / BLOCK) das aplicacoes que estao na COMMAND queue.
 *
 * RUN   -> PCB passa para a ready queue (sched_enqueue acorda um core).
 * BLOCK -> PCB passa para a blocked queue (acorda a thread block_worker).
 *
 * Ordem dos locks: command_queue -> (ready | blocked | vm). Nenhuma outra thread
 * adquire a command_queue enquanto tem um destes locks, por isso nao ha ciclos.
 */
void check_new_commands(sim_ctx_t *ctx)
{
    queue_t *command_queue = &ctx->command_queue;
    // Accept new client connections
    int client_fd;
    do {
        client_fd = accept(ctx->server_fd, NULL, NULL);
        if (client_fd < 0) {
            if (errno == EMFILE || errno == ENFILE) {
                perror("accept: too many fds");
                break;
            }
            if (errno == EINTR)        continue;
            if (errno == ECONNABORTED) continue;
            if ((errno != EAGAIN) && (errno != EWOULDBLOCK)) {
                perror("accept");
            }
            break;
        }
        int flags = fcntl(client_fd, F_GETFL, 0);
        if (flags != -1) {
            if (fcntl(client_fd, F_SETFL, flags | O_NONBLOCK) == -1) {
                perror("fcntl: set non-blocking");
            }
        }
        int fdflags = fcntl(client_fd, F_GETFD, 0);
        if (fdflags != -1) {
            fcntl(client_fd, F_SETFD, fdflags | FD_CLOEXEC);
        }

        pcb_t *pcb = new_pcb(++PID, client_fd, 0, ctx->num_vpages);
        if (!pcb) { close(client_fd); continue; }
        LOG("nova aplicacao ligada (fd=%d)\n", client_fd);
        pthread_mutex_lock(&command_queue->lock);
        enqueue_pcb(command_queue, pcb);
        pthread_mutex_unlock(&command_queue->lock);
    } while (client_fd > 0);

    // Walk the COMMAND queue looking for messages
    pthread_mutex_lock(&command_queue->lock);
    queue_elem_t *elem = command_queue->head;
    while (elem != NULL) {
        pcb_t *current_pcb = elem->pcb;
        msg_t msg;

        ssize_t n = receive_msg(current_pcb->sockfd, &msg, sizeof(msg_t));
        if (n == 0) {
            elem = elem->next;
            continue;
        }

        if (n < 0) {
            LOG("aplicacao pid=%d terminou (ligacao fechada)\n", current_pcb->pid);
            pthread_mutex_lock(&ctx->vm_lock);
            free_pages(ctx->frame_table, &ctx->swap, current_pcb);
            pthread_mutex_unlock(&ctx->vm_lock);
            free(current_pcb->page_table.ptes);
            queue_elem_t *next = elem->next;
            remove_queue_elem(command_queue, elem);
            close(current_pcb->sockfd);
            free(current_pcb);
            free(elem);
            elem = next;
            continue;
        }

        if (msg.request != PROCESS_REQUEST_RUN && msg.request != PROCESS_REQUEST_BLOCK) {
            LOG("Unexpected message received from client\n");
            elem = elem->next;
            continue;
        }

        queue_elem_t *next = elem->next;
        remove_queue_elem(command_queue, elem);
        free(elem);
        elem = next;

        uint32_t now = now_ms();
        current_pcb->pid = msg.pid;
        current_pcb->time_ms = msg.time_ms;

        // O ACK e enviado ANTES de o PCB ficar visivel para outra thread: assim um
        // core nunca envia DONE antes de a aplicacao ter recebido o ACK.
        msg_t ack_msg = {
            .pid = current_pcb->pid,
            .request = PROCESS_REQUEST_ACK,
            .time_ms = now
        };
        if (write(current_pcb->sockfd, &ack_msg, sizeof(msg_t)) != sizeof(msg_t)) {
            perror("write");
        }

        if (msg.request == PROCESS_REQUEST_RUN) {
            current_pcb->ellapsed_time_ms = 0;
            current_pcb->status = TASK_RUNNING;
            current_pcb->requested_pages = msg.pages;
            current_pcb->pages_served = 0;
            LOG("pid=%d pede RUN %u ms (%u paginas)\n",
                current_pcb->pid, msg.time_ms, msg.pages.count);
            sched_enqueue(current_pcb, "novo burst");
        } else {
            current_pcb->status = TASK_BLOCKED;
            current_pcb->block_until_ms = now + msg.time_ms;
            LOG("pid=%d pede BLOCK %u ms (ate t=%u)\n",
                current_pcb->pid, msg.time_ms, current_pcb->block_until_ms);
            pthread_mutex_lock(&ctx->blocked_queue.lock);
            enqueue_pcb(&ctx->blocked_queue, current_pcb);
            pthread_cond_signal(&ctx->blocked_queue.not_empty);   // acorda block_worker
            pthread_mutex_unlock(&ctx->blocked_queue.lock);
        }
    }
    pthread_mutex_unlock(&command_queue->lock);
}

/* Envia DONE a aplicacao e passa o PCB para a COMMAND queue. */
static void send_done_and_requeue(sim_ctx_t *ctx, pcb_t *task) {
    msg_t msg = {
        .pid = task->pid,
        .request = PROCESS_REQUEST_DONE,
        .time_ms = now_ms()
    };
    task->status = TASK_COMMAND;
    if (write(task->sockfd, &msg, sizeof(msg_t)) != sizeof(msg_t)) {
        perror("write");
    }
    pthread_mutex_lock(&ctx->command_queue.lock);
    enqueue_pcb(&ctx->command_queue, task);
    pthread_mutex_unlock(&ctx->command_queue.lock);
}

void finish_burst(sim_ctx_t *ctx, pcb_t *task) {
    send_done_and_requeue(ctx, task);
}

/**
 * @brief Rotina da thread block_worker: liberta os PCBs cujo bloqueio terminou.
 *
 * Os PCBs expirados sao retirados da blocked queue com o lock dessa fila e so
 * depois (ja sem esse lock) sao colocados na command queue. Assim a thread nunca
 * tem os dois locks ao mesmo tempo (evita deadlock com a command_worker).
 * @return numero de PCBs libertados
 */
int check_blocked_queue(sim_ctx_t *ctx) {
    queue_t *bq = &ctx->blocked_queue;
    pcb_t *expired[MAX_CLIENTS];
    int n = 0;
    uint32_t now = now_ms();

    pthread_mutex_lock(&bq->lock);
    queue_elem_t *elem = bq->head;
    while (elem != NULL && n < MAX_CLIENTS) {
        queue_elem_t *next = elem->next;
        if (now >= elem->pcb->block_until_ms) {
            expired[n++] = elem->pcb;
            remove_queue_elem(bq, elem);
            free(elem);
        }
        elem = next;
    }
    pthread_mutex_unlock(&bq->lock);

    for (int i = 0; i < n; i++) {
        LOG("pid=%d fim do bloqueio -> command queue\n", expired[i]->pid);
        send_done_and_requeue(ctx, expired[i]);
    }
    return n;
}
