/*
 * JNI surface for com.codingme.wifihid.shizuku.NativeBridge.
 *
 * Loaded inside the Shizuku UserService process (uid 2000, shell). The app
 * process only ever calls start/stop/getStatus through the tiny IUhidBridge
 * AIDL interface; HID reports never cross Binder.
 *
 * Thread-safety: a single mutex guards the server handle. uhid_server_stop()
 * blocks until the event loop has released all devices, so getStatus() may
 * wait a few milliseconds while a stop is in progress.
 */
#include <jni.h>
#include <android/log.h>
#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <linux/input.h>

#include "uhidbridge/crypto.h"
#include "uhidbridge/log.h"
#include "uhidbridge/selfcheck.h"
#include "uhidbridge/server.h"

#ifndef BUS_VIRTUAL
#define BUS_VIRTUAL 0x06
#endif

#define JNI_FN(name) Java_com_codingme_wifihid_shizuku_NativeBridge_##name

/* Numeric status array layout shared with BridgeStatus.fromNative(). */
#define STATUS_FIELD_COUNT 22

#define SELFCHECK_MSG_MAX 384

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static uhid_server *g_server = NULL;
static int g_last_error_code = 0;
static char g_last_error[256];
static int g_selfcheck_code = -1;
static char g_selfcheck_msg[SELFCHECK_MSG_MAX];

static void android_log_handler(void *ctx, uhid_log_level level, const char *message)
{
    int prio;

    (void)ctx;
    switch (level) {
    case UHID_LOG_ERROR:
        prio = ANDROID_LOG_ERROR;
        break;
    case UHID_LOG_WARN:
        prio = ANDROID_LOG_WARN;
        break;
    case UHID_LOG_DEBUG:
        prio = ANDROID_LOG_DEBUG;
        break;
    case UHID_LOG_INFO:
    default:
        prio = ANDROID_LOG_INFO;
        break;
    }
    __android_log_print(prio, "wifi-hid-native", "%s", message);
}

static void set_last_error_locked(int code, const char *message)
{
    g_last_error_code = code;
    if (message == NULL) {
        g_last_error[0] = '\0';
    } else {
        snprintf(g_last_error, sizeof(g_last_error), "%s", message);
    }
}

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM *vm, void *reserved)
{
    (void)vm;
    (void)reserved;
    /* Route native logs to logcat; the default handler would write to stderr. */
    uhid_log_set_handler(android_log_handler, NULL, UHID_LOG_INFO);
    return JNI_VERSION_1_6;
}

