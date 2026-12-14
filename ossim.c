#include <stdio.h>
#include <unistd.h>
#include <string.h>
#include <signal.h>
#include <stdlib.h>
#include <stdint.h>
#include <limits.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>

#include "scheduler.h"
#include "virtmem.h"
#include "msg.h"
#include "queue.h"
#include "log.h"

#define MAX_CORES 16

/* Flag de fim, lida por todas as threads e escrita pelo handler do sinal.
 * atomic_int: leituras/escritas atomicas e visiveis entre threads (sem data race). */
static atomic_int keep_running = 1;

/* Contexto partilhado por todas as threads. */
static sim_ctx_t ctx;

/* Estatisticas de cada core (cada entrada so e escrita pela thread desse core). */
typedef struct {
    int      id;
    pthread_t thread;
    unsigned dispatches;     // vezes que um processo foi colocado no core
    unsigned bursts_done;    // bursts terminados neste core
    unsigned preemptions;    // fim de time-slice / quantum ou preempcao por prioridade
    uint32_t busy_ms;        // tempo de CPU simulado
} core_t;

static core_t cores[MAX_CORES];
static int num_cores = 1;

void handle_signal(int sig) {
    (void)sig;
    int saved = errno;
    atomic_store(&keep_running, 0);
    errno = saved;
}

int parse_uint_arg(const char *name, const char *val, int min, int *out) {
    char *endptr;
    errno = 0;
    long v = strtol(val, &endptr, 10);
    if (errno != 0 || *val == '\0' || *endptr != '\0' || v < min || v > INT_MAX) {
        fprintf(stderr, "Error: invalid number for %s: %s\n", name, val);
        return -1;
    }
    *out = (int)v;
    return 0;
}

static void usage(const char *prog) {
    printf("Usage: %s [--cores N] [--sched FIFO|RR|MLFQ] [--slice MS] [--boost MS]\n"
           "          [--vm FIFO|RANDOM|LRU|NRU|CLOCK] [--vpages N] [--pframes N]\n"
           "          [--threshold N] [--seed N]\n", prog);
}

int parse_args(int argc, char *argv[], int *vpages, int *pframes, int *threshold, int *seed) {
    for (int i = 1; i < argc; i++) {
        int v;
        if (strcmp(argv[i], "--vpages") == 0) {
            if (i + 1 >= argc || parse_uint_arg("--vpages", argv[++i], 1, vpages) < 0) return -1;
        } else if (strcmp(argv[i], "--pframes") == 0) {
            if (i + 1 >= argc || parse_uint_arg("--pframes", argv[++i], 1, pframes) < 0) return -1;
        } else if (strcmp(argv[i], "--threshold") == 0) {
            if (i + 1 >= argc || parse_uint_arg("--threshold", argv[++i], 0, threshold) < 0) return -1;
        } else if (strcmp(argv[i], "--seed") == 0) {
            if (i + 1 >= argc || parse_uint_arg("--seed", argv[++i], 0, seed) < 0) return -1;
        } else if (strcmp(argv[i], "--cores") == 0) {
            if (i + 1 >= argc || parse_uint_arg("--cores", argv[++i], 1, &num_cores) < 0) return -1;
            if (num_cores > MAX_CORES) {
                fprintf(stderr, "Error: --cores must be <= %d\n", MAX_CORES);
                return -1;
            }
        } else if (strcmp(argv[i], "--slice") == 0) {
            if (i + 1 >= argc || parse_uint_arg("--slice", argv[++i], TICKS_MS, &v) < 0) return -1;
            sched_set_slice((uint32_t)v);
        } else if (strcmp(argv[i], "--boost") == 0) {
            if (i + 1 >= argc || parse_uint_arg("--boost", argv[++i], 0, &v) < 0) return -1;
            sched_set_boost((uint32_t)v);
        } else if (strcmp(argv[i], "--vm") == 0) {
            if (i + 1 >= argc || set_eviction_algo(argv[++i]) < 0) {
                fprintf(stderr, "Error: --vm requires FIFO, RANDOM, LRU, NRU or CLOCK\n");
                return -1;
            }
        } else if (strcmp(argv[i], "--sched") == 0) {
            if (i + 1 >= argc || set_sched_algo(argv[++i]) < 0) {
                fprintf(stderr, "Error: --sched requires FIFO, RR or MLFQ\n");
                return -1;
            }
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            usage(argv[0]);
            return 1;
        } else {
            fprintf(stderr, "Unknown option: %s\nTry --help\n", argv[i]);
            return -1;
        }
    }
    return 0;
}

