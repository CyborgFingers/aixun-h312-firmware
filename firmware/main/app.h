// What the parts of the chip firmware share. One lock guards the gun link state (link.c) and the radio snapshot.
#pragma once
#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "link.h"

extern SemaphoreHandle_t g_lock;
extern link_t g_link;

// gun_uart.c
void gun_uart_start(void);
void gun_send(const uint8_t* frame, size_t n, void* ctx);   // a send_fn for link.c (takes no lock itself)

// ble.c: the gun's Bluetooth service, as AiXun's chip offers it (0x00EE: EE01 read, EE02 write)
void ble_start(void);
uint8_t ble_state(void);           // BLE_ON or BLE_PEER
void ble_name_changed(void);       // the gun told us its name: advertise under it

// net.c: Wi-Fi, the setup hotspot and page, NZ time, and signed updates over the network
void net_start(void);
void net_radio(radio_t* out);      // fills wifi, signal, ssid, ip, rssi, ap_on, local_time
void net_apply(const radio_req_t* req);

// guard.c: falls back to the other app slot if this one keeps crashing or hanging
void guard_boot(void);
void guard_gun_alive(void);        // a valid frame came from the gun: counted toward "healthy"
void guard_task(void* arg);        // marks the app healthy once it has run a minute with the gun answering

// ota.c: signed updates, from the network or the gun's USB (see manifest.h)
enum { OTA_OK = 0, OTA_BUSY, OTA_BAD_SIG, OTA_OLD, OTA_BAD_SIZE, OTA_FLASH, OTA_NOT_STARTED, OTA_BAD_OFFSET,
       OTA_BAD_HASH, OTA_BAD_IMAGE };
void ota_init(void);
int ota_begin(uint32_t size, const char version[16], const uint8_t sha[32], const uint8_t* sig, size_t sig_n);
int ota_write(uint32_t offset, const uint8_t* p, size_t n);
uint32_t ota_next(void);
int ota_end(void);                 // OTA_OK: the new image boots at the next restart
void ota_cancel(void);
int ota_boot_other(void);
