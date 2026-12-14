#ifndef QUEUE_H
#define QUEUE_H
#include <stdint.h>
#include <pthread.h>
#include <sys/types.h>

#define MAX_CLIENTS 128

#include "pcb.h"
#include "virtmem_types.h"

// Define singly linked list elements
typedef struct queue_elem_st queue_elem_t;

typedef struct queue_elem_st {
    pcb_t *pcb;
    struct queue_elem_st *next;
} queue_elem_t;

/*
 * Fila de PCBs.
 *
 * Trabalho 3: cada fila partilhada tem o seu proprio mutex (exclusao mutua) e a
 * sua variavel de condicao (espera por "a fila tem elementos"). As funcoes
 * enqueue_pcb / dequeue_pcb / remove_queue_elem NAO adquirem o lock: quem as
 * chama tem de ter o lock da fila (assim varias operacoes podem ser feitas de
 * forma atomica, por exemplo percorrer a fila e remover um elemento).
 */
typedef struct queue_st  {
    queue_elem_t* head;
    queue_elem_t* tail;
    ssize_t size;
    pthread_mutex_t lock;
    pthread_cond_t  not_empty;
} queue_t;

uint32_t now_ms(void);
void reset_time(void);

void queue_init(queue_t *q);
void queue_destroy(queue_t *q);

pcb_t *new_pcb(int32_t pid, uint32_t sockfd, uint32_t time_ms, int num_vpages);

/** Enqueue at the tail (FIFO order). Caller must hold q->lock. @return 1 on success */
int enqueue_pcb(queue_t* q, pcb_t* task);

/** Dequeue from the head. Caller must hold q->lock. @return pcb or NULL */
pcb_t* dequeue_pcb(queue_t* q);

/** Remove a specific element (not freed). Caller must hold q->lock. */
queue_elem_t *remove_queue_elem(queue_t* q, queue_elem_t* elem);

/** Contexto partilhado pelas threads do simulador. */
typedef struct sim_ctx_st {
    queue_t        command_queue;     // PCBs a espera da proxima instrucao da aplicacao
    queue_t        blocked_queue;     // PCBs bloqueados em E/S
    frame_table_t *frame_table;       // memoria fisica (partilhada pelos cores)
    swap_hash_t    swap;              // swap (partilhado pelos cores)
    pthread_mutex_t vm_lock;          // protege frame_table, swap e contadores de VM
    int            server_fd;
    int            num_vpages;
    int            threshold;
} sim_ctx_t;

/* Rotinas das threads command_worker e block_worker (um passo cada). */
void check_new_commands(sim_ctx_t *ctx);
int  check_blocked_queue(sim_ctx_t *ctx);

/* Termina um burst: envia DONE a aplicacao e coloca o PCB na command queue. */
void finish_burst(sim_ctx_t *ctx, pcb_t *task);

ssize_t receive_msg(int sockfd, void *msg, ssize_t msg_len);

int setup_server_socket(const char *socket_path);
#endif //QUEUE_H
