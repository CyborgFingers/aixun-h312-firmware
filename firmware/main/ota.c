// Signed updates, shared by the network (/update) and the gun's USB (frames of type 0x70). One at a time.
// Order matters, because the chip has no other way back than its other app slot:
//  1. ota_begin checks the signature over the manifest and that the version moves forward, and only then erases;
//  2. ota_write takes the image in order;
//  3. ota_end compares the image's SHA-256 with the manifest. Anything wrong wipes the slot's first sector, so a
//     half-written or unsigned image is never a bootable "other app" for the crash guard.
#include <string.h>
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "mbedtls/pk.h"
#include "mbedtls/sha256.h"
#include "app.h"
#include "manifest.h"

static const char PUBKEY[] =
    "-----BEGIN PUBLIC KEY-----\n"
    "MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAEUIrDA469Rx5BB3wceiyKpV3SCcpJ\n"
    "nUX/WAFrFBrYDfmgcvfexwXzfCk6oJJ5ZWtvrPkrsDNWTa4i1FG54bfhGQ==\n"
    "-----END PUBLIC KEY-----\n";

static SemaphoreHandle_t lock_;
static bool busy_;
static const esp_partition_t* part_;
static esp_ota_handle_t ota_;
static mbedtls_sha256_context sha_;
static uint8_t want_[32];
static uint32_t size_, at_;

static bool sig_ok(const uint8_t manifest[MANIFEST_LEN], const uint8_t* sig, size_t n) {
    uint8_t h[32];
    if (mbedtls_sha256_ret(manifest, MANIFEST_LEN, h, 0) != 0) return false;
    mbedtls_pk_context pk;
    mbedtls_pk_init(&pk);
    int rc = mbedtls_pk_parse_public_key(&pk, (const unsigned char*)PUBKEY, sizeof PUBKEY);
    if (rc == 0) rc = mbedtls_pk_verify(&pk, MBEDTLS_MD_SHA256, h, sizeof h, sig, n);
    mbedtls_pk_free(&pk);
    return rc == 0;
}

static void wipe(void) {   // the slot is no longer a bootable app
    esp_ota_abort(ota_);
    esp_partition_erase_range(part_, 0, 4096);
    mbedtls_sha256_free(&sha_);
    busy_ = false;
}

void ota_init(void) { lock_ = xSemaphoreCreateMutex(); }

int ota_begin(uint32_t size, const char version[VERSION_LEN], const uint8_t sha[32], const uint8_t* sig, size_t sig_n) {
    xSemaphoreTake(lock_, portMAX_DELAY);
    int rc = OTA_OK;
    char ver[VERSION_LEN + 1] = {0};
    memcpy(ver, version, VERSION_LEN);
    uint8_t m[MANIFEST_LEN];
    manifest_build(sha, size, ver, m);
    const esp_app_desc_t* run = esp_ota_get_app_description();
    part_ = esp_ota_get_next_update_partition(NULL);
    if (!sig_ok(m, sig, sig_n)) rc = OTA_BAD_SIG;
    else if (!version_newer(ver, run->version)) rc = OTA_OLD;
    else if (!part_ || size == 0 || size > part_->size) rc = OTA_BAD_SIZE;
    else {
        if (busy_) wipe();   // a transfer that stalled: a signed new begin replaces it
        if (esp_ota_begin(part_, OTA_WITH_SEQUENTIAL_WRITES, &ota_) != ESP_OK) rc = OTA_FLASH;
    }
    if (rc == OTA_OK) {
        busy_ = true;
        memcpy(want_, sha, 32);
        size_ = size, at_ = 0;
        mbedtls_sha256_init(&sha_);
        mbedtls_sha256_starts_ret(&sha_, 0);
    }
    xSemaphoreGive(lock_);
    return rc;
}

int ota_write(uint32_t offset, const uint8_t* p, size_t n) {
    xSemaphoreTake(lock_, portMAX_DELAY);
    int rc = OTA_OK;
    if (!busy_) rc = OTA_NOT_STARTED;
    else if (offset != at_ || n > size_ - at_) rc = OTA_BAD_OFFSET;   // in order only; the caller resends from at_
    else if (esp_ota_write(ota_, p, n) != ESP_OK) wipe(), rc = OTA_FLASH;
    else mbedtls_sha256_update_ret(&sha_, p, n), at_ += n;
    xSemaphoreGive(lock_);
    return rc;
}

uint32_t ota_next(void) { return at_; }

int ota_end(void) {
    xSemaphoreTake(lock_, portMAX_DELAY);
    int rc = OTA_OK;
    uint8_t got[32];
    if (!busy_) rc = OTA_NOT_STARTED;
    else if (at_ != size_) rc = OTA_BAD_OFFSET;
    else {
        mbedtls_sha256_finish_ret(&sha_, got);
        if (memcmp(got, want_, 32) != 0) wipe(), rc = OTA_BAD_HASH;
        else if (esp_ota_end(ota_) != ESP_OK) esp_partition_erase_range(part_, 0, 4096), rc = OTA_BAD_IMAGE;
        else if (esp_ota_set_boot_partition(part_) != ESP_OK) esp_partition_erase_range(part_, 0, 4096), rc = OTA_FLASH;
        if (rc != OTA_BAD_HASH) mbedtls_sha256_free(&sha_), busy_ = false;
    }
    xSemaphoreGive(lock_);
    return rc;
}

void ota_cancel(void) {
    xSemaphoreTake(lock_, portMAX_DELAY);
    if (busy_) wipe();
    xSemaphoreGive(lock_);
}

int ota_boot_other(void) {   // recovery over the gun's USB: start the other slot if it holds a valid app
    const esp_partition_t* other = esp_ota_get_next_update_partition(NULL);
    esp_app_desc_t d;
    if (!other || esp_ota_get_partition_description(other, &d) != ESP_OK) return OTA_BAD_IMAGE;
    return esp_ota_set_boot_partition(other) == ESP_OK ? OTA_OK : OTA_FLASH;
}