/* Mostra as paginas residentes depois de cada acesso (pid:pagina). */
static void print_frames(const frame_table_t *frame_table) {
    char buf[1024];
    size_t off = 0;
    for (int i = 0; i < frame_table->num_pframes && off < sizeof(buf); i++) {
        const frame_desc_t *fd = &frame_table->frames[i];
        if (fd->pte && fd->pte->present && fd->pte->pfn == i)
            off += (size_t)snprintf(buf + off, sizeof(buf) - off, " f%d=%d:p%u", i, fd->pid, fd->vpn);
        else
            off += (size_t)snprintf(buf + off, sizeof(buf) - off, " f%d=livre", i);
    }
    LOG("[VM] frames (pid:pagina):%s\n", buf);
}

/**
 * Faz os acessos a memoria do burst que acabou de ser colocado num core: para
 * cada pagina virtual, liberta frames se necessario e depois pede a pagina.
 * Um numero negativo indica uma escrita (dirty).
 *
 * Chamar com ctx.vm_lock: a frame table, o swap e os contadores sao partilhados
 * por todos os cores. O lock e adquirido uma vez por burst, para que a sequencia
 * de acessos de um burst nao se misture com a de outro core (fica legivel no log
 * e cada decisao de substituicao ve um estado consistente).
 */
static void handle_pages(pcb_t *task, frame_table_t *frame_table, swap_hash_t *swap,
                         int threshold) {
    for (uint32_t i = 0; i < task->requested_pages.count; i++) {
        int vpn = task->requested_pages.ids[i];
        int is_write = 0;
        if (vpn == INT_MIN) { fprintf(stderr, "Invalid page number\n"); continue; }
        if (vpn < 0) { is_write = 1; vpn = -vpn; }

        if (!find_page(&task->page_table, vpn)) {
            LOG("ERROR: invalid vpn %d for process %d\n", vpn, task->pid);
            continue;
        }

        LOG("[VM] pid=%d pedido pagina=%d tipo=%s\n", task->pid, vpn, is_write ? "escrita" : "leitura");
        nru_prepare_access(&frame_table->eviction_order);
        page_eviction(frame_table, swap, threshold);
        pte_t *pte = page_request(task, frame_table, swap, vpn);
        if (!pte) continue;
        pte->present = 1;
        pte->referenced = 1;
        pte->last_accessed = now_ms();
        if (is_write) pte->dirty = 1;
        print_frames(frame_table);
    }
}

static const char *outcome_str(run_outcome_en o) {
    switch (o) {
        case RUN_DONE:      return "burst terminado";
        case RUN_SLICE_END: return "fim do time-slice";
        case RUN_PREEMPTED: return "preempcao por prioridade";
    }
    return "?";
}

/**
 * Thread core_worker: uma por CORE.
 * Obtem um PCB da ready queue (bloqueia na variavel de condicao se nao houver),
 * simula os acessos a memoria e a execucao do burst no seu core, tick a tick.
 */
