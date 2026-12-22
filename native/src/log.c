#define _GNU_SOURCE

#include "uhidbridge/log.h"

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static pthread_mutex_t g_log_lock = PTHREAD_MUTEX_INITIALIZER;
static uhid_log_fn g_log_fn = NULL;
static void *g_log_ctx = NULL;
static uhid_log_level g_log_min_level = UHID_LOG_INFO;

static const char *level_name(uhid_log_level level)
{
    switch (level) {
    case UHID_LOG_ERROR:
        return "ERROR";
    case UHID_LOG_WARN:
        return "WARN";
    case UHID_LOG_INFO:
        return "INFO";
    case UHID_LOG_DEBUG:
        return "DEBUG";
    default:
        return "LOG";
    }
}

void uhid_log_set_handler(uhid_log_fn fn, void *ctx, uhid_log_level min_level)
{
    pthread_mutex_lock(&g_log_lock);
    g_log_fn = fn;
    g_log_ctx = ctx;
    g_log_min_level = min_level;
    pthread_mutex_unlock(&g_log_lock);
}

void uhid_log_set_min_level(uhid_log_level min_level)
{
    pthread_mutex_lock(&g_log_lock);
    g_log_min_level = min_level;
    pthread_mutex_unlock(&g_log_lock);
}

void uhid_log(uhid_log_level level, const char *fmt, ...)
{
    char message[768];
    va_list ap;

    pthread_mutex_lock(&g_log_lock);
    if (level > g_log_min_level) {
        pthread_mutex_unlock(&g_log_lock);
        return;
    }
    va_start(ap, fmt);
    vsnprintf(message, sizeof(message), fmt, ap);
    va_end(ap);

    if (g_log_fn != NULL) {
        g_log_fn(g_log_ctx, level, message);
    } else {
        fprintf(stderr, "[uhid][%s] %s\n", level_name(level), message);
    }
    pthread_mutex_unlock(&g_log_lock);
}
