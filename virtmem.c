//
// Subsistema de memória virtual.
// Trabalho 3: todas as funções que alteram a frame table, o swap ou os contadores
// são chamadas com o vm_lock (ver ossim.c / queue.c), porque são partilhados pelos cores.
//

#include "virtmem_types.h"
#include "virtmem.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#include "queue.h"
#include "log.h"

/* A ordem dos nomes corresponde ao enum eviction_algo_en. */
const char* eviction_algo_str[] = { "FIFO", "RANDOM", "LRU", "NRU", "CLOCK", NULL };

static eviction_algo_en eviction_algo = FIFO;

static int npageacc = 0;
static int npagefaults = 0;
static int nswapin = 0;
static int nswapout = 0;
static uint64_t lru_access_order = 0;

int set_eviction_algo(const char *ev_str) {
    for (int i = 0; eviction_algo_str[i] != NULL; i++) {
        if (strcasecmp(eviction_algo_str[i], ev_str) == 0) {
            eviction_algo = (eviction_algo_en) i;
            return eviction_algo;
        }
    }
    return -1;
}

const char *get_eviction_algo_str(void) {
    return eviction_algo_str[eviction_algo];
}

void set_random_seed(unsigned seed) { srand(seed); }

/* ------------------------------------------------------------------ */
/* Criação de estruturas                                              */
/* ------------------------------------------------------------------ */

frame_table_t *create_frame_table(int num_pframes) {
    if (num_pframes <= 0) {
        LOG("create_frame_table: invalid num_pframes=%d\n", num_pframes);
        return NULL;
    }

    frame_table_t *ft = malloc(sizeof(frame_table_t));
    if (!ft) {
        LOG("Cannot allocate memory for frame table\n");
        return NULL;
    }

    ft->frames = calloc((size_t)num_pframes, sizeof(frame_desc_t));
    if (!ft->frames) {
        LOG("Cannot allocate memory for frame descriptors\n");
        free(ft);
        return NULL;
    }
    ft->num_pframes = num_pframes;

    if (init_free_stack(&ft->free_stack, num_pframes) < 0) {
        free(ft->frames);
        free(ft);
        return NULL;
    }
    if (init_eviction_arr(&ft->eviction_order, num_pframes) < 0) {
        LOG("Cannot allocate memory for eviction order\n");
        free(ft->free_stack.ids);
        free(ft->frames);
        free(ft);
        return NULL;
    }
    return ft;
}

int create_page_table(page_table_t *pt, int num_vpages) {
    if (pt == NULL || num_vpages <= 0) {
        LOG("Invalid page table\n");
        return -1;
    }
    pt->ptes = malloc((size_t)num_vpages * sizeof(pte_t));
    if (pt->ptes == NULL) {
        LOG("Cannot allocate memory for page table\n");
        return -1;
    }
    pt->nvalid = num_vpages;
    for (int i = 0; i < num_vpages; ++i) {
        pt->ptes[i].pfn = INVALID_PFN;
        pt->ptes[i].present = 0;
        pt->ptes[i].referenced = 0;
        pt->ptes[i].dirty = 0;
        pt->ptes[i].last_accessed = 0;
    }
    return 0;
}

int is_active(pte_t *page) {
    return page != NULL && page->present;
}

int is_valid(pte_t *page) {
    return page != NULL && page->pfn != INVALID_PFN;
}

pte_t *find_page(page_table_t *pt, int32_t vpn) {
    if (pt == NULL || vpn < 0 || (uint32_t)vpn >= pt->nvalid) {
        return NULL;
    }
    return &pt->ptes[vpn];
}

/* ------------------------------------------------------------------ */
/* Pilha de frames livres                                            */
/* ------------------------------------------------------------------ */

int init_free_stack(free_stack_t *stack, int num_pframes) {
    if (stack == NULL || num_pframes <= 0) {
        LOG("Invalid free stack\n");
        return -1;
    }
    stack->ids = malloc((size_t)num_pframes * sizeof(uint32_t));
    if (stack->ids == NULL) {
        LOG("Cannot allocate memory for free stack\n");
        return -1;
    }
    stack->top = num_pframes - 1;
    stack->max_size = num_pframes;
    for (int i = 0; i < num_pframes; ++i) stack->ids[i] = i;
    return 0;
}

