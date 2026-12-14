#include "scheduler.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <pthread.h>

#include "log.h"

/*
 * Escalonadores: FIFO, RR e MLFQ.
 *
 * Existe uma unica ready queue partilhada por todos os cores (no MLFQ, uma fila
 * por nivel). Todas as filas de pronto sao protegidas pelo mesmo mutex
 * (ready_lock), porque a decisao do MLFQ precisa de ver todos os niveis de forma
 * consistente. Os cores sem trabalho esperam na variavel de condicao ready_cond,
 * em vez de fazerem espera ativa; sched_enqueue faz signal a um core.
 */

static const char *SCHED_NAMES[] = { "FIFO", "RR", "MLFQ", NULL };
static sched_algo_en sched_algo = ALG_FIFO;

static uint32_t rr_slice_ms   = TIME_SLICE_MS;
static uint32_t mlfq_boost_ms = MLFQ_BOOST_MS;
/* Quantum de cada nivel do MLFQ (o ultimo nivel funciona em RR com este quantum). */
static uint32_t mlfq_quantum[MLFQ_LEVELS] = { 100, 200, 400 };

static queue_t ready[MLFQ_LEVELS];             // FIFO e RR usam apenas ready[0]
static pthread_mutex_t ready_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  ready_cond = PTHREAD_COND_INITIALIZER;
static int shutting_down = 0;

static uint32_t last_boost_ms = 0;
static unsigned boost_epoch = 0;

int set_sched_algo(const char *name) {
    for (int i = 0; SCHED_NAMES[i] != NULL; i++) {
        if (strcasecmp(SCHED_NAMES[i], name) == 0) {
            sched_algo = (sched_algo_en) i;
            return sched_algo;
        }
    }
    return -1;
}

const char *get_sched_algo_str(void) { return SCHED_NAMES[sched_algo]; }
sched_algo_en get_sched_algo(void)   { return sched_algo; }
void sched_set_slice(uint32_t ms)    { rr_slice_ms = ms; }
void sched_set_boost(uint32_t ms)    { mlfq_boost_ms = ms; }
uint32_t sched_get_slice(void)       { return rr_slice_ms; }
uint32_t sched_get_boost(void)       { return mlfq_boost_ms; }
uint32_t sched_quantum(int level)    { return mlfq_quantum[level]; }

void sched_init(void) {
    for (int i = 0; i < MLFQ_LEVELS; i++) {
        ready[i].head = ready[i].tail = NULL;
        ready[i].size = 0;
    }
    last_boost_ms = now_ms();
}

static int levels_in_use(void) {
    return sched_algo == ALG_MLFQ ? MLFQ_LEVELS : 1;
}

/* Escreve o conteudo da(s) ready queue(s). Chamar com ready_lock. */
static void format_ready_locked(char *buf, size_t len) {
    size_t off = 0;
    buf[0] = '\0';
    for (int l = 0; l < levels_in_use() && off < len; l++) {
        if (sched_algo == ALG_MLFQ)
            off += (size_t)snprintf(buf + off, len - off, "%sN%d:[", l ? " " : "", l);
        else
            off += (size_t)snprintf(buf + off, len - off, "[");
        for (queue_elem_t *e = ready[l].head; e && off < len; e = e->next)
            off += (size_t)snprintf(buf + off, len - off, "%s%d", e == ready[l].head ? "" : " ", e->pcb->pid);
        if (off < len) off += (size_t)snprintf(buf + off, len - off, "]");
    }
}

/* MLFQ: priority boost. Todos os processos prontos voltam ao nivel 0.
 * Os que estao a executar recebem o boost quando voltarem a ready queue
 * (comparando o seu boost_epoch com o atual). Chamar com ready_lock. */
static void mlfq_boost_locked(void) {
    if (sched_algo != ALG_MLFQ || mlfq_boost_ms == 0) return;
    uint32_t now = now_ms();
    if (now - last_boost_ms < mlfq_boost_ms) return;
    last_boost_ms = now;
    boost_epoch++;
    int moved = 0;
    for (int l = 1; l < MLFQ_LEVELS; l++) {
        pcb_t *p;
        while ((p = dequeue_pcb(&ready[l])) != NULL) {
            p->level = 0;
            p->level_used_ms = 0;
            p->boost_epoch = boost_epoch;
            enqueue_pcb(&ready[0], p);
            moved++;
        }
    }
    for (queue_elem_t *e = ready[0].head; e; e = e->next) {
        e->pcb->level_used_ms = 0;
        e->pcb->boost_epoch = boost_epoch;
    }
    char buf[256];
    format_ready_locked(buf, sizeof(buf));
    LOG("[MLFQ] BOOST #%u: %d processo(s) promovidos ao nivel 0 | prontos: %s\n",
        boost_epoch, moved, buf);
}

