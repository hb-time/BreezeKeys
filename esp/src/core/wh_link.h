/*
 * BLE HID keyboard link supervisor shared by the ESP firmware and host tests.
 *
 * One state machine owns *every* decision about (re)connecting the paired
 * keyboard:
 *
 *   IDLE ──arm()──> WAITING ──tick()──> SCANNING ──match──> CONNECTING ──ok──>
 *     ^                ^                    |                    |            CONNECTED
 *     |                └────no match────────┘                    |                |
 *     └──disarm()────────────────────────────────────────────────┴─drop/fail─────┘
 *
 * The module is purely functional: it never touches the radio, never blocks and
 * never allocates. The owner performs the scan/open and feeds results back. That
 * keeps the ESP32-C3 event callbacks free of blocking work and lets the exact
 * same policy run in host tests.
 *
 * Recovery policy (all times bounded, no busy loop):
 *   - a link drop arms a 1 s grace before the first recovery scan (so a keyboard
 *     woken by a key press has time to start advertising);
 *   - recovery scans are short (3 s) and are spaced 2 s → 15 s (exponential
 *     backoff); consecutive misses / failed opens grow the gap, a success
 *     resets it to zero;
 *   - an open attempt that hangs longer than 45 s is abandoned by the policy
 *     (the caller must not start a second open while one is in flight);
 *   - after the backoff cap the device keeps a low-frequency 3 s scan every
 *     15 s (20% radio duty only while the keyboard is away). It never restarts
 *     the MCU, so a sleeping keyboard can never cause a reboot loop.
 */
#ifndef WH_LINK_H
#define WH_LINK_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WH_LINK_BDA_LEN 6u
#define WH_LINK_NAME_LEN 64u

/* Recovery scan window and spacing. */
#define WH_LINK_SCAN_SECONDS 3u
#define WH_LINK_FIRST_DELAY_MS 1000u
#define WH_LINK_OPEN_TIMEOUT_MS 45000u
#define WH_LINK_BACKOFF_CAP_MS 15000u
#define WH_LINK_BACKOFF_BASE_MS 2000u

typedef enum {
    WH_LINK_IDLE = 0,     /* no auto-recovery intent (never paired / user cancelled) */
    WH_LINK_WAITING,      /* armed, waiting for the next recovery scan window */
    WH_LINK_SCANNING,     /* owner is running a bounded recovery scan */
    WH_LINK_CONNECTING,   /* owner is running a BLE open attempt */
    WH_LINK_CONNECTED,    /* keyboard link is up */
} wh_link_state_t;

typedef enum {
    WH_LINK_ACT_NONE = 0,
    WH_LINK_ACT_SCAN,     /* owner should start a WH_LINK_SCAN_SECONDS scan */
} wh_link_action_t;

typedef struct {
    bool valid;
    uint8_t bda[WH_LINK_BDA_LEN]; /* bonded identity address when known */
    uint8_t addr_type;            /* 0 public / 1 random */
    uint8_t transport;            /* esp_hid_transport_t */
    char name[WH_LINK_NAME_LEN];
} wh_link_target_t;

typedef struct {
    wh_link_state_t state;
    wh_link_target_t target;
    bool intent;                  /* auto-recovery wanted */
    uint32_t attempts;            /* auto attempts since the last success */
    uint32_t fails;               /* consecutive failed/missed recovery cycles */
    uint32_t backoff_ms;          /* current delay before the next scan */
    uint32_t recovered;           /* successful automatic recoveries */
    uint32_t last_recovery_attempts; /* attempts used by the last recovery */
    uint64_t last_recovery_ms;    /* drop -> restored input of the last recovery */
    uint32_t scan_windows;        /* recovery scans started */
    uint64_t scan_radio_ms;       /* total radio time spent in recovery scans */
    uint32_t attempt_seq;         /* last connect ticket handed out */
    uint32_t open_seq;            /* ticket of the attempt currently awaited */
    bool open_auto;               /* attempt came from a recovery scan */
    uint64_t next_scan_ms;
    uint64_t scan_started_ms;
    uint64_t connect_started_ms;
    uint64_t last_disconnect_ms;
    uint64_t arm_ms;              /* start of the current recovery cycle */
    bool arm_valid;
    uint64_t last_connected_ms;
    uint8_t last_disconnect_reason; /* HCI/ATT reason from the HID close event */
} wh_link_t;

void wh_link_init(wh_link_t *l);

/* Copy the known keyboard identity (does not change the state). */
void wh_link_set_target(wh_link_t *l, const wh_link_target_t *t);

/* Enable auto-recovery for the target. Re-arming while connected is a no-op
 * and keeps the existing link. */
void wh_link_arm(wh_link_t *l, const wh_link_target_t *t, uint64_t now);

/* User asked to disconnect / forget: drop the intent. A live link keeps
 * reporting CONNECTED until the owner closes it. */
void wh_link_disarm(wh_link_t *l);

/* Keyboard link came up (open event or successful open). Idempotent. */
void wh_link_mark_connected(wh_link_t *l, uint64_t now, const wh_link_target_t *identity);

/* Keyboard link dropped (HID close event). Arms the next recovery scan. */
void wh_link_mark_disconnected(wh_link_t *l, uint64_t now, uint8_t reason);

/* Advance timers. Returns WH_LINK_ACT_SCAN when the owner should scan now. */
wh_link_action_t wh_link_tick(wh_link_t *l, uint64_t now);

/* The owner started the scan (or failed to start it, see on_scan_result). */
void wh_link_on_scan_begin(wh_link_t *l, uint64_t now);

/* The recovery scan finished. When a result matched, returns true and hands out
 * a connect ticket for wh_link_on_connect_result(). */
bool wh_link_on_scan_result(wh_link_t *l, uint64_t now, bool matched, uint32_t *seq);

/* Scan matched: issue a connect ticket and enter CONNECTING. Returns 0 when
 * there is no armed target. */
uint32_t wh_link_begin_connect(wh_link_t *l, uint64_t now, bool automatic);

/* The owner started the open attempt that carries `seq`. `automatic` is true
 * only for attempts started from a recovery scan. */
void wh_link_on_connect_begin(wh_link_t *l, uint64_t now, uint32_t seq, bool automatic);

/* The open attempt finished. Returns false for a stale ticket (the attempt was
 * already abandoned by the timeout). */
bool wh_link_on_connect_result(wh_link_t *l, uint64_t now, uint32_t seq, bool ok);

/* True when the policy has a live auto-recovery intent for a known target. */
bool wh_link_auto_enabled(const wh_link_t *l);

const char *wh_link_state_str(wh_link_state_t state);

#ifdef __cplusplus
}
#endif

#endif /* WH_LINK_H */