int push_free_frame(free_stack_t *stack, int pfn) {
    if (stack == NULL || pfn < 0 || stack->top >= (stack->max_size - 1)) {
        return 0;
    }
    stack->ids[++(stack->top)] = (uint32_t)pfn;
    return 1;
}

// FIFO na prática: devolve o elemento mais antigo (fundo) e faz shift.
int pop_free_frame(free_stack_t *stack) {
    if (stack == NULL || stack->top < 0) return INVALID_PFN;
    int pfn = stack->ids[0];
    for (int i = 1; i <= stack->top; ++i) stack->ids[i - 1] = stack->ids[i];
    stack->top--;
    return pfn;
}

/* ------------------------------------------------------------------ */
/* Swap (backing store)                                              */
/* ------------------------------------------------------------------ */

int swap_out(swap_hash_t *swap, frame_desc_t *fd) {
    pte_t *pte = fd->pte;
    uint64_t page_key = (((uint64_t)fd->pid) << 32) | ((uint64_t)fd->vpn);

    // B4: se a página já lá está (foi swap-in sem apagar), atualiza no lugar.
    swapped_page_t *existing = NULL;
    HASH_FIND(hh, swap->pages, &page_key, sizeof(uint64_t), existing);
    if (existing) {
        existing->dirty = pte->dirty;
        existing->last_accessed = pte->last_accessed;
        nswapout++;
        LOG("[VM] swap-out pid=%d pagina=%u (atualiza copia existente)\n", fd->pid, fd->vpn);
        return 0;
    }

    swapped_page_t *swapped_page = malloc(sizeof(swapped_page_t));
    if (!swapped_page) {
        LOG("Cannot allocate memory for swapped page\n");
        return -1;
    }
    swapped_page->page_id = page_key;
    swapped_page->dirty = pte->dirty;
    swapped_page->last_accessed = pte->last_accessed;
    HASH_ADD(hh, swap->pages, page_id, sizeof(uint64_t), swapped_page);
    swap->num_swapped += 1;
    nswapout++;
    LOG("[VM] swap-out pid=%d pagina=%u\n", fd->pid, fd->vpn);
    return 0;
}

void destroy_swap(swap_hash_t *swap) {
    if (swap == NULL) return;
    swapped_page_t *swapped_page, *tmp;
    HASH_ITER(hh, swap->pages, swapped_page, tmp) {
        HASH_DEL(swap->pages, swapped_page);
        free(swapped_page);
    }
    swap->num_swapped = 0;
}