void sched_enqueue(pcb_t *pcb, const char *reason) {
    pthread_mutex_lock(&ready_lock);
    int level = 0;
    if (sched_algo == ALG_MLFQ) {
        if (pcb->boost_epoch != boost_epoch) {        // perdeu um boost enquanto executava/bloqueava
            if (pcb->level != 0)
                LOG("[MLFQ] pid=%d recebe o boost: nivel %d -> 0\n", pcb->pid, pcb->level);
            pcb->level = 0;
            pcb->level_used_ms = 0;
            pcb->boost_epoch = boost_epoch;
        }
        level = pcb->level;
    }
    pcb->ready_since_ms = now_ms();
    enqueue_pcb(&ready[level], pcb);
    char buf[256];
    format_ready_locked(buf, sizeof(buf));
    LOG("[SCHED] pid=%d entra na ready queue (%s) | prontos: %s\n", pcb->pid, reason, buf);
    pthread_cond_signal(&ready_cond);                  // acorda um core que esteja a espera
    pthread_mutex_unlock(&ready_lock);
}

pcb_t *sched_dequeue_wait(int core) {
    pthread_mutex_lock(&ready_lock);
    int total;
    for (;;) {
        total = 0;
        for (int l = 0; l < levels_in_use(); l++) total += (int)ready[l].size;
        if (shutting_down || total > 0) break;
        pthread_cond_wait(&ready_cond, &ready_lock);   // liberta o lock enquanto espera
    }
    if (shutting_down) {
        pthread_mutex_unlock(&ready_lock);
        return NULL;
    }
    mlfq_boost_locked();

    pcb_t *pcb = NULL;
    int level = 0;
    for (level = 0; level < levels_in_use(); level++) {
        pcb = dequeue_pcb(&ready[level]);
        if (pcb) break;
    }
    uint32_t now = now_ms();
    pcb->wait_ms += now - pcb->ready_since_ms;
    char buf[256];
    format_ready_locked(buf, sizeof(buf));
    if (sched_algo == ALG_MLFQ)
        LOG("[SCHED] CORE%d escolhe pid=%d (nivel %d, quantum restante %u ms) | prontos: %s\n",
            core, pcb->pid, level, mlfq_quantum[level] - pcb->level_used_ms, buf);
    else
        LOG("[SCHED] CORE%d escolhe pid=%d (%s) | prontos: %s\n",
            core, pcb->pid, get_sched_algo_str(), buf);
    pthread_mutex_unlock(&ready_lock);
    return pcb;
}

uint32_t sched_slice_for(const pcb_t *pcb) {
    switch (sched_algo) {
        case ALG_FIFO: return UINT32_MAX;            // nao preemptivo
        case ALG_RR:   return rr_slice_ms;
        case ALG_MLFQ: return mlfq_quantum[pcb->level] - pcb->level_used_ms;
    }
    return UINT32_MAX;
}

int sched_must_yield(const pcb_t *pcb) {
    if (sched_algo != ALG_MLFQ) return 0;
    int yield = 0;
    pthread_mutex_lock(&ready_lock);
    mlfq_boost_locked();
    if (pcb->boost_epoch != boost_epoch && pcb->level > 0) {
        /* Houve boost enquanto executava: os outros estao no nivel 0. */
        yield = ready[0].size > 0;
    } else {
        for (int l = 0; l < pcb->level; l++)
            if (ready[l].size > 0) { yield = 1; break; }
    }
    pthread_mutex_unlock(&ready_lock);
    return yield;
}

void sched_account(pcb_t *pcb, uint32_t ran_ms, run_outcome_en outcome, int core) {
    if (sched_algo != ALG_MLFQ) return;
    pthread_mutex_lock(&ready_lock);
    if (pcb->boost_epoch == boost_epoch) {
        pcb->level_used_ms += ran_ms;
        if (pcb->level_used_ms >= mlfq_quantum[pcb->level]) {
            if (pcb->level < MLFQ_LEVELS - 1) {
                LOG("[MLFQ] pid=%d gastou o quantum do nivel %d (%u ms) -> DESCE para o nivel %d\n",
                    pcb->pid, pcb->level, mlfq_quantum[pcb->level], pcb->level + 1);
                pcb->level++;
            } else {
                LOG("[MLFQ] pid=%d gastou o quantum do nivel %d -> fica no ultimo nivel (RR)\n",
                    pcb->pid, pcb->level);
            }
            pcb->level_used_ms = 0;
        } else if (outcome == RUN_DONE) {
            LOG("[MLFQ] pid=%d terminou o burst antes do fim do quantum -> MANTEM o nivel %d (usou %u/%u ms)\n",
                pcb->pid, pcb->level, pcb->level_used_ms, mlfq_quantum[pcb->level]);
        }
    }
    (void)core;
    pthread_mutex_unlock(&ready_lock);
}

void sched_shutdown(void) {
    pthread_mutex_lock(&ready_lock);
    shutting_down = 1;
    pthread_cond_broadcast(&ready_cond);
    pthread_mutex_unlock(&ready_lock);
}
