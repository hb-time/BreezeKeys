#include "wh_switch.h"

#include <string.h>

#include "wh_crypto.h"

static void store_u64_le(uint8_t *out, uint64_t v)
{
    for (unsigned i = 0; i < 8; i++) {
        out[i] = (uint8_t)(v >> (8u * i));
    }
}

static uint64_t load_u64_le(const uint8_t *in)
{
    uint64_t v = 0;

    for (unsigned i = 0; i < 8; i++) {
        v |= (uint64_t)in[i] << (8u * i);
    }
    return v;
}

size_t wh_switch_build(uint64_t ts_ms, int8_t delta, const uint8_t psk[32],
                       uint8_t out[WH_SWITCH_DGRAM_LEN])
{
    if (psk == NULL || out == NULL || (delta != 1 && delta != -1)) {
        return 0;
    }
    out[0] = 0x57; /* 'W' */
    out[1] = 0x53; /* 'S' */
    out[2] = WH_SWITCH_VERSION;
    out[3] = (uint8_t)delta;
    store_u64_le(out + 4, ts_ms);
    wh_hmac(psk, 32, out, WH_SWITCH_HEADER_LEN, out + WH_SWITCH_HEADER_LEN);
    return WH_SWITCH_DGRAM_LEN;
}

size_t wh_switch_build_pos(uint64_t ts_ms, uint8_t pos, const uint8_t psk[32],
                           uint8_t out[WH_SWITCH_DGRAM_LEN])
{
    if (psk == NULL || out == NULL) {
        return 0;
    }
    out[0] = 0x57; /* 'W' */
    out[1] = 0x53; /* 'S' */
    out[2] = WH_SWITCH_VERSION_POS;
    out[3] = pos;
    store_u64_le(out + 4, ts_ms);
    wh_hmac(psk, 32, out, WH_SWITCH_HEADER_LEN, out + WH_SWITCH_HEADER_LEN);
    return WH_SWITCH_DGRAM_LEN;
}

int wh_switch_verify(const uint8_t *dgram, size_t len, const uint8_t psk[32],
                     uint64_t *ts_ms, int8_t *delta)
{
    uint8_t mac[32];

    if (dgram == NULL || psk == NULL || ts_ms == NULL || delta == NULL ||
        len != WH_SWITCH_DGRAM_LEN) {
        return -1;
    }
    if (dgram[0] != 0x57 || dgram[1] != 0x53 || dgram[2] != WH_SWITCH_VERSION) {
        return -1;
    }
    if (dgram[3] != 0x01 && dgram[3] != 0xFF) {
        /* Only +1 / -1 (0x01 / 0xFF) after the sign conversion. */
        return -1;
    }
    wh_hmac(psk, 32, dgram, WH_SWITCH_HEADER_LEN, mac);
    if (!wh_ct_equal(mac, dgram + WH_SWITCH_HEADER_LEN, sizeof(mac))) {
        wh_secure_zero(mac, sizeof(mac));
        return -1;
    }
    wh_secure_zero(mac, sizeof(mac));
    *ts_ms = load_u64_le(dgram + 4);
    *delta = (int8_t)dgram[3];
    return 0;
}

int wh_switch_verify_pos(const uint8_t *dgram, size_t len, const uint8_t psk[32],
                         uint64_t *ts_ms, uint8_t *pos)
{
    uint8_t mac[32];

    if (dgram == NULL || psk == NULL || ts_ms == NULL || pos == NULL ||
        len != WH_SWITCH_DGRAM_LEN) {
        return -1;
    }
    if (dgram[0] != 0x57 || dgram[1] != 0x53 || dgram[2] != WH_SWITCH_VERSION_POS) {
        return -1;
    }
    wh_hmac(psk, 32, dgram, WH_SWITCH_HEADER_LEN, mac);
    if (!wh_ct_equal(mac, dgram + WH_SWITCH_HEADER_LEN, sizeof(mac))) {
        wh_secure_zero(mac, sizeof(mac));
        return -1;
    }
    wh_secure_zero(mac, sizeof(mac));
    *ts_ms = load_u64_le(dgram + 4);
    *pos = dgram[3];
    return 0;
}

int wh_switch_zone(uint8_t pos, unsigned zones)
{
    unsigned z;

    if (zones < 1u) {
        return 0;
    }
    z = ((unsigned)pos * zones) / 256u;
    return z < zones ? (int)z : (int)zones - 1;
}

unsigned wh_switch_zone_start(unsigned zone, unsigned zones)
{
    if (zones < 1u) {
        return 0;
    }
    if (zone >= zones) {
        zone = zones - 1u;
    }
    return (zone * 256u + zones - 1u) / zones;
}

int wh_switch_seam_zone(uint8_t pos, unsigned active_zone, unsigned zones)
{
    int z;
    unsigned seam;

    if (zones < 2u) {
        return -1;
    }
    z = wh_switch_zone(pos, zones);
    if ((unsigned)z == active_zone) {
        return -1;
    }
    if ((unsigned)z + 1u != active_zone && (unsigned)z != active_zone + 1u) {
        return -1;
    }
    if ((unsigned)z > active_zone) {
        seam = wh_switch_zone_start((unsigned)z, zones);
        if (pos < seam || (unsigned)(pos - seam) > WH_SWITCH_ZONE_BAND) {
            return -1;
        }
    } else {
        seam = wh_switch_zone_start(active_zone, zones);
        if (pos >= seam || (unsigned)(seam - pos) > WH_SWITCH_ZONE_BAND) {
            return -1;
        }
    }
    return z;
}
