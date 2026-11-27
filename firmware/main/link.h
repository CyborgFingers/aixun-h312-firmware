// What the chip says to the gun and how it answers it: the logic of the gun link, without the UART, the radio or
// time (those are passed in). Plain C: tested on the computer (test/test_link.c).
//
// From the H312 (H310D 1.16) firmware, see aixun-fw/h312/h312-notes.md:
//  - the chip sends a type 0x20 status frame: [time u32 LE, local][wifi][signal][ble][flags]. wifi 1 off, 2 on,
//    3 connected (the gun shows its clock only at 3); signal 1..4; ble 2 advertising, 3 a peer connected.
//  - it asks the gun for its identity: type 1 [00]; the gun answers records 1 (name) and 2 (unique id) among others.
//  - the gun asks the chip type 1 / type 2 queries, a list of record ids; the chip answers each with a record
//    (channel AA). An id the chip has no answer for gets nothing, as the stock chip does.
//  - the gun switches the radio with type 4 records: 'P' Wi-Fi '1' off / '2' on, 'S' access point '1' off / '4' on.
//  - a Bluetooth peer writes records (EE02); they go to the gun as a type 4 frame. What the gun answers (types 2 and
//    4, channel AA: pairing 0x30/0x31, status 0x39, ...) is what the peer reads back (EE01).
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "proto.h"

enum { WIFI_OFF = 1, WIFI_ON = 2, WIFI_CONNECTED = 3 };
enum { BLE_ON = 2, BLE_PEER = 3 };

typedef struct {
    uint32_t local_time;   // seconds, NZ local time counted as if it were UTC (the gun applies no zone); 0 = unknown
    uint8_t wifi, signal, ble;
    char ssid[33];         // connected network, "" when none
    char ip[16];           // "" when none
    int8_t rssi;
    bool ap_on;            // the setup hotspot is up
    char ap_pass[17];      // its password: told only to the PC over the gun's USB (query 'K')
} radio_t;

// What the gun asked of the radio (from its type 4 records): applied by the caller
typedef struct {
    bool set_wifi, wifi_on;
    bool set_ap, ap_on;
} radio_req_t;

enum { PEER_MAX = 0x200 };   // EE01: the gun's latest answer records for the Bluetooth peer

typedef struct {
    char gun_name[17], gun_id[33];   // from the gun's identity answer ("H312", unique id); "" until it answered
    uint8_t peer[PEER_MAX];          // record store read by the peer (EE01), one record per id
    size_t peer_n;
    uint8_t last_status[8];          // last status frame payload sent, to send again only on change
    bool sent_status;
    bool peer_linked;                // the gun accepted this Bluetooth peer (its '0' answer was 2)
} link_t;

// Frames to send to the gun go through this callback
typedef void (*send_fn)(const uint8_t* frame, size_t n, void* ctx);

void link_init(link_t* l);
// A frame from the gun. Fills *req when the gun asked to switch the radio
void link_on_frame(link_t* l, const frame_t* f, const radio_t* r, radio_req_t* req, send_fn send, void* ctx);
// Every second: the status frame when something changed (and always with a new minute, for the gun's clock), and
// the identity question until the gun answered it
void link_tick(link_t* l, const radio_t* r, send_fn send, void* ctx);
// A Bluetooth peer connected or left: what the last one read and whether it was accepted are forgotten
void link_peer_reset(link_t* l);
// A Bluetooth peer wrote records (EE02): passed to the gun as they are, if they parse as records. Until the gun has
// accepted this peer, only the pairing records ('1' its name, '0' connect) go through: the gun itself would take
// temperature, airflow and work-mode commands from anyone (h312-notes: no pairing check on 0x3C..0x40)
bool link_from_peer(link_t* l, const uint8_t* p, size_t n, send_fn send, void* ctx);
// The name to advertise: "<gun name>_<id>", or "H312_" and the chip's own address until the gun has answered.
// At most 26 characters: what fits in the advertisement next to its flags
void link_adv_name(const link_t* l, const uint8_t mac[6], char* out, size_t cap);
