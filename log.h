#ifndef LOG_H
#define LOG_H

/*
 * Logging partilhado pelas threads do simulador.
 *
 * Cada linha começa com o tempo de simulação (ms desde o arranque) e com o nome
 * da thread que a escreveu (MAIN, CMD, BLOCK, CORE0, CORE1, ...). Assim é
 * possível ver no log que as threads executam de forma independente e em que
 * core é tomada cada decisão de escalonamento ou de substituição de páginas.
 *
 * A escrita de uma linha completa é feita com flockfile/funlockfile, para que
 * as linhas de threads diferentes não se misturem.
 */

#include <stdio.h>
#include <stdint.h>

extern __thread char thread_name[16];

uint32_t now_ms(void);
void set_thread_name(const char *fmt, int id);

#define LOG(fmt, ...) do {                                              \
        flockfile(stdout);                                              \
        printf("[%6u ms][%-5s] " fmt, now_ms(), thread_name, ##__VA_ARGS__); \
        funlockfile(stdout);                                            \
    } while (0)

#endif // LOG_H
