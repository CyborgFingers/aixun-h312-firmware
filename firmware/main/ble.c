// The gun's Bluetooth service, as AiXun's chip offers it and BentoStation (v0.10 gun.cpp) uses it: service 0x00EE,
// EE02 = records written to the gun, EE01 = the gun's latest answer records, read by the peer. One peer at a time.
#include <string.h>
#include "esp_mac.h"
#include "host/ble_hs.h"
#include "esp_nimble_hci.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "app.h"

static volatile uint8_t state_ = BLE_ON;
static uint8_t own_addr_type_;

uint8_t ble_state(void) { return state_; }

static int access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt* ctxt, void* arg) {
    (void)conn, (void)attr, (void)arg;
    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {   // EE01 (long reads: the stack takes the offset from this)
        xSemaphoreTake(g_lock, portMAX_DELAY);
        const int rc = os_mbuf_append(ctxt->om, g_link.peer, g_link.peer_n);
        xSemaphoreGive(g_lock);
        return rc == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {  // EE02
        static uint8_t buf[FRAME_MAX];   // only the NimBLE host task calls this: one write at a time
        uint16_t n = 0;
        if (ble_hs_mbuf_to_flat(ctxt->om, buf, sizeof buf, &n) != 0) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        xSemaphoreTake(g_lock, portMAX_DELAY);
        const bool ok = link_from_peer(&g_link, buf, n, gun_send, NULL);
        xSemaphoreGive(g_lock);
        return ok ? 0 : BLE_ATT_ERR_UNLIKELY;
    }
    return BLE_ATT_ERR_UNLIKELY;
}

static const struct ble_gatt_svc_def svcs[] = {
    {.type = BLE_GATT_SVC_TYPE_PRIMARY,
     .uuid = BLE_UUID16_DECLARE(0x00EE),
     .characteristics = (struct ble_gatt_chr_def[]){
         {.uuid = BLE_UUID16_DECLARE(0xEE01), .access_cb = access, .flags = BLE_GATT_CHR_F_READ},
         {.uuid = BLE_UUID16_DECLARE(0xEE02), .access_cb = access, .flags = BLE_GATT_CHR_F_WRITE},
         {0}}},
    {0}};

static int gap_event(struct ble_gap_event* e, void* arg);

static void advertise(void) {
    char name[40];
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_BT);
    xSemaphoreTake(g_lock, portMAX_DELAY);
    link_adv_name(&g_link, mac, name, sizeof name);
    xSemaphoreGive(g_lock);
    ble_svc_gap_device_name_set(name);
    struct ble_hs_adv_fields f = {0};
    f.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    f.name = (uint8_t*)name;
    f.name_len = strlen(name);
    f.name_is_complete = 1;
    ble_gap_adv_set_fields(&f);
    struct ble_gap_adv_params p = {.conn_mode = BLE_GAP_CONN_MODE_UND, .disc_mode = BLE_GAP_DISC_MODE_GEN};
    ble_gap_adv_start(own_addr_type_, NULL, BLE_HS_FOREVER, &p, gap_event, NULL);
}

static int gap_event(struct ble_gap_event* e, void* arg) {
    (void)arg;
    if (e->type == BLE_GAP_EVENT_CONNECT || e->type == BLE_GAP_EVENT_DISCONNECT) {
        xSemaphoreTake(g_lock, portMAX_DELAY);
        link_peer_reset(&g_link);   // a new peer starts unaccepted and reads nothing of the last one's
        xSemaphoreGive(g_lock);
    }
    if (e->type == BLE_GAP_EVENT_CONNECT) {
        if (e->connect.status == 0) state_ = BLE_PEER;
        else advertise();
    } else if (e->type == BLE_GAP_EVENT_DISCONNECT || e->type == BLE_GAP_EVENT_ADV_COMPLETE) {
        state_ = BLE_ON;
        advertise();
    }
    return 0;
}

void ble_name_changed(void) {
    if (!ble_hs_synced() || state_ == BLE_PEER) return;   // on_sync advertises under the current name anyway   // the new name is used from the next advertising after the peer leaves
    ble_gap_adv_stop();
    advertise();
}

static void on_sync(void) {
    ble_hs_id_infer_auto(0, &own_addr_type_);
    advertise();
}

static void host_task(void* arg) {
    (void)arg;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

void ble_start(void) {
    ESP_ERROR_CHECK(esp_nimble_hci_and_controller_init());
    nimble_port_init();
    ble_hs_cfg.sync_cb = on_sync;
    ble_svc_gap_init();
    ble_svc_gatt_init();
    ESP_ERROR_CHECK(ble_gatts_count_cfg(svcs));
    ESP_ERROR_CHECK(ble_gatts_add_svcs(svcs));
    ble_att_set_preferred_mtu(256);
    nimble_port_freertos_init(host_task);
}
