// Crash guard. AiXun's bootloader (ESP-IDF 4.4.3) does not roll back, and the only other way back is the chip's
// programming mode, which is not an option. So: three failed starts in a row point the chip at the other app slot.
// A failed start is a crash or watchdog restart (hangs become watchdog restarts: CONFIG_ESP_TASK_WDT_PANIC), or
// running five minutes without one valid frame from the gun or the PC ("deaf"). Power-on and EN resets (the gun
// pulses EN when its USB bridge goes on or off) and our own deliberate restarts are not failures and clear the count.
// A failure before app_main can't be caught here: that is why the app is built with the bootloader's ESP-IDF (v4.4).
#include "esp_attr.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "app.h"

#define GUARD_MAGIC 0x48333132u   // "H312"
#define MAX_FAILS 3
#define HEALTHY_US (60LL * 1000000)
#define DEAF_US (300LL * 1000000)

static RTC_NOINIT_ATTR uint32_t magic_, fails_, deaf_;   // survive a crash or software restart
static volatile bool alive_;

void guard_boot(void) {
    const esp_reset_reason_t why = esp_reset_reason();
    const bool crashed = why == ESP_RST_PANIC || why == ESP_RST_INT_WDT || why == ESP_RST_TASK_WDT || why == ESP_RST_WDT;
    if (magic_ != GUARD_MAGIC || why == ESP_RST_POWERON) magic_ = GUARD_MAGIC, fails_ = 0, deaf_ = 0;
    if (crashed || deaf_) fails_++;
    else fails_ = 0;
    deaf_ = 0;
    if (fails_ < MAX_FAILS) return;
    fails_ = 0;
    if (ota_boot_other() == OTA_OK) esp_restart();
    // no valid other app: keep trying this one
}

void guard_gun_alive(void) { alive_ = true; }

void guard_task(void* arg) {
    (void)arg;
    esp_task_wdt_add(NULL);
    bool marked = false;
    for (;;) {
        esp_task_wdt_reset();
        const int64_t now = esp_timer_get_time();
        if (!marked && alive_ && now >= HEALTHY_US) {
            fails_ = 0;
            esp_ota_mark_app_valid_cancel_rollback();   // for a bootloader that rolls back; harmless otherwise
            marked = true;
        }
        if (!alive_ && now >= DEAF_US) {   // nothing understood on the UART for five minutes
            deaf_ = 1;
            esp_restart();
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
