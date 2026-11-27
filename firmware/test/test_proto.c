// Host test for main/proto.c: cc -I../main test_proto.c ../main/proto.c -o t && ./t
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "proto.h"

static int feed(rx_t* rx, const uint8_t* p, size_t n, frame_t* f) {
    int got = 0;
    for (size_t i = 0; i < n; i++) got += rx_push(rx, p[i], f);
    return got;
}

int main(void) {
    assert(crc8((const uint8_t*)"123456789", 9) == 0xF4);

    // frames the stock chip really sent the gun (research/stock_module_tx_40s.bin)
    const uint8_t status[] = {0x20, 0, 0x10, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 2, 1, 0xED};
    const uint8_t ask[] = {0x01, 0, 0x09, 0, 0, 0, 0, 0, 0x75};
    rx_t rx = {0};
    frame_t f;
    assert(feed(&rx, status, sizeof status, &f) == 1 && f.type == 0x20 && f.channel == 0 && f.n == 8 && f.payload[6] == 2);
    assert(feed(&rx, ask, sizeof ask, &f) == 1 && f.type == 1 && f.n == 1 && f.payload[0] == 0);

    // our builder makes the same bytes
    uint8_t out[64];
    assert(frame_build(1, 0, (const uint8_t*)"\0", 1, out, sizeof out) == 9 && memcmp(out, ask, 9) == 0);
    assert(frame_build(0x20, 0, status + 7, 8, out, sizeof out) == 16 && memcmp(out, status, 16) == 0);

    // boot text in front of a frame, in one burst: the frame still comes out
    uint8_t mess[64];
    size_t n = 0;
    memcpy(mess + n, "rst:0x1\r\n", 9), n += 9;
    memcpy(mess + n, ask, 9), n += 9;
    rx_t rx2 = {0};
    assert(feed(&rx2, mess, n, &f) == 1 && f.type == 1);
    // a damaged frame, the line goes quiet, then a good one: only the good one comes out
    uint8_t bad[9];
    memcpy(bad, ask, 9), bad[8] ^= 1;
    assert(feed(&rx2, bad, 9, &f) == 0);
    rx_idle(&rx2);
    assert(feed(&rx2, ask, 9, &f) == 1 && f.type == 1);

    // a length the gun would refuse is never taken as a frame
    const uint8_t huge[] = {0x04, 0, 0xFF, 0x7F, 0, 0, 0};
    rx_t rx3 = {0};
    assert(feed(&rx3, huge, sizeof huge, &f) == 0);
    rx_idle(&rx3);
    assert(feed(&rx3, ask, 9, &f) == 1);

    // records
    uint8_t r[16];
    size_t at = rec_put(r, 0, sizeof r, 0x3C, "\xd2\x00", 2);
    at = rec_put(r, at, sizeof r, 0x40, "\x24", 1);
    assert(at == 7 && rec_put(r, at, sizeof r, 1, "0123456789", 10) == 0);
    rec_it_t it = {r, at, 0};
    rec_t a;
    assert(rec_next(&it, &a) && a.id == 0x3C && a.len == 2 && a.v[0] == 0xD2);
    assert(rec_next(&it, &a) && a.id == 0x40 && a.v[0] == 0x24);
    assert(!rec_next(&it, &a));
    rec_it_t cut = {r, 3, 0};   // second byte says 2, only 1 there
    assert(!rec_next(&cut, &a));

    puts("proto: all passed");
    return 0;
}
