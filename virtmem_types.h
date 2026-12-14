#ifndef VIRTMEM_TYPES_H
#define VIRTMEM_TYPES_H

#include <stdint.h>
#include "uthash.h"

#define INVALID_PFN -1

/* Page table entry (uma por página virtual do processo) */
typedef struct pte_st {
    int32_t  pfn;        // pfn (physical frame number): frame física onde está mapeada, ou INVALID_PFN
    uint8_t  present:1;       // presente em RAM?
    uint8_t  referenced:1;    // marcado em cada acesso; NRU/CLOCK usam array_elem.use_bit
    uint8_t  dirty:1;         // escrita desde que foi carregada (precisa de swap-out)
    uint32_t last_accessed;   // tempo do último acesso; LRU usa array_elem.last_accessed
} pte_t;

/* Tabela de páginas por processo */
typedef struct page_table_st {
    uint32_t nvalid;         // número de entradas (inclui índice 0 de compatibilidade)
    pte_t   *ptes;           // índice = número da página virtual
} page_table_t;

/* Descritor de uma frame física */
typedef struct frame_desc_st {
    pte_t    *pte;               // PTE (page table entry) que ocupa esta frame
    int32_t   pid;            // processo dono
    uint32_t  vpn;            // página virtual que aqui está
} frame_desc_t;

/* Pilha de frames livres */
typedef struct free_stack_st {
    uint32_t *ids;
    int       max_size;
    int       top;
} free_stack_t;

/* Um elemento da estrutura de ordem de evicção (cobre FIFO, LRU e CLOCK) */
typedef struct array_elem_st {
    uint32_t pfn;
    uint8_t  use_bit;         // bit de referência usado por NRU e CLOCK
    uint64_t last_accessed;   // ordem dos acessos para LRU
    uint8_t  occupied;        // CLOCK: 0 = lugar vazio no anel (frame livre a espera da pagina nova)
} array_elem_t;

typedef struct array_st {
    array_elem_t *ids;
    int       max_size;
    int       last_index;     // ponteiro do relógio (CLOCK): próxima posição a examinar
    int       top;            // índice do último elemento válido
    unsigned  nru_accesses;  // acessos desde a última limpeza dos bits NRU
} array_t;

/* Tabela de frames física */
typedef struct frame_table_st {
    int           num_pframes;
    frame_desc_t *frames;
    free_stack_t  free_stack;
    array_t       eviction_order;
} frame_table_t;

/* Uma página guardada em swap (backing store) */
typedef struct swapped_page_st {
    uint64_t page_id;         // chave: (pid << 32) | vpn
    uint8_t  dirty:1;
    uint32_t last_accessed;
    UT_hash_handle hh;
} swapped_page_t;

typedef struct swap_hash_st {
    int      num_swapped;
    uint32_t last_swap_time_ms;
    swapped_page_t *pages;   // hash table (uthash)
} swap_hash_t;

#endif
