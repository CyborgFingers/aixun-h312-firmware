// The gun's link to its wireless chip: frames on USART2 at 115200, as the H312 (H310D 1.16) firmware speaks them.
// Frame: [type][channel][total length LE16][0][0][from-PC flag][payload...][crc8]. Channel 0x00 = a request (whoever
// starts it), 0xAA = a reply to one, 0xBB = a reply the gun relays to its USB port. Payloads of types 1, 2 and 4 are
// records: [id][length][value]. Plain C: tested on the computer (test/test_proto.c).
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { CH_REQ = 0x00, CH_REPLY = 0xAA, CH_RELAY = 0xBB };
enum { HDR = 7, FRAME_MIN = HDR + 1, FRAME_MAX = 0x200 };   // the gun's USART2 receive buffer is 0x200 bytes

uint8_t crc8(const uint8_t* p, size_t n);   // poly 0x07, init 0: what the gun computes (0x0803968C)

// Writes a frame into out; returns its length, 0 if it does not fit or the payload is too long
size_t frame_build(uint8_t type, uint8_t channel, const uint8_t* payload, size_t n, uint8_t* out, size_t cap);

// Byte-at-a-time receiver: frames are not idle-delimited for us, so it resynchronises on a bad length or crc
typedef struct {
    uint8_t buf[FRAME_MAX];
    size_t have;
} rx_t;
typedef struct {
    uint8_t type, channel;
    bool from_pc;             // header byte 6 = 1: sent by the PC through the gun's USB, not by the gun
    const uint8_t* payload;   // inside the rx buffer: valid until the next rx_push
    size_t n;
} frame_t;
// Feeds one byte. True when a whole, checked frame ended with it (written to *out)
bool rx_push(rx_t* rx, uint8_t byte, frame_t* out);
// The line went quiet: whatever is buffered was not a frame. The gun frames by idle line too (its USART2 idle
// interrupt), and a damaged frame can otherwise make the receiver wait out a bogus length over the next good one
void rx_idle(rx_t* rx);

// Records: walks [id][len][value]. Returns false at the end, or at a record cut short
typedef struct {
    const uint8_t* p;
    size_t n, at;
} rec_it_t;
typedef struct {
    uint8_t id, len;
    const uint8_t* v;
} rec_t;
bool rec_next(rec_it_t* it, rec_t* out);
// Appends a record; returns the new length, or 0 if it does not fit
size_t rec_put(uint8_t* out, size_t at, size_t cap, uint8_t id, const void* v, uint8_t len);
