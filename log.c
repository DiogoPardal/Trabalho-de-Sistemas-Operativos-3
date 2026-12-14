#define _GNU_SOURCE
#include "log.h"

#include <pthread.h>

/* Nome da thread atual (thread-local: cada thread tem a sua copia). */
__thread char thread_name[16] = "MAIN";

void set_thread_name(const char *fmt, int id) {
    if (id >= 0) snprintf(thread_name, sizeof(thread_name), fmt, id);
    else snprintf(thread_name, sizeof(thread_name), "%s", fmt);
    /* Nome tambem visivel no sistema operativo (ex.: top -H, ps -T, debugger). */
#if defined(__APPLE__)
    pthread_setname_np(thread_name);
#elif defined(__linux__)
    pthread_setname_np(pthread_self(), thread_name);
#endif
}
