// Host test for main/link.c: cc -I../main test_link.c ../main/link.c ../main/proto.c -o t && ./t
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "link.h"

static uint8_t sent[8][FRAME_MAX];
static size_t sent_n[8];
static int nsent;
static void cap_send(const uint8_t* f, size_t n, void* ctx) {
    (void)ctx;
    assert(nsent < 8);
    memcpy(sent[nsent], f, n);
    sent_n[nsent++] = n;
}
static frame_t parse(const uint8_t* f, size_t n) {
    rx_t rx = {0};
    frame_t out;
    for (size_t i = 0; i < n; i++)
        if (rx_push(&rx, f[i], &out)) {
            out.payload = f + HDR;   // rx is gone after this returns; the caller's copy holds the same bytes
            return out;
        }
    assert(!"not a frame");
    return out;
}
static frame_t mk(uint8_t type, uint8_t ch, const void* p, size_t n, uint8_t* buf) {
    return parse(buf, frame_build(type, ch, (const uint8_t*)p, n, buf, FRAME_MAX));
}

int main(void) {
    link_t l;
    link_init(&l);
    radio_t r = {.local_time = 1795000000, .wifi = WIFI_CONNECTED, .signal = 4, .ble = BLE_ON, .rssi = -52};
    strcpy(r.ssid, "HomeNet");
    strcpy(r.ip, "192.168.1.9");
    radio_req_t req;
    uint8_t b[FRAME_MAX], b2[FRAME_MAX];

    // first tick: status frame + identity question
    nsent = 0;
    link_tick(&l, &r, cap_send, 0);
    assert(nsent == 2);
    frame_t s = parse(sent[0], sent_n[0]);
    assert(s.type == 0x20 && s.n == 8 && s.payload[4] == 3 && s.payload[6] == 2);
    assert((s.payload[0] | s.payload[1] << 8 | s.payload[2] << 16 | (uint32_t)s.payload[3] << 24) == 1795000000u);
    frame_t q = parse(sent[1], sent_n[1]);
    assert(q.type == 1 && q.n == 1 && q.payload[0] == 0);

    // same minute, nothing changed: no status again; a new minute: status again
    nsent = 0;
    r.local_time += 1;
    link_tick(&l, &r, cap_send, 0);
    assert(nsent == 1);   // only the identity question
    nsent = 0;
    r.local_time += 60;
    link_tick(&l, &r, cap_send, 0);
    assert(nsent == 2 && parse(sent[0], sent_n[0]).type == 0x20);

    // the gun answers its identity: the question stops, the name is used for advertising
    const uint8_t ident[] = {1, 4, 'H', '3', '1', '2', 2, 6, '2', '3', '3', '6', '7', 'B', 6, 1, 0};
    frame_t id = mk(1, CH_REPLY, ident, sizeof ident, b);
    link_on_frame(&l, &id, &r, &req, cap_send, 0);
    nsent = 0;
    link_tick(&l, &r, cap_send, 0);
    assert(nsent == 0);
    char name[48];
    const uint8_t mac[6] = {1, 2, 3, 4, 5, 6};
    link_adv_name(&l, mac, name, sizeof name);
    assert(strcmp(name, "H312_23367B") == 0);

    // gun queries: version, ip, ssid without password, unknown id ignored
    nsent = 0;
    frame_t q1 = mk(1, CH_REQ, "PTz", 3, b);
    link_on_frame(&l, &q1, &r, &req, cap_send, 0);
    assert(nsent == 1);
    frame_t a1 = parse(sent[0], sent_n[0]);
    assert(a1.type == 1 && a1.channel == CH_REPLY);
    assert(memcmp(a1.payload, "P\x04" "2.00" "T\x0b" "192.168.1.9", 2 + 4 + 2 + 11) == 0 && a1.n == 19);
    nsent = 0;
    frame_t q2 = mk(2, CH_REQ, "TS", 2, b);
    link_on_frame(&l, &q2, &r, &req, cap_send, 0);
    frame_t a2 = parse(sent[0], sent_n[0]);
    assert(memcmp(a2.payload, "T\x08HomeNet;S\x01" "3", 13) == 0);
    nsent = 0;
    frame_t q3 = mk(1, CH_REQ, "z", 1, b);
    link_on_frame(&l, &q3, &r, &req, cap_send, 0);
    assert(nsent == 0);

    // radio switches from the gun's Wi-Fi page
    frame_t sw = mk(4, CH_REQ, "S\x01" "4P\x01" "2R\x01" "3", 9, b);
    link_on_frame(&l, &sw, &r, &req, cap_send, 0);
    assert(req.set_wifi && req.wifi_on && req.set_ap && req.ap_on);

    // a new peer: only its hello (name '1' + connect '0') reaches the gun until the gun accepts it
    link_peer_reset(&l);
    nsent = 0;
    assert(!link_from_peer(&l, (const uint8_t*)"\x3c\x02\xd2\x00", 4, cap_send, 0) && nsent == 0);
    assert(link_from_peer(&l, (const uint8_t*)"1\x04" "BS08" "0\x01\x01", 9, cap_send, 0) && nsent == 1);
    frame_t pr = parse(sent[0], sent_n[0]);
    assert(pr.type == 4 && pr.channel == CH_REQ && pr.n == 9);

    // the gun's answers for the peer are kept, one per id, newest wins; '0' = 2 means accepted
    frame_t g1 = mk(2, CH_REPLY, "0\x01\x01" "9\x02\x01\x02", 7, b);
    link_on_frame(&l, &g1, &r, &req, cap_send, 0);
    assert(!l.peer_linked);
    frame_t g2 = mk(2, CH_REPLY, "0\x01\x02", 3, b2);
    link_on_frame(&l, &g2, &r, &req, cap_send, 0);
    assert(l.peer_linked && l.peer_n == 7 && memcmp(l.peer, "9\x02\x01\x02" "0\x01\x02", 7) == 0);

    // accepted: commands go through; a broken write does not
    nsent = 0;
    assert(link_from_peer(&l, (const uint8_t*)"\x3c\x02\xd2\x00", 4, cap_send, 0) && nsent == 1);
    assert(!link_from_peer(&l, (const uint8_t*)"\x3c\x05\xd2", 3, cap_send, 0) && nsent == 1);

    // the peer leaves: the next one reads nothing old and is not accepted
    link_peer_reset(&l);
    assert(l.peer_n == 0 && !l.peer_linked);

    // the hotspot password is told only to the PC (frame header byte 6 = 1), never to the gun
    strcpy(r.ap_pass, "secret123");
    nsent = 0;
    frame_t kq = mk(1, CH_REQ, "K", 1, b);
    link_on_frame(&l, &kq, &r, &req, cap_send, 0);
    assert(nsent == 0);
    b[6] = 1, b[8] = crc8(b, 8);
    frame_t kp = parse(b, 9);
    assert(kp.from_pc);
    link_on_frame(&l, &kp, &r, &req, cap_send, 0);
    assert(nsent == 1 && memcmp(parse(sent[0], sent_n[0]).payload, "K\x09secret123", 11) == 0);

    // the advertised name never exceeds 26 characters
    strcpy(l.gun_id, "0123456789ABCDEF0123456789ABCDEF");
    link_adv_name(&l, mac, name, sizeof name);
    assert(strlen(name) == 26);

    puts("link: all passed");
    return 0;
}