static void *core_worker(void *arg) {
    core_t *core = (core_t *)arg;
    set_thread_name("CORE%d", core->id);
    LOG("thread core_worker iniciada (core %d)\n", core->id);

    while (keep_running) {
        pcb_t *task = sched_dequeue_wait(core->id);
        if (!task) break;                                  // simulador a terminar

        core->dispatches++;
        task->last_core = core->id;
        uint32_t slice = sched_slice_for(task);
        uint32_t remaining = task->time_ms - task->ellapsed_time_ms;
        if (slice == UINT32_MAX)
            LOG("EXECUTA pid=%d (faltam %u de %u ms, ate ao fim)\n",
                task->pid, remaining, task->time_ms);
        else
            LOG("EXECUTA pid=%d (faltam %u de %u ms, fatia %u ms)\n",
                task->pid, remaining, task->time_ms, slice);

        if (!task->pages_served) {                          // so no 1.o despacho do burst
            pthread_mutex_lock(&ctx.vm_lock);
            handle_pages(task, ctx.frame_table, &ctx.swap, ctx.threshold);
            pthread_mutex_unlock(&ctx.vm_lock);
            task->pages_served = 1;
        }

        uint32_t ran = 0;
        run_outcome_en outcome = RUN_DONE;
        while (keep_running) {
            if (task->ellapsed_time_ms >= task->time_ms) { outcome = RUN_DONE; break; }
            if (ran >= slice) { outcome = RUN_SLICE_END; break; }
            if (ran > 0 && sched_must_yield(task)) { outcome = RUN_PREEMPTED; break; }
            usleep(TICKS_MS * 1000);                        // simula um tick de CPU
            task->ellapsed_time_ms += TICKS_MS;
            ran += TICKS_MS;
            core->busy_ms += TICKS_MS;
        }
        if (!keep_running) break;

        sched_account(task, ran, outcome, core->id);
        if (outcome == RUN_DONE) {
            core->bursts_done++;
            LOG("pid=%d %s (executou %u ms, esteve %u ms em espera)\n",
                task->pid, outcome_str(outcome), ran, task->wait_ms);
            finish_burst(&ctx, task);
        } else {
            core->preemptions++;
            LOG("pid=%d %s apos %u ms (faltam %u ms)\n",
                task->pid, outcome_str(outcome), ran,
                task->time_ms - task->ellapsed_time_ms);
            sched_enqueue(task, outcome_str(outcome));
        }
    }
    LOG("thread core_worker terminada (core %d)\n", core->id);
    return NULL;
}

/** Thread command_worker: aceita aplicacoes e le os seus pedidos RUN/BLOCK. */
static void *command_worker(void *arg) {
    (void)arg;
    set_thread_name("CMD", -1);
    LOG("thread command_worker iniciada\n");
    while (keep_running) {
        check_new_commands(&ctx);
        usleep(TICKS_MS * 1000);       // os sockets sao nao bloqueantes: verifica a cada tick
    }
    LOG("thread command_worker terminada\n");
    return NULL;
}

/** Thread block_worker: liberta os processos cujo bloqueio (E/S) terminou. */
static void *block_worker(void *arg) {
    (void)arg;
    set_thread_name("BLOCK", -1);
    LOG("thread block_worker iniciada\n");
    queue_t *bq = &ctx.blocked_queue;
    while (keep_running) {
        pthread_mutex_lock(&bq->lock);
        while (keep_running && bq->size == 0)
            pthread_cond_wait(&bq->not_empty, &bq->lock);   // dorme ate haver bloqueados
        pthread_mutex_unlock(&bq->lock);
        if (!keep_running) break;
        check_blocked_queue(&ctx);
        usleep(TICKS_MS * 1000);
    }
    LOG("thread block_worker terminada\n");
    return NULL;
}

