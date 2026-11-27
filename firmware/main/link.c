#include "link.h"
#include <stdio.h>
#include <string.h>

#define VERSION "2.00"   // shown by the gun as "WiFi version: V2.00" (it keeps 5 bytes)

static void send_frame(uint8_t type, uint8_t ch, const uint8_t* p, size_t n, send_fn send, void* ctx) {
    uint8_t f[FRAME_MAX];
    const size_t len = frame_build(type, ch, p, n, f, sizeof f);
    if (len) send(f, len, ctx);
}

void link_init(link_t* l) { memset(l, 0, sizeof *l); }

// keeps one record per id in the peer store: a newer one replaces the old
static void peer_put(link_t* l, const rec_t* r) {
    uint8_t keep[PEER_MAX];
    size_t n = 0;
    rec_it_t it = {l->peer, l->peer_n, 0};
    rec_t o;
    while (rec_next(&it, &o))
        if (o.id != r->id) n = rec_put(keep, n, sizeof keep, o.id, o.v, o.len);
    const size_t m = rec_put(keep, n, sizeof keep, r->id, r->v, r->len);
    if (!m) return;   // full: the store keeps what it had
    memcpy(l->peer, keep, m);
    l->peer_n = m;
}

// the answer to one asked id, as a record; false when the chip has none for it
static bool answer(uint8_t type, uint8_t id, bool from_pc, const radio_t* r, uint8_t* out, size_t* at, size_t cap) {
    char v[48];
    if (type == 1 && id == 'P') snprintf(v, sizeof v, "%s", VERSION);
    else if (type == 1 && id == 'U') snprintf(v, sizeof v, "%d", r->rssi);
    else if (type == 1 && id == 'T') snprintf(v, sizeof v, "%s", r->ip[0] ? r->ip : "ip_lost");
    else if (type == 1 && id == '\\') snprintf(v, sizeof v, "ESP32C3");
    else if (type == 2 && id == 'P') snprintf(v, sizeof v, "%c", r->wifi == WIFI_OFF ? '1' : '2');
    else if (type == 2 && id == 'Q') snprintf(v, sizeof v, "2");
    else if (type == 2 && id == 'S') snprintf(v, sizeof v, "%c", r->ap_on ? '4' : r->wifi == WIFI_CONNECTED ? '3' : '1');
    else if (type == 2 && id == 'T') snprintf(v, sizeof v, "%s;", r->ssid);   // never the password
    else if (type == 1 && id == 'K' && from_pc) snprintf(v, sizeof v, "%s", r->ap_pass);
    else return false;
    const size_t m = rec_put(out, *at, cap, id, v, (uint8_t)strlen(v));
    if (!m) return false;
    *at = m;
    return true;
}

static void on_query(const frame_t* f, const radio_t* r, send_fn send, void* ctx) {
    uint8_t out[FRAME_MAX - HDR - 1];
    size_t at = 0;
    for (size_t i = 0; i < f->n; i++) answer(f->type, f->payload[i], f->from_pc, r, out, &at, sizeof out);
    if (at) send_frame(f->type, CH_REPLY, out, at, send, ctx);
}

static void on_radio(const frame_t* f, radio_req_t* req) {
    rec_it_t it = {f->payload, f->n, 0};
    rec_t rec;
    while (rec_next(&it, &rec)) {
        if (rec.len != 1) continue;
        if (rec.id == 'P') req->set_wifi = true, req->wifi_on = rec.v[0] == '2';
        if (rec.id == 'S') req->set_ap = true, req->ap_on = rec.v[0] == '4';
    }
}

static void copy_text(char* dst, size_t cap, const uint8_t* v, size_t n) {
    size_t k = 0;
    for (size_t i = 0; i < n && k + 1 < cap; i++)
        if (v[i] >= 0x20 && v[i] < 0x7F) dst[k++] = (char)v[i];
    dst[k] = 0;
}

static void on_identity(link_t* l, const frame_t* f) {
    rec_it_t it = {f->payload, f->n, 0};
    rec_t rec;
    while (rec_next(&it, &rec)) {
        if (rec.id == 1) copy_text(l->gun_name, sizeof l->gun_name, rec.v, rec.len);
        if (rec.id == 2) copy_text(l->gun_id, sizeof l->gun_id, rec.v, rec.len);
    }
}

void link_on_frame(link_t* l, const frame_t* f, const radio_t* r, radio_req_t* req, send_fn send, void* ctx) {
    memset(req, 0, sizeof *req);
    if (f->channel == CH_REQ) {
        if (f->type == 1 || f->type == 2) on_query(f, r, send, ctx);
        else if (f->type == 4) on_radio(f, req);
        return;   // anything else the gun starts (its JSON reports, logs, update frames) is not answered or kept
    }
    if (f->channel != CH_REPLY) return;
    if (f->type == 1) { on_identity(l, f); return; }
    if (f->type == 2 || f->type == 4) {   // the gun answering the peer: kept for EE01
        rec_it_t it = {f->payload, f->n, 0};
        rec_t rec;
        while (rec_next(&it, &rec)) {
            peer_put(l, &rec);
            if (rec.id == '0' && rec.len >= 1) l->peer_linked = rec.v[0] == 2;
        }
    }
}

void link_tick(link_t* l, const radio_t* r, send_fn send, void* ctx) {
    uint8_t p[8];
    const uint32_t t = r->local_time;
    p[0] = (uint8_t)t, p[1] = (uint8_t)(t >> 8), p[2] = (uint8_t)(t >> 16), p[3] = (uint8_t)(t >> 24);
    p[4] = r->wifi, p[5] = r->signal, p[6] = r->ble, p[7] = 1;
    const uint32_t was = l->last_status[0] | l->last_status[1] << 8 | l->last_status[2] << 16 | (uint32_t)l->last_status[3] << 24;
    const bool changed = !l->sent_status || memcmp(p + 4, l->last_status + 4, 4) != 0 || t / 60 != was / 60;
    if (changed) {
        send_frame(0x20, CH_REQ, p, sizeof p, send, ctx);
        memcpy(l->last_status, p, sizeof p);
        l->sent_status = true;
    }
    if (!l->gun_name[0]) {
        const uint8_t ask = 0;
        send_frame(1, CH_REQ, &ask, 1, send, ctx);
    }
}

void link_peer_reset(link_t* l) {
    l->peer_n = 0;
    l->peer_linked = false;
}

bool link_from_peer(link_t* l, const uint8_t* p, size_t n, send_fn send, void* ctx) {
    if (n == 0 || n > FRAME_MAX - HDR - 1) return false;
    rec_it_t it = {p, n, 0};
    rec_t rec;
    while (rec_next(&it, &rec))
        if (!l->peer_linked && rec.id != '0' && rec.id != '1') return false;
    if (it.at != n) return false;   // not exactly whole records: not passed on
    send_frame(4, CH_REQ, p, n, send, ctx);
    return true;
}

void link_adv_name(const link_t* l, const uint8_t mac[6], char* out, size_t cap) {
    if (cap > 27) cap = 27;
    if (l->gun_name[0] && l->gun_id[0]) snprintf(out, cap, "%s_%s", l->gun_name, l->gun_id);
    else snprintf(out, cap, "H312_%02X%02X%02X%02X%02X%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}
