/*
 * BLE HID keyboard link supervisor. See wh_link.h for the policy contract.
 *
 * Every timer is a deadline in milliseconds from the monotonic port clock and
 * every counter is saturating, so a keyboard that stays away for weeks can never
 * overflow into a busy loop.
 */
#include <string.h>

#include "wh_link.h"

static uint32_t sat_add(uint32_t value, uint32_t step, uint32_t cap)
{
    if (value >= cap) {
        return cap;
    }
    return (value + step > cap) ? cap : value + step;
}

/* 2 s, 4 s, 8 s, 15 s ... 15 s (cap). */
static uint32_t backoff_for(uint32_t fails)
{
    uint32_t delay = WH_LINK_BACKOFF_BASE_MS;

    for (uint32_t i = 1; i < fails && delay < WH_LINK_BACKOFF_CAP_MS; i++) {
        delay = (delay > WH_LINK_BACKOFF_CAP_MS / 2u) ? WH_LINK_BACKOFF_CAP_MS : delay * 2u;
    }
    return delay;
}

static void enter_waiting(wh_link_t *l, uint64_t now)
{
    l->backoff_ms = backoff_for(l->fails);
    l->state = WH_LINK_WAITING;
    l->next_scan_ms = now + l->backoff_ms;
    l->open_seq = 0;
    l->open_auto = false;
}

void wh_link_init(wh_link_t *l)
{
    memset(l, 0, sizeof(*l));
    l->state = WH_LINK_IDLE;
}

void wh_link_set_target(wh_link_t *l, const wh_link_target_t *t)
{
    if (t == NULL || !t->valid) {
        return;
    }
    l->target = *t;
}

void wh_link_arm(wh_link_t *l, const wh_link_target_t *t, uint64_t now)
{
    if (t != NULL && t->valid) {
        l->target = *t;
    }
    if (!l->target.valid) {
        return;
    }
    l->intent = true;
    l->attempts = 0;
    l->fails = 0;
    l->backoff_ms = 0;
    l->open_seq = 0;
    l->open_auto = false;
    if (l->state == WH_LINK_CONNECTED) {
        return;
    }
    l->state = WH_LINK_WAITING;
    l->next_scan_ms = now;
    l->arm_ms = now;
    l->arm_valid = true;
}

void wh_link_disarm(wh_link_t *l)
{
    l->intent = false;
    l->attempts = 0;
    l->fails = 0;
    l->backoff_ms = 0;
    l->open_seq = 0;
    l->open_auto = false;
    l->arm_valid = false;
    if (l->state != WH_LINK_CONNECTED) {
        l->state = WH_LINK_IDLE;
    }
}

void wh_link_mark_connected(wh_link_t *l, uint64_t now, const wh_link_target_t *identity)
{
    if (identity != NULL && identity->valid) {
        l->target = *identity;
    }
    if (l->state == WH_LINK_CONNECTING && l->intent && l->open_auto) {
        l->recovered = sat_add(l->recovered, 1, 100000u);
        l->last_recovery_attempts = l->attempts;
        l->last_recovery_ms = (l->arm_valid && now >= l->arm_ms) ? now - l->arm_ms : 0;
    }
    l->open_auto = false;
    l->arm_valid = false;
    l->state = WH_LINK_CONNECTED;
    l->attempts = 0;
    l->fails = 0;
    l->backoff_ms = 0;
    l->open_seq = 0;
    l->next_scan_ms = 0;
    l->last_connected_ms = now;
}

void wh_link_mark_disconnected(wh_link_t *l, uint64_t now, uint8_t reason)
{
    l->last_disconnect_ms = now;
    l->last_disconnect_reason = reason;
    l->open_seq = 0;
    l->open_auto = false;
    l->fails = 0;
    l->attempts = 0;
    l->backoff_ms = 0;
    if (!l->intent || !l->target.valid) {
        l->state = WH_LINK_IDLE;
        return;
    }
    l->state = WH_LINK_WAITING;
    l->arm_ms = now;
    l->arm_valid = true;
    /* Grace period: a key press has just woken the keyboard and it needs a
     * moment before its advertising is actually on air. */
    l->next_scan_ms = now + WH_LINK_FIRST_DELAY_MS;
}

