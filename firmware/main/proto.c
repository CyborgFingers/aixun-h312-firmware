#include "proto.h"
#include <string.h>

uint8_t crc8(const uint8_t* p, size_t n) {
    uint8_t c = 0;
    while (n--) {
        c ^= *p++;
        for (int i = 0; i < 8; i++) c = (c & 0x80) ? (uint8_t)((c << 1) ^ 0x07) : (uint8_t)(c << 1);
    }
    return c;
}

size_t frame_build(uint8_t type, uint8_t channel, const uint8_t* payload, size_t n, uint8_t* out, size_t cap) {
    const size_t total = HDR + n + 1;
    if (total > FRAME_MAX || total > cap) return 0;
    out[0] = type;
    out[1] = channel;
    out[2] = (uint8_t)(total & 0xFF);
    out[3] = (uint8_t)(total >> 8);
    out[4] = out[5] = out[6] = 0;
    if (n) memcpy(out + HDR, payload, n);
    out[total - 1] = crc8(out, total - 1);
    return total;
}

// not a frame start: drop one byte, and rx_push looks again at what is left
static void resync(rx_t* rx) {
    memmove(rx->buf, rx->buf + 1, --rx->have);
}

bool rx_push(rx_t* rx, uint8_t byte, frame_t* out) {
    if (rx->have >= sizeof rx->buf) rx->have = 0;
    rx->buf[rx->have++] = byte;
    for (;;) {
        if (rx->have >= 2) {
            const uint8_t ch = rx->buf[1];
            if (ch != CH_REQ && ch != CH_REPLY && ch != CH_RELAY) { resync(rx); continue; }
        }
        if (rx->have < 4) return false;
        const size_t total = rx->buf[2] | (rx->buf[3] << 8);
        if (total < FRAME_MIN || total > FRAME_MAX) { resync(rx); continue; }
        if (rx->have < total) return false;
        if (crc8(rx->buf, total - 1) != rx->buf[total - 1]) { resync(rx); continue; }
        out->type = rx->buf[0];
        out->channel = rx->buf[1];
        out->from_pc = rx->buf[6] == 1;
        out->payload = rx->buf + HDR;
        out->n = total - HDR - 1;
        rx->have = 0;   // a frame only ever ends a burst: nothing after it is kept
        return true;
    }
}

void rx_idle(rx_t* rx) { rx->have = 0; }

bool rec_next(rec_it_t* it, rec_t* out) {
    if (it->at + 2 > it->n) return false;
    const uint8_t len = it->p[it->at + 1];
    if (it->at + 2 + len > it->n) return false;
    out->id = it->p[it->at];
    out->len = len;
    out->v = it->p + it->at + 2;
    it->at += 2 + (size_t)len;
    return true;
}

size_t rec_put(uint8_t* out, size_t at, size_t cap, uint8_t id, const void* v, uint8_t len) {
    if (at + 2 + len > cap) return 0;
    out[at] = id;
    out[at + 1] = len;
    if (len) memcpy(out + at + 2, v, len);
    return at + 2 + len;
}