JNIEXPORT jint JNICALL JNI_FN(nativeStart)(JNIEnv *env, jclass clazz,
                                          jstring jbind_addr, jint jport,
                                          jbyteArray jpsk, jboolean juse_usb,
                                          jstring jname)
{
    uhid_server_config cfg;
    uhid_server *server = NULL;
    char err[256];
    jbyte psk_bytes[64];
    jsize psk_len;
    const char *bind_utf = NULL;
    const char *name_utf = NULL;
    int rc;

    (void)clazz;
    memset(&cfg, 0, sizeof(cfg));
    memset(psk_bytes, 0, sizeof(psk_bytes));
    err[0] = '\0';

    if (jpsk == NULL) {
        return UHID_SERVER_ERR_INVALID_ARG;
    }
    psk_len = (*env)->GetArrayLength(env, jpsk);
    if (psk_len != 32) {
        pthread_mutex_lock(&g_lock);
        set_last_error_locked(UHID_SERVER_ERR_INVALID_ARG,
                              "PSK must be exactly 32 bytes");
        pthread_mutex_unlock(&g_lock);
        return UHID_SERVER_ERR_INVALID_ARG;
    }
    if (jport < 0 || jport > 65535) {
        return UHID_SERVER_ERR_INVALID_ARG;
    }
    (*env)->GetByteArrayRegion(env, jpsk, 0, 32, psk_bytes);

    if (jbind_addr != NULL) {
        bind_utf = (*env)->GetStringUTFChars(env, jbind_addr, NULL);
    }
    if (jname != NULL) {
        name_utf = (*env)->GetStringUTFChars(env, jname, NULL);
    }

    pthread_mutex_lock(&g_lock);
    if (g_server != NULL) {
        set_last_error_locked(UHID_SERVER_ERR_INVALID_ARG,
                              "bridge is already running; stop it first");
        pthread_mutex_unlock(&g_lock);
        if (bind_utf != NULL) {
            (*env)->ReleaseStringUTFChars(env, jbind_addr, bind_utf);
        }
        if (name_utf != NULL) {
            (*env)->ReleaseStringUTFChars(env, jname, name_utf);
        }
        crypto_secure_zero(psk_bytes, sizeof(psk_bytes));
        return UHID_SERVER_ERR_INVALID_ARG;
    }

    if (bind_utf != NULL) {
        snprintf(cfg.bind_addr, sizeof(cfg.bind_addr), "%s", bind_utf);
    }
    if (name_utf != NULL) {
        snprintf(cfg.name, sizeof(cfg.name), "%s", name_utf);
    }
    cfg.port = (uint16_t)jport;
    cfg.bus = juse_usb ? BUS_USB : BUS_VIRTUAL;
    memcpy(cfg.psk, psk_bytes, 32);
    crypto_secure_zero(psk_bytes, sizeof(psk_bytes));

    rc = uhid_server_start(&cfg, &server, err, sizeof(err));
    crypto_secure_zero(&cfg, sizeof(cfg));
    if (bind_utf != NULL) {
        (*env)->ReleaseStringUTFChars(env, jbind_addr, bind_utf);
    }
    if (name_utf != NULL) {
        (*env)->ReleaseStringUTFChars(env, jname, name_utf);
    }

    if (rc != 0) {
        int code = UHID_SERVER_ERR_INTERNAL;

        if (rc == -EINVAL) {
            code = UHID_SERVER_ERR_INVALID_ARG;
        } else if (rc == -EADDRINUSE || rc == -EACCES || rc == -EADDRNOTAVAIL) {
            code = UHID_SERVER_ERR_BIND;
        } else if (rc == -ENOMEM) {
            code = UHID_SERVER_ERR_RANDOM;
        }
        set_last_error_locked(code, err[0] != '\0' ? err : "failed to start server");
        uhid_log(UHID_LOG_ERROR, "nativeStart failed (%d): %s", code,
                 err[0] != '\0' ? err : "unknown error");
        pthread_mutex_unlock(&g_lock);
        return code;
    }

    g_server = server;
    set_last_error_locked(UHID_SERVER_OK, "");
    g_last_error[0] = '\0';
    pthread_mutex_unlock(&g_lock);
    return UHID_SERVER_OK;
}

JNIEXPORT void JNICALL JNI_FN(nativeStop)(JNIEnv *env, jclass clazz)
{
    (void)env;
    (void)clazz;

    pthread_mutex_lock(&g_lock);
    if (g_server != NULL) {
        uhid_server_destroy(g_server); /* stop + release devices + wipe PSK */
        g_server = NULL;
    }
    pthread_mutex_unlock(&g_lock);
}

JNIEXPORT jlongArray JNICALL JNI_FN(nativeGetStatus)(JNIEnv *env, jclass clazz)
{
    uhid_server_status st;
    jlong values[STATUS_FIELD_COUNT];
    jlongArray out;

    (void)clazz;
    memset(&st, 0, sizeof(st));

    pthread_mutex_lock(&g_lock);
    if (g_server != NULL) {
        uhid_server_get_status(g_server, &st);
    } else {
        st.state = UHID_SERVER_STOPPED;
        st.last_error = g_last_error_code;
    }
    pthread_mutex_unlock(&g_lock);

    memset(values, 0, sizeof(values));
    values[0] = st.state;
    values[1] = st.port;
    values[2] = st.bus;
    values[3] = st.client_connected ? 1 : 0;
    values[4] = st.kbd_enabled ? 1 : 0;
    values[5] = st.mouse_enabled ? 1 : 0;
    values[6] = st.active_config;
    values[7] = st.kbd_led;
    values[8] = st.last_error;
    values[9] = (jlong)st.total_connections;
    values[10] = (jlong)st.auth_ok;
    values[11] = (jlong)st.auth_fail;
    values[12] = (jlong)st.auth_timeouts;
    values[13] = (jlong)st.protocol_errors;
    values[14] = (jlong)st.heartbeat_timeouts;
    values[15] = (jlong)st.takeovers;
    values[16] = (jlong)st.disconnects;
    values[17] = (jlong)st.device_errors;
    values[18] = (jlong)st.kbd_reports;
    values[19] = (jlong)st.mouse_reports;
    values[20] = (jlong)st.dropped_reports;
    values[21] = (jlong)st.kbd_led_events;

    out = (*env)->NewLongArray(env, STATUS_FIELD_COUNT);
    if (out == NULL) {
        return NULL; /* OutOfMemoryError pending */
    }
    (*env)->SetLongArrayRegion(env, out, 0, STATUS_FIELD_COUNT, values);
    return out;
}