wh_link_action_t wh_link_tick(wh_link_t *l, uint64_t now)
{
    switch (l->state) {
    case WH_LINK_WAITING:
        if (now < l->next_scan_ms) {
            return WH_LINK_ACT_NONE;
        }
        l->state = WH_LINK_SCANNING;
        l->scan_started_ms = now;
        l->scan_windows = sat_add(l->scan_windows, 1, 1000000u);
        l->scan_radio_ms += (uint64_t)WH_LINK_SCAN_SECONDS * 1000u;
        return WH_LINK_ACT_SCAN;

    case WH_LINK_SCANNING:
        /* The owner never reported the scan result (scan task wedged): count
         * it as a miss so the policy keeps making progress. */
        if (now - l->scan_started_ms > (uint64_t)WH_LINK_SCAN_SECONDS * 1000u + 1500u) {
            l->scan_started_ms = 0;
            (void)wh_link_on_scan_result(l, now, false, NULL);
        }
        return WH_LINK_ACT_NONE;

    case WH_LINK_CONNECTING:
        if (now - l->connect_started_ms >= WH_LINK_OPEN_TIMEOUT_MS) {
            /* Abandon the attempt. A late open result carries an old ticket and
             * is ignored by wh_link_on_connect_result(). */
            l->fails = sat_add(l->fails, 1, 1000u);
            enter_waiting(l, now);
        }
        return WH_LINK_ACT_NONE;

    case WH_LINK_IDLE:
    case WH_LINK_CONNECTED:
    default:
        return WH_LINK_ACT_NONE;
    }
}

void wh_link_on_scan_begin(wh_link_t *l, uint64_t now)
{
    if (l->state != WH_LINK_SCANNING) {
        return;
    }
    l->scan_started_ms = now;
}

bool wh_link_on_scan_result(wh_link_t *l, uint64_t now, bool matched, uint32_t *seq)
{
    if (l->state != WH_LINK_SCANNING) {
        return false;
    }
    l->scan_started_ms = 0;
    if (!matched) {
        l->fails = sat_add(l->fails, 1, 1000u);
        enter_waiting(l, now);
        return false;
    }
    if (wh_link_begin_connect(l, now, true) == 0) {
        enter_waiting(l, now);
        return false;
    }
    if (seq != NULL) {
        *seq = l->open_seq;
    }
    return true;
}

uint32_t wh_link_begin_connect(wh_link_t *l, uint64_t now, bool automatic)
{
    uint32_t ticket;

    if (!l->target.valid) {
        return 0;
    }
    /* A confirmed identity is in range: issue a connect ticket. The state is
     * CONNECTING before the owner even starts the open so a second scan can't
     * be scheduled in between. */
    ticket = l->attempt_seq = sat_add(l->attempt_seq, 1, 0xFFFFFFFEu);
    if (automatic) {
        l->attempts = sat_add(l->attempts, 1, 1000u);
    }
    l->open_seq = ticket;
    l->open_auto = automatic;
    l->connect_started_ms = now;
    l->state = WH_LINK_CONNECTING;
    l->next_scan_ms = 0;
    return ticket;
}

void wh_link_on_connect_begin(wh_link_t *l, uint64_t now, uint32_t seq, bool automatic)
{
    if (l->state != WH_LINK_CONNECTING || l->open_seq != seq) {
        return;
    }
    l->open_auto = l->open_auto || automatic;
    l->connect_started_ms = now;
}

bool wh_link_on_connect_result(wh_link_t *l, uint64_t now, uint32_t seq, bool ok)
{
    if (l->state != WH_LINK_CONNECTING || l->open_seq != seq) {
        return false; /* stale result from an abandoned attempt */
    }
    if (ok) {
        wh_link_mark_connected(l, now, NULL);
        return true;
    }
    l->fails = sat_add(l->fails, 1, 1000u);
    enter_waiting(l, now);
    return true;
}

bool wh_link_auto_enabled(const wh_link_t *l)
{
    return l->intent && l->target.valid;
}

const char *wh_link_state_str(wh_link_state_t state)
{
    switch (state) {
    case WH_LINK_WAITING:
        return "waiting";
    case WH_LINK_SCANNING:
        return "scanning";
    case WH_LINK_CONNECTING:
        return "connecting";
    case WH_LINK_CONNECTED:
        return "connected";
    case WH_LINK_IDLE:
    default:
        return "idle";
    }
}
