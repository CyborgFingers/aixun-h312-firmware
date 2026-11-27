// The UART to the gun: UART0 on GPIO21 (TX) / GPIO20 (RX), 115200 8N1, where AiXun's chip talks to it (the chip's
// boot messages reach the gun on the same pins). Frames are delimited by the line going quiet, as the gun does it.
// Frames of type 0x70 sent by the PC through the gun's USB (bridge build) carry signed updates and recovery:
//   [1][size u32][version 16][sha256 32][signature DER]  begin      [2][offset u32][bytes]  data
//   [3]  end (the new image boots at once)                 [4]  boot the other slot (recovery)
//   [5]  cancel an update under way (its slot is wiped)
// Each is answered with type 0x70 on channel AA: [op][result][next offset u32].
#include <string.h>
#include "driver/uart.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "app.h"

#define PORT UART_NUM_0
#define PIN_TX 21
#define PIN_RX 20
#define IDLE_MS 5      // ~57 byte times at 115200: longer than any gap inside a frame (CONFIG_FREERTOS_HZ=1000)
#define T_UPDATE 0x70

void gun_send(const uint8_t* frame, size_t n, void* ctx) {
    (void)ctx;
    uart_write_bytes(PORT, (const char*)frame, n);
}

static uint32_t u32le(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

static void on_update(const frame_t* f) {
    if (f->n < 1) return;
    const uint8_t op = f->payload[0], *p = f->payload + 1;
    const size_t n = f->n - 1;
    int rc = OTA_BAD_SIZE;
    bool restart = false;
    if (op == 1 && n > 4 + 16 + 32) rc = ota_begin(u32le(p), (const char*)p + 4, p + 20, p + 52, n - 52);
    else if (op == 2 && n >= 4) rc = ota_write(u32le(p), p + 4, n - 4);
    else if (op == 3) restart = (rc = ota_end()) == OTA_OK;
    else if (op == 4) restart = (rc = ota_boot_other()) == OTA_OK;
    else if (op == 5) ota_cancel(), rc = OTA_OK;
    const uint32_t next = ota_next();
    const uint8_t r[6] = {op, (uint8_t)rc, (uint8_t)next, (uint8_t)(next >> 8), (uint8_t)(next >> 16), (uint8_t)(next >> 24)};
    uint8_t out[16];
    const size_t len = frame_build(T_UPDATE, CH_REPLY, r, sizeof r, out, sizeof out);
    gun_send(out, len, NULL);
    if (restart) {
        uart_wait_tx_done(PORT, pdMS_TO_TICKS(100));
        esp_restart();
    }
}

static void on_frame(const frame_t* f) {
    guard_gun_alive();
    if (f->type == T_UPDATE && f->from_pc && f->channel == CH_REQ) { on_update(f); return; }
    radio_t r;
    net_radio(&r);
    r.ble = ble_state();
    radio_req_t req;
    xSemaphoreTake(g_lock, portMAX_DELAY);
    const bool had_name = g_link.gun_name[0];
    link_on_frame(&g_link, f, &r, &req, gun_send, NULL);
    const bool new_name = !had_name && g_link.gun_name[0];
    xSemaphoreGive(g_lock);
    net_apply(&req);
    if (new_name) ble_name_changed();
}

static void task(void* arg) {
    (void)arg;
    static rx_t rx;
    static uint8_t buf[128];
    int64_t next_tick = 0;
    esp_task_wdt_add(NULL);
    for (;;) {
        esp_task_wdt_reset();
        const int n = uart_read_bytes(PORT, buf, sizeof buf, pdMS_TO_TICKS(IDLE_MS));
        if (n == 0) rx_idle(&rx);
        for (int i = 0; i < n; i++) {
            frame_t f;
            if (rx_push(&rx, buf[i], &f)) on_frame(&f);
        }
        const int64_t now = esp_timer_get_time();
        if (now >= next_tick) {
            next_tick = now + 1000000;
            radio_t r;
            net_radio(&r);
            r.ble = ble_state();
            xSemaphoreTake(g_lock, portMAX_DELAY);
            link_tick(&g_link, &r, gun_send, NULL);
            xSemaphoreGive(g_lock);
        }
    }
}

void gun_uart_start(void) {
    const uart_config_t cfg = {
        .baud_rate = 115200,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_APB,
    };
    ESP_ERROR_CHECK(uart_driver_install(PORT, 2048, 2048, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(PORT, &cfg));
    ESP_ERROR_CHECK(uart_set_pin(PORT, PIN_TX, PIN_RX, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    xTaskCreate(task, "gun", 6144, NULL, 10, NULL);
}