JNIEXPORT jstring JNICALL JNI_FN(nativeGetClientAddress)(JNIEnv *env, jclass clazz)
{
    uhid_server_status st;
    char addr[64];

    (void)clazz;
    memset(&st, 0, sizeof(st));
    pthread_mutex_lock(&g_lock);
    if (g_server != NULL) {
        uhid_server_get_status(g_server, &st);
    }
    pthread_mutex_unlock(&g_lock);
    snprintf(addr, sizeof(addr), "%s", st.client_addr);
    return (*env)->NewStringUTF(env, addr);
}

JNIEXPORT jstring JNICALL JNI_FN(nativeGetLastError)(JNIEnv *env, jclass clazz)
{
    char msg[256];

    (void)clazz;
    pthread_mutex_lock(&g_lock);
    snprintf(msg, sizeof(msg), "%s", g_last_error);
    pthread_mutex_unlock(&g_lock);
    return (*env)->NewStringUTF(env, msg);
}

JNIEXPORT jboolean JNICALL JNI_FN(nativeIsRunning)(JNIEnv *env, jclass clazz)
{
    jboolean running;

    (void)env;
    (void)clazz;
    pthread_mutex_lock(&g_lock);
    running = (g_server != NULL) ? JNI_TRUE : JNI_FALSE;
    pthread_mutex_unlock(&g_lock);
    return running;
}

/*
 * Environment self-check executed inside the UserService process:
 * returns 0 when /dev/uhid can be opened read-write by this uid, otherwise a
 * uhid_selfcheck_code (1 node missing, 2 permission denied, 3 driver, 4 other).
 * The diagnostic text is stored for nativeSelfCheckMessage().
 */
JNIEXPORT jint JNICALL JNI_FN(nativeSelfCheck)(JNIEnv *env, jclass clazz)
{
    char msg[SELFCHECK_MSG_MAX];
    int code;

    (void)env;
    (void)clazz;
    msg[0] = '\0';
    code = uhid_selfcheck(msg, sizeof(msg));

    pthread_mutex_lock(&g_lock);
    g_selfcheck_code = code;
    snprintf(g_selfcheck_msg, sizeof(g_selfcheck_msg), "%s", msg);
    pthread_mutex_unlock(&g_lock);

    if (code == UHID_SELFCHECK_OK) {
        uhid_log(UHID_LOG_INFO, "selfcheck: %s", msg);
    } else {
        uhid_log(UHID_LOG_WARN, "selfcheck failed (%d): %s", code, msg);
    }
    return code;
}

JNIEXPORT jstring JNICALL JNI_FN(nativeSelfCheckMessage)(JNIEnv *env, jclass clazz)
{
    char msg[SELFCHECK_MSG_MAX];

    (void)clazz;
    pthread_mutex_lock(&g_lock);
    if (g_selfcheck_code < 0) {
        snprintf(msg, sizeof(msg), "尚未执行环境自检");
    } else {
        snprintf(msg, sizeof(msg), "%s", g_selfcheck_msg);
    }
    pthread_mutex_unlock(&g_lock);
    return (*env)->NewStringUTF(env, msg);
}
