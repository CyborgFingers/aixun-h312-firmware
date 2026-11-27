// H312 wireless chip firmware: replaces AiXun's app on the gun's ESP32-C3. It talks to the gun as AiXun's did
// (link.c), keeps the Bluetooth service BentoStation uses (ble.c), and adds Wi-Fi set up from a hotspot page, NZ time
// and signed updates (net.c, ota.c). It never contacts AiXun's servers. Built with ESP-IDF v4.4, the same generation
// as the chip's bootloader. Design: aixun-fw/docs/2026-11-26-own-wireless-firmware-design.md
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "app.h"

SemaphoreHandle_t g_lock;
link_t g_link;

void app_main(void) {
    guard_boot();
    // The nvs partition also holds AiXun's data. It is never erased: if it can't be opened, this app runs with its
    // settings in RAM only (the setup hotspot then comes up at every start), and AiXun's app keeps its data.
    nvs_flash_init();
    g_lock = xSemaphoreCreateMutex();
    link_init(&g_link);
    ota_init();
    xTaskCreate(guard_task, "guard", 2048, NULL, 1, NULL);
    ble_start();      // before the gun link: the gun's first answer renames the advertisement
    net_start();
    gun_uart_start();
}