int main(int argc, char *argv[]) {
    int num_vpages = 16;
    int num_pframes = 10;
    int min_pages_threshold = 3;
    int random_seed = 1;

    setvbuf(stdout, NULL, _IOLBF, 0);      // uma linha de cada vez, mesmo para ficheiro
    set_thread_name("MAIN", -1);

    int res = parse_args(argc, argv, &num_vpages, &num_pframes, &min_pages_threshold, &random_seed);
    if (res > 0) return EXIT_SUCCESS;
    if (res < 0) return EXIT_FAILURE;
    if (num_vpages == INT_MAX || min_pages_threshold < 1 || min_pages_threshold > num_pframes) {
        fprintf(stderr, "Error: require 1 <= threshold <= pframes and vpages < INT_MAX\n");
        return EXIT_FAILURE;
    }
    set_random_seed((unsigned)random_seed);

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    printf("OSSIM: cores=%d, scheduler=%s", num_cores, get_sched_algo_str());
    if (get_sched_algo() == ALG_RR) printf(" (slice=%u ms)", sched_get_slice());
    if (get_sched_algo() == ALG_MLFQ)
        printf(" (niveis=%d, quanta=%u/%u/%u ms, boost=%u ms)", MLFQ_LEVELS,
               sched_quantum(0), sched_quantum(1), sched_quantum(2), sched_get_boost());
    printf(", eviction=%s, vpages=%d, pframes=%d, threshold=%d, seed=%d\n",
           get_eviction_algo_str(), num_vpages, num_pframes, min_pages_threshold, random_seed);

    queue_init(&ctx.command_queue);
    queue_init(&ctx.blocked_queue);
    pthread_mutex_init(&ctx.vm_lock, NULL);
    ctx.num_vpages = num_vpages;
    ctx.threshold = min_pages_threshold;

    ctx.frame_table = create_frame_table(num_pframes);
    if (ctx.frame_table == NULL) {
        fprintf(stderr, "Failed to create frame table\n");
        return EXIT_FAILURE;
    }

    ctx.server_fd = setup_server_socket(SOCKET_PATH);
    if (ctx.server_fd < 0) {
        fprintf(stderr, "Failed to set up server socket\n");
        return EXIT_FAILURE;
    }
    reset_time();
    sched_init();
    LOG("Scheduler server listening on %s...\n", SOCKET_PATH);

    /* Lancamento das threads: N core_worker + 1 command_worker + 1 block_worker. */
    pthread_t cmd_thread, block_thread;
    for (int i = 0; i < num_cores; i++) {
        cores[i].id = i;
        if (pthread_create(&cores[i].thread, NULL, core_worker, &cores[i]) != 0) {
            perror("pthread_create core_worker");
            return EXIT_FAILURE;
        }
    }
    if (pthread_create(&cmd_thread, NULL, command_worker, NULL) != 0 ||
        pthread_create(&block_thread, NULL, block_worker, NULL) != 0) {
        perror("pthread_create");
        return EXIT_FAILURE;
    }
    LOG("lancadas %d thread(s) core_worker + command_worker + block_worker\n", num_cores);

    /* A thread principal apenas espera pelo sinal de fim (Ctrl-C / SIGTERM). */
    while (keep_running) usleep(50 * 1000);

    LOG("[Signal] a terminar o simulador...\n");
    sched_shutdown();                                   // acorda os cores em espera
    pthread_mutex_lock(&ctx.blocked_queue.lock);
    pthread_cond_broadcast(&ctx.blocked_queue.not_empty);
    pthread_mutex_unlock(&ctx.blocked_queue.lock);

    for (int i = 0; i < num_cores; i++) pthread_join(cores[i].thread, NULL);
    pthread_join(cmd_thread, NULL);
    pthread_join(block_thread, NULL);

    for (int i = 0; i < num_cores; i++)
        printf("CORE%d stats: despachos=%u bursts=%u preempcoes=%u ocupado=%u ms\n",
               i, cores[i].dispatches, cores[i].bursts_done, cores[i].preemptions, cores[i].busy_ms);
    print_vm_stats();

    close(ctx.server_fd);
    unlink(SOCKET_PATH);
    destroy_swap(&ctx.swap);
    queue_destroy(&ctx.command_queue);
    queue_destroy(&ctx.blocked_queue);
    pthread_mutex_destroy(&ctx.vm_lock);
    printf("[Scheduler] Shutdown complete.\n");
    return 0;
}
