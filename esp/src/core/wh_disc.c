#include "wh_disc.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wh_crypto.h"

void wh_disc_sanitize_name(const char *in, char *out, size_t out_cap)
{
    size_t j = 0;

    if (out_cap == 0) {
        return;
    }
    if (in != NULL) {
        for (size_t i = 0; in[i] != '\0' && j + 1 < out_cap; i++) {
            unsigned char ch = (unsigned char)in[i];
            bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                      (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' ||
                      ch == '.';

            if (ok) {
                out[j++] = (char)ch;
            } else if ((ch == ' ' || ch == '\t') && j > 0 && out[j - 1] != '-') {
                out[j++] = '-';
            }
        }
    }
    while (j > 0 && out[j - 1] == '-') {
        j--;
    }
    if (j == 0) {
        const char *fallback = "host";

        for (size_t i = 0; fallback[i] != '\0' && j + 1 < out_cap; i++) {
            out[j++] = fallback[i];
        }
    }
    out[j] = '\0';
}

static bool copy_token(const char *start, size_t len, char *out, size_t out_cap)
{
    if (len == 0 || len >= out_cap) {
        return false;
    }
    memcpy(out, start, len);
    out[len] = '\0';
    return true;
}

int wh_disc_parse_reply(const char *msg, size_t msg_len, const char *from_ip,
                        wh_disc_host *out)
{
    char line[256];
    char *save = NULL;
    char *tok;
    bool have_port = false;
    bool have_proto = false;
    uint8_t bus = 0;
    uint8_t enc = 0;

    if (msg == NULL || out == NULL || msg_len == 0 ||
        msg_len >= sizeof(line)) {
        return -1;
    }
    memcpy(line, msg, msg_len);
    line[msg_len] = '\0';
    while (msg_len > 0 && (line[msg_len - 1] == '\n' || line[msg_len - 1] == '\r' ||
                           line[msg_len - 1] == ' ')) {
        line[--msg_len] = '\0';
    }

    memset(out, 0, sizeof(*out));
    if (from_ip != NULL) {
        snprintf(out->ip, sizeof(out->ip), "%s", from_ip);
    }
    snprintf(out->name, sizeof(out->name), "%s", from_ip != NULL ? from_ip : "host");

    if (strncmp(line, WH_DISC_PROBE " ", sizeof(WH_DISC_PROBE)) != 0) {
        return -1;
    }
    /* strtok_r is not available in all newlib configs; this firmware builds
     * with GNU extensions, but avoid relying on it for portability. */
    tok = line + sizeof(WH_DISC_PROBE);
    while (*tok != '\0') {
        char *end;
        char key[16];
        char value[64];
        char *eq;

        while (*tok == ' ') {
            tok++;
        }
        if (*tok == '\0') {
            break;
        }
        end = strchr(tok, ' ');
        size_t tlen = (end != NULL) ? (size_t)(end - tok) : strlen(tok);
        eq = memchr(tok, '=', tlen);
        if (eq == NULL) {
            return -1;
        }
        if (!copy_token(tok, (size_t)(eq - tok), key, sizeof(key)) ||
            !copy_token(eq + 1, tlen - (size_t)(eq - tok) - 1, value, sizeof(value))) {
            return -1;
        }
        if (strcmp(key, "name") == 0) {
            wh_disc_sanitize_name(value, out->name, sizeof(out->name));
        } else if (strcmp(key, "port") == 0) {
            char *num_end = NULL;
            unsigned long v = strtoul(value, &num_end, 10);

            if (num_end == value || *num_end != '\0' || v == 0 || v > 65535ul) {
                return -1;
            }
            out->port = (uint16_t)v;
            have_port = true;
        } else if (strcmp(key, "bus") == 0) {
            if (strcmp(value, "usb") == 0) {
                bus = 1;
            } else if (strcmp(value, "virtual") == 0) {
                bus = 0;
            } else {
                return -1;
            }
        } else if (strcmp(key, "proto") == 0) {
            if (strcmp(value, "1") != 0) {
                return -1;
            }
            have_proto = true;
        } else if (strcmp(key, "enc") == 0) {
            if (strcmp(value, "1") == 0) {
                enc = 1;
            } else if (strcmp(value, "0") == 0) {
                enc = 0;
            } else {
                return -1;
            }
        }
        /* Unknown keys are ignored for forward compatibility. */
        tok = (end != NULL) ? end : tok + tlen;
    }
    if (!have_port || !have_proto) {
        return -1;
    }
    out->bus = bus;
    out->enc = enc;
    (void)save;
    return 0;
}

void wh_hosts_init(wh_hosts *h)
{
    if (h == NULL) {
        return;
    }
    memset(h, 0, sizeof(*h));
    h->active = -1;
}

int wh_hosts_find(const wh_hosts *h, const char *ip, uint16_t port)
{
    if (h == NULL || ip == NULL) {
        return -1;
    }
    for (int i = 0; i < WH_MAX_HOSTS; i++) {
        const wh_host_entry *e = &h->hosts[i];

        if (e->used && e->port == port && strcmp(e->ip, ip) == 0) {
            return i;
        }
    }
    return -1;
}

int wh_hosts_upsert(wh_hosts *h, const wh_disc_host *d)
{
    int idx;
    int free_idx = -1;
    wh_host_entry *e;

    if (h == NULL || d == NULL || d->ip[0] == '\0' || d->port == 0) {
        return -1;
    }
    idx = wh_hosts_find(h, d->ip, d->port);
    if (idx < 0) {
        for (int i = 0; i < WH_MAX_HOSTS; i++) {
            if (!h->hosts[i].used) {
                free_idx = i;
                break;
            }
        }
        if (free_idx < 0) {
            return -1;
        }
        idx = free_idx;
        e = &h->hosts[idx];
        memset(e, 0, sizeof(*e));
        e->used = true;
        snprintf(e->ip, sizeof(e->ip), "%s", d->ip);
        e->port = d->port;
    }
    e = &h->hosts[idx];
    snprintf(e->name, sizeof(e->name), "%s", d->name[0] ? d->name : d->ip);
    e->bus = d->bus;
    e->enc = d->enc;
    return idx;
}

int wh_hosts_pair(wh_hosts *h, int idx, const char *psk_hex)
{
    uint8_t key[32];

    if (h == NULL || idx < 0 || idx >= WH_MAX_HOSTS || !h->hosts[idx].used ||
        psk_hex == NULL || strlen(psk_hex) != 64) {
        return -1;
    }
    if (wh_hex_decode(psk_hex, key, sizeof(key)) != 0) {
        wh_secure_zero(key, sizeof(key));
        return -1;
    }
    memcpy(h->hosts[idx].psk, key, sizeof(key));
    wh_secure_zero(key, sizeof(key));
    h->hosts[idx].psk_set = true;
    return 0;
}

int wh_hosts_use(wh_hosts *h, int idx)
{
    if (h == NULL || idx < 0 || idx >= WH_MAX_HOSTS) {
        return -1;
    }
    if (!h->hosts[idx].used || !h->hosts[idx].psk_set) {
        return -1;
    }
    h->active = idx;
    return 0;
}

int wh_hosts_swap(wh_hosts *h, int a, int b)
{
    wh_host_entry tmp;

    if (h == NULL || a < 0 || b < 0 || a >= WH_MAX_HOSTS || b >= WH_MAX_HOSTS || a == b) {
        return -1;
    }
    if (!h->hosts[a].used || !h->hosts[b].used) {
        return -1;
    }
    tmp = h->hosts[a];
    h->hosts[a] = h->hosts[b];
    h->hosts[b] = tmp;
    if (h->active == a) {
        h->active = b;
    } else if (h->active == b) {
        h->active = a;
    }
    return 0;
}

int wh_hosts_count(const wh_hosts *h)
{
    int n = 0;

    if (h == NULL) {
        return 0;
    }
    for (int i = 0; i < WH_MAX_HOSTS; i++) {
        if (h->hosts[i].used) {
            n++;
        }
    }
    return n;
}

void wh_hosts_remove(wh_hosts *h, int idx)
{
    if (h == NULL || idx < 0 || idx >= WH_MAX_HOSTS) {
        return;
    }
    wh_secure_zero(&h->hosts[idx], sizeof(h->hosts[idx]));
    if (h->active == idx) {
        h->active = -1;
    }
}

void wh_hosts_wipe(wh_hosts *h)
{
    if (h == NULL) {
        return;
    }
    wh_secure_zero(h, sizeof(*h));
    h->active = -1;
}