int swap_in(swap_hash_t *swap, frame_desc_t *fd) {
    pte_t *pte = fd->pte;
    uint64_t page_key = (((uint64_t)fd->pid) << 32) | ((uint64_t)fd->vpn);
    swapped_page_t *swapped_page = NULL;
    HASH_FIND(hh, swap->pages, &page_key, sizeof(uint64_t), swapped_page);
    if (!swapped_page) {
        LOG("vpn %d of process %d not found in swap\n", fd->vpn, fd->pid);
        return -1;
    }
    // A cópia em swap mantém-se: a página volta limpa e, se não for escrita,
    // não precisa de ser escrita outra vez na próxima evicção.
    pte->dirty = 0;
    pte->last_accessed = swapped_page->last_accessed;
    nswapin++;
    LOG("[VM] swap-in pid=%d pagina=%u\n", fd->pid, fd->vpn);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Pedido e evicção de páginas                                       */
/* ------------------------------------------------------------------ */

pte_t *page_request(pcb_t *pcb, frame_table_t *frame_table, swap_hash_t *swap, int vpn) {
    uint32_t current_time_ms = now_ms();
    npageacc++;

    pte_t *pte = find_page(&pcb->page_table, vpn);
    if (pte == NULL) {
        LOG("ERROR: invalid vpn %d for process %d\n", vpn, pcb->pid);
        return NULL;
    }

    if (is_active(pte)) {                       // page hit
        LOG("[VM] pid=%d pagina=%d HIT frame=%d\n", pcb->pid, vpn, pte->pfn);
        update_eviction_array(&frame_table->eviction_order, pte->pfn, current_time_ms);
        return pte;
    }

    npagefaults++;
    LOG("[VM] pid=%d pagina=%d FALTA DE PAGINA\n", pcb->pid, vpn);

    if (is_valid(pte)) {                        // está em swap
        int32_t next_pfn = pop_free_frame(&frame_table->free_stack);
        if (next_pfn == INVALID_PFN) {     // B2
            LOG("ERROR: no free pframe to swap in vpn %d of process %d\n", vpn, pcb->pid);
            return NULL;
        }
        frame_desc_t *fd = &frame_table->frames[next_pfn];
        fd->pte = pte;
        fd->pid = pcb->pid;
        fd->vpn = vpn;
        if (swap_in(swap, fd) < 0) {
            LOG("WARNING: swap-in failed for vpn %d of process %d\n", vpn, pcb->pid);
        }
        pte->pfn = next_pfn;
        update_eviction_array(&frame_table->eviction_order, next_pfn, current_time_ms);
        return pte;
    }

    // Página nunca alocada → alocar frame livre
    int32_t next_pfn = pop_free_frame(&frame_table->free_stack);
    if (next_pfn == INVALID_PFN) {          // B2
        LOG("ERROR: no free pframe to allocate vpn %d of process %d\n", vpn, pcb->pid);
        return NULL;
    }
    frame_desc_t *fd = &frame_table->frames[next_pfn];
    pte->pfn = next_pfn;
    fd->pte = pte;
    fd->pid = pcb->pid;
    fd->vpn = vpn;
    fd->pte->dirty = 1;                          // páginas novas nascem "dirty"
    update_eviction_array(&frame_table->eviction_order, next_pfn, current_time_ms);
    return pte;
}

int page_eviction(frame_table_t *frame_table, swap_hash_t *swap, int32_t min_pages_threshold) {
    while (frame_table->free_stack.top + 1 < min_pages_threshold) {
        /* Apresenta a informação usada na escolha, antes de alterar a lista. */
        array_t *order = &frame_table->eviction_order;
        for (int i = 0; i <= order->top; i++) {
            const array_elem_t *candidate = &order->ids[i];
            const frame_desc_t *frame = &frame_table->frames[candidate->pfn];
            if (!candidate->occupied || !frame->pte) {
                LOG("[VM] candidato pos=%d frame=%u (vazia)%s\n", i, candidate->pfn,
                    eviction_algo == CLOCK && i == order->last_index ? " <- ponteiro" : "");
                continue;
            }
            char extra[64] = "";
            if (eviction_algo == LRU)
                snprintf(extra, sizeof(extra), " ultimo_acesso=%llu", (unsigned long long)candidate->last_accessed);
            if (eviction_algo == CLOCK && i == order->last_index) snprintf(extra, sizeof(extra), " <- ponteiro");
            LOG("[VM] candidato pos=%d frame=%u pid=%d pagina=%u R=%u dirty=%u%s\n",
                i, candidate->pfn, frame->pid, frame->vpn, candidate->use_bit, frame->pte->dirty, extra);
        }
        int evict_pfn = evict(frame_table);
        if (evict_pfn == INVALID_PFN) {
            LOG("No pframe to evict!\n");
            return -1;
        }
        frame_desc_t *fd = &frame_table->frames[evict_pfn];
        pte_t *pte = fd->pte;
        if (!pte) {
            LOG("pfn %d has no valid vpn to evict!\n", evict_pfn);
            continue;
        }
        LOG("[VM] %s VITIMA: pid=%d pagina=%u frame=%d dirty=%d%s\n", get_eviction_algo_str(), fd->pid, fd->vpn, evict_pfn, pte->dirty, pte->dirty ? " -> swap-out" : " -> descartada (limpa)");
        pte->present = 0;
        if (pte->dirty) {
            if (swap_out(swap, fd) < 0) {
                LOG("Failed to swap out vpn %d of process %d\n", fd->vpn, fd->pid);
            }
        }
        push_free_frame(&frame_table->free_stack, evict_pfn);
        /* A frame ficou livre. Limpar o descritor evita contá-la novamente
         * quando o processo terminar; a PTE continua a identificar o swap. */
        fd->pte = NULL;
        fd->pid = -1;
        fd->vpn = 0;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Libertação de páginas quando o processo termina                   */
/* ------------------------------------------------------------------ */

int free_frames_from_memory(frame_table_t *frame_table, int32_t pid) {
    int count = 0;
    for (int i = 0; i < frame_table->num_pframes; i++) {
        frame_desc_t *fd = &frame_table->frames[i];
        if (fd->pid == pid) {
            push_free_frame(&frame_table->free_stack, i);
            remove_from_eviction_array(&frame_table->eviction_order, i);   // B3
            if (fd->pte) fd->pte->pfn = INVALID_PFN;
            fd->pte = NULL;
            fd->pid = -1;
            fd->vpn = 0;
            count++;
        }
    }
    return count;
}

int swap_del(swap_hash_t *swap, int32_t pid, int32_t vpn) {
    uint64_t page_key = (((uint64_t)pid) << 32) | ((uint64_t)vpn);
    swapped_page_t *swapped_page = NULL;
    HASH_FIND(hh, swap->pages, &page_key, sizeof(uint64_t), swapped_page);
    if (!swapped_page) return 0;
    HASH_DEL(swap->pages, swapped_page);
    free(swapped_page);
    swap->num_swapped -= 1;
    return 1;
}

int free_frames_from_swap(swap_hash_t *swap, int32_t pid, int32_t pages) {
    int count = 0;
    for (int i = 0; i < pages; i++) count += swap_del(swap, pid, i);
    return count;
}

void free_pages(frame_table_t *frame_table, swap_hash_t *swap, pcb_t *pcb) {
    int mem = free_frames_from_memory(frame_table, pcb->pid);
    int sw  = free_frames_from_swap(swap, pcb->pid, pcb->page_table.nvalid);
    for (uint32_t i = 0; i < pcb->page_table.nvalid; i++) {
        pcb->page_table.ptes[i].pfn = INVALID_PFN;
        pcb->page_table.ptes[i].present = 0;
    }
    LOG("[VM] processo %d terminou: libertadas %d frames da RAM e %d paginas do swap\n", pcb->pid, mem, sw);
}

void print_vm_stats(void) {
    LOG("%s stats: accesses=%d faults=%d swap-in=%d swap-out=%d fault-rate=%.3f\n",
           get_eviction_algo_str(), npageacc, npagefaults, nswapin, nswapout,
           npageacc ? (float)npagefaults / (float)npageacc : 0.0f);
}

/* ------------------------------------------------------------------ */
/* Estrutura de ordem de evicção                                     */
/* ------------------------------------------------------------------ */

int init_eviction_arr(array_t *array, int num_pframes) {
    if (array == NULL || num_pframes <= 0) return -1;
    array->ids = malloc((size_t)num_pframes * sizeof(array_elem_t));
    if (array->ids == NULL) {
        LOG("Cannot allocate memory for eviction array\n");
        return -1;
    }
    array->top = -1;
    array->max_size = num_pframes;
    array->last_index = 0;
    array->nru_accesses = 0;
    return 0;
}

/**
 * FIFO: devolve a frame que está há mais tempo carregada (a da frente) e faz shift.
 */
int32_t fifo_eviction(array_t *fifo) {
    if (fifo == NULL || fifo->top < 0) return INVALID_PFN;
    int32_t pfn = fifo->ids[0].pfn;
    for (int i = 1; i <= fifo->top; ++i) {
        fifo->ids[i - 1] = fifo->ids[i];
    }
    fifo->top--;
    return pfn;
}

/* LRU- escolhe a vitima (Least Recently Used): escolhe a frame cujo último acesso ocorreu
 * há mais tempo. O campo last_accessed guarda a ordem de cada acesso,
 * garantindo uma ordem distinta mesmo para acessos no mesmo milissegundo. */
int32_t lru_eviction(array_t *array) {
    if (array == NULL || array->top < 0) return INVALID_PFN;

    /* Começamos pela primeira frame e de seguida procuramos o menor número de acesso. */
    int least_recent_index = 0;
    /*Sempre que encontra uma ordem de menor acesso atualiza o index da vitima*/
    for (int i = 1; i <= array->top; i++) {
        if (array->ids[i].last_accessed < array->ids[least_recent_index].last_accessed)
            least_recent_index = i;
    }

    /* Removemos a vítima da lista, compactando as posições seguintes. */
    int32_t victim_pfn = array->ids[least_recent_index].pfn;
    for (int i = least_recent_index; i < array->top; i++)
        array->ids[i] = array->ids[i + 1];
    array->top--;
    return victim_pfn;
}

/* RANDOM: sorteia uma posição entre as frames atualmente ocupadas. */
int32_t random_eviction(array_t *array) {
    if (array == NULL || array->top < 0) return INVALID_PFN;
    /*O operador % dá o resto da divisão. Ao dividir por 3,
     *o resto só pode ser 0, 1 ou 2 que são as posições possíveis.*/
    int index = rand() % (array->top + 1);
    int32_t victim_pfn = array->ids[index].pfn;
    LOG("[RANDOM] posicao escolhida=%d de %d\n", index, array->top + 1);
    for (int i = index; i < array->top; i++) array->ids[i] = array->ids[i + 1];
    array->top--;
    return victim_pfn;
}

/* NRU: em cada período de quatro acessos, começam novos bits de referência. */
void nru_prepare_access(array_t *array) {
    if (eviction_algo != NRU || !array) return;
    if (array->nru_accesses == 4) {
        for (int i = 0; i <= array->top; i++) array->ids[i].use_bit = 0;
        array->nru_accesses = 0;
        LOG("[NRU] inicio de periodo: bits de referencia limpos\n");
    }
    array->nru_accesses++;
}

/* NRU (Not Recently Used): cada frame pertence a uma classe 2*R + M
 *   classe 0: R=0 M=0  (nao referenciada, limpa)      <- melhor vitima
 *   classe 1: R=0 M=1  (nao referenciada, modificada)
 *   classe 2: R=1 M=0  (referenciada, limpa)
 *   classe 3: R=1 M=1  (referenciada, modificada)     <- pior vitima
 * Escolhe a primeira frame (pela ordem de carregamento) da classe mais baixa.
 * Os bits R sao limpos no inicio de cada periodo (ver nru_prepare_access). */
int32_t nru_eviction(frame_table_t *ft) {
    array_t *array = &ft->eviction_order;
    if (array == NULL || array->top < 0) return INVALID_PFN;
    int best = -1, best_class = 4;
    for (int i = 0; i <= array->top; i++) {
        const frame_desc_t *fd = &ft->frames[array->ids[i].pfn];
        int r = array->ids[i].use_bit ? 1 : 0;
        int m = (fd->pte && fd->pte->dirty) ? 1 : 0;
        int cls = 2 * r + m;
        LOG("[NRU] frame=%u pid=%d pagina=%u R=%d M=%d -> classe %d\n",
            array->ids[i].pfn, fd->pid, fd->vpn, r, m, cls);
        if (cls < best_class) { best_class = cls; best = i; }
    }
    int32_t victim_pfn = array->ids[best].pfn;
    LOG("[NRU] escolhida frame=%d: primeira da classe mais baixa (%d)\n", victim_pfn, best_class);
    for (int i = best; i < array->top; i++) array->ids[i] = array->ids[i + 1];
    array->top--;
    return victim_pfn;
}

/* CLOCK: anel fixo de frames (uma posição por frame física).
 * O ponteiro percorre o anel; bit 1 recebe segunda oportunidade e passa a 0;
 * bit 0 identifica a vítima. A posição da vítima NÃO é removida do anel: fica
 * vazia e a página nova carregada nessa frame ocupa o mesmo lugar. O ponteiro
 * avança para a posição seguinte à da vítima.
 * (Correção ao Trabalho 2, onde a vítima era retirada da lista e a página nova
 * ia para o fim, ficando numa posição errada em relação ao ponteiro.) */
int32_t clock_eviction(array_t *array) {
    if (array == NULL || array->top < 0) return INVALID_PFN;
    int n = array->top + 1;
    int index = array->last_index;
    if (index < 0 || index >= n) index = 0;
    /* No máximo duas voltas: na primeira todos os bits ficam a 0. */
    for (int steps = 0; steps <= 2 * n; steps++) {
        array_elem_t *e = &array->ids[index];
        if (e->occupied) {
            if (e->use_bit == 0) {
                int32_t victim_pfn = (int32_t)e->pfn;
                e->occupied = 0;               // o lugar fica para a página nova
                array->last_index = index + 1; // pode ser n: volta a 0 na próxima procura
                LOG("[CLOCK] frame=%d bit=0: vitima (o lugar %d fica para a pagina nova; ponteiro avanca para %d)\n",
                    victim_pfn, index, (index + 1) % n);
                return victim_pfn;
            }
            LOG("[CLOCK] frame=%u bit=1: segunda oportunidade\n", e->pfn);
            e->use_bit = 0;
        }
        index = (index + 1) % n;
    }
    return INVALID_PFN;
}

/**
 * Regista um acesso a `pfn` na estrutura de ordem de evicção.
 * No LRU, cada acesso recebe um número de ordem crescente, mesmo quando
 * vários acessos ocorrem no mesmo milissegundo. FIFO mantém a ordem de entrada.
 */
int update_eviction_array(array_t *eviction_arr, int pfn, uint32_t current_time_ms) {
    if (eviction_arr == NULL || pfn < 0) return 0;
    uint64_t access_order = eviction_algo == LRU ? ++lru_access_order : current_time_ms;
    /** procura na lista o frame **/
    for (int i = 0; i <= eviction_arr->top; i++) {
        /** se encontrou atualiza o last_accesed com a nova ordem, se for recem ocupada add a lista e guarda a ordem  **/
        if (eviction_arr->ids[i].pfn == (uint32_t)pfn) {
            eviction_arr->ids[i].last_accessed = access_order;
            eviction_arr->ids[i].use_bit = 1;
            eviction_arr->ids[i].occupied = 1;   // CLOCK: a página nova ocupa o lugar da vítima
            return 1;
        }
    }
    if (eviction_arr->top >= eviction_arr->max_size - 1) return 0;
    eviction_arr->top++;
    eviction_arr->ids[eviction_arr->top].pfn     = pfn;
    eviction_arr->ids[eviction_arr->top].last_accessed = access_order;
    eviction_arr->ids[eviction_arr->top].use_bit       = 1;
    eviction_arr->ids[eviction_arr->top].occupied      = 1;
    return 1;
}

/**
 * B3: retira `pfn` da estrutura de ordem de evicção (quando a frame é
 * libertada porque o processo terminou).
 */
void remove_from_eviction_array(array_t *eviction_arr, int pfn) {
    if (eviction_arr == NULL) return;
    for (int i = 0; i <= eviction_arr->top; i++) {
        if (eviction_arr->ids[i].pfn == (uint32_t)pfn) {
            if (eviction_algo == CLOCK) {        // o anel mantém o lugar da frame
                eviction_arr->ids[i].occupied = 0;
                eviction_arr->ids[i].use_bit = 0;
                return;
            }
            for (int j = i + 1; j <= eviction_arr->top; j++) {
                eviction_arr->ids[j - 1] = eviction_arr->ids[j];
            }
            eviction_arr->top--;
            if (i < eviction_arr->last_index) eviction_arr->last_index--;
            if (eviction_arr->last_index > eviction_arr->top) {
                eviction_arr->last_index = 0;
            }
            return;
        }
    }
}

int evict(frame_table_t *ft) {
    array_t *eviction_arr = &ft->eviction_order;
    switch (eviction_algo) {
        case FIFO:
            return fifo_eviction(eviction_arr);
        case RANDOM:
            return random_eviction(eviction_arr);
        case LRU:
            return lru_eviction(eviction_arr);
        case NRU:
            return nru_eviction(ft);
        case CLOCK:
            return clock_eviction(eviction_arr);
        default:
            LOG("Eviction algorithm '%s' not implemented yet\n", get_eviction_algo_str());
            return INVALID_PFN;
    }
}
