/*
 * Tiny thread-safe logger. Secrets (PSK, nonces, HID payloads) must never be
 * passed to these functions. Phase 3 can install a handler that forwards to
 * Android's logcat through JNI if desired; the default writes to stderr.
 */
#ifndef UHIDBRIDGE_LOG_H
#define UHIDBRIDGE_LOG_H

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    UHID_LOG_ERROR = 0,
    UHID_LOG_WARN = 1,
    UHID_LOG_INFO = 2,
    UHID_LOG_DEBUG = 3,
} uhid_log_level;

typedef void (*uhid_log_fn)(void *ctx, uhid_log_level level, const char *message);

void uhid_log_set_handler(uhid_log_fn fn, void *ctx, uhid_log_level min_level);
void uhid_log_set_min_level(uhid_log_level min_level);
void uhid_log(uhid_log_level level, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

#ifdef __cplusplus
}
#endif

#endif /* UHIDBRIDGE_LOG_H */
