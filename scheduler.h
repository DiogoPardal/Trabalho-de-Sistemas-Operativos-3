#ifndef SCHEDULER_H
#define SCHEDULER_H

#include "queue.h"

/* Valores por omissao (podem ser alterados por parametro: --slice, --boost). */
#define TIME_SLICE_MS   500     // time-slice do RR
#define MLFQ_LEVELS     3       // numero de niveis do MLFQ
#define MLFQ_BOOST_MS   2000    // periodo do priority boost do MLFQ

typedef enum {
    ALG_FIFO = 0,
    ALG_RR,
    ALG_MLFQ,
} sched_algo_en;

/* Motivo pelo qual um core deixou de executar um processo. */
typedef enum {
    RUN_DONE = 0,        // burst terminou
    RUN_SLICE_END,       // esgotou o time-slice / quantum
    RUN_PREEMPTED,       // MLFQ: chegou um processo de nivel mais prioritario
} run_outcome_en;

int  set_sched_algo(const char *name);   // -1 se o nome for invalido
const char *get_sched_algo_str(void);
sched_algo_en get_sched_algo(void);
void sched_set_slice(uint32_t ms);
void sched_set_boost(uint32_t ms);
uint32_t sched_get_slice(void);
uint32_t sched_get_boost(void);
uint32_t sched_quantum(int level);

void sched_init(void);

/* Coloca um PCB na ready queue (com lock) e acorda um core (variavel de condicao). */
void sched_enqueue(pcb_t *pcb, const char *reason);

/* Bloqueia o core ate existir um PCB pronto; devolve NULL quando o simulador termina. */
pcb_t *sched_dequeue_wait(int core);

/* Tempo maximo que o PCB pode executar agora sem ser interrompido. */
uint32_t sched_slice_for(const pcb_t *pcb);

/* MLFQ: 1 se existir um processo pronto num nivel mais prioritario que o do PCB. */
int sched_must_yield(const pcb_t *pcb);

/* Atualiza o estado do escalonador depois de o PCB ter executado `ran_ms`. */
void sched_account(pcb_t *pcb, uint32_t ran_ms, run_outcome_en outcome, int core);

/* Acorda todos os cores para terminarem. */
void sched_shutdown(void);

#endif //SCHEDULER_H
