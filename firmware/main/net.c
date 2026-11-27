// Wi-Fi, the setup hotspot and its page, NZ time, and signed updates over the network.
//  - The saved network (our own NVS namespace "h312", never AiXun's) is joined at start-up.
//  - The setup hotspot "H312-setup" (10.48.12.1) comes up when no network is saved, when the station has not been
//    connected for AP_AFTER_MIN minutes, or when the gun asks ('S' = '4'). It goes off SETUP_MIN minutes after it
//    came up, but only while the station is connected: the chip is never left with no way in.
//  - Its password is random per gun, kept in NVS, and told only to the PC over the gun's USB (query 'K').
//  - The page (setup.html) lists networks and saves one; scanning and saving answer hotspot clients only (checked by
//    the address the request arrived on, not the sender's).
//  - POST /update: headers X-Sha256 (hex), X-Version, X-Sig (hex DER) = the signed manifest (manifest.h). It is
//    checked before anything is erased; see ota.c.
// The only host contacted: the NTP pool. Nothing of AiXun's.
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include "esp_http_server.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_random.h"
#include "esp_sntp.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "lwip/ip4_addr.h"
#include "nvs.h"
#include "app.h"

#define AP_SSID "H312-setup"
#define AP_IP "10.48.12.1"
#define SETUP_MIN 15
#define AP_AFTER_MIN 5

extern const char setup_html_start[] asm("_binary_setup_html_start");
extern const char setup_html_end[] asm("_binary_setup_html_end");

static esp_netif_t* ap_netif_;
static volatile bool connected_, ap_on_, have_creds_;
static char ssid_[33], ip_[16], ap_pass_[17];
static int64_t ap_since_, lost_since_;

// ---- settings ----

static bool load_creds(wifi_config_t* c) {
    nvs_handle_t h;
    if (nvs_open("h312", NVS_READONLY, &h) != ESP_OK) return false;
    size_t a = sizeof c->sta.ssid, b = sizeof c->sta.password;
    const bool ok = nvs_get_str(h, "ssid", (char*)c->sta.ssid, &a) == ESP_OK &&
                    nvs_get_str(h, "pass", (char*)c->sta.password, &b) == ESP_OK && c->sta.ssid[0];
    nvs_close(h);
    return ok;
}

static void load_ap_pass(void) {
    nvs_handle_t h = 0;
    size_t n = sizeof ap_pass_;
    const bool open = nvs_open("h312", NVS_READWRITE, &h) == ESP_OK;
    if (open && nvs_get_str(h, "appass", ap_pass_, &n) == ESP_OK && strlen(ap_pass_) >= 8) { nvs_close(h); return; }
    static const char abc[] = "abcdefghjkmnpqrstuvwxyz23456789";   // no look-alikes
    for (int i = 0; i < 12; i++) ap_pass_[i] = abc[esp_random() % (sizeof abc - 1)];
    ap_pass_[12] = 0;
    if (open) { nvs_set_str(h, "appass", ap_pass_); nvs_commit(h); nvs_close(h); }
}

// ---- radio ----

static void apply_mode(void) {
    esp_wifi_set_mode(ap_on_ ? WIFI_MODE_APSTA : WIFI_MODE_STA);   // APSTA, so the setup page can scan
    if (ap_on_) {
        wifi_config_t ap = {.ap = {.ssid = AP_SSID, .ssid_len = sizeof AP_SSID - 1, .authmode = WIFI_AUTH_WPA2_PSK,
                                   .max_connection = 2, .channel = 6}};
        strlcpy((char*)ap.ap.password, ap_pass_, sizeof ap.ap.password);
        esp_wifi_set_config(WIFI_IF_AP, &ap);
    }
}

static volatile bool started_;

static void ap_set(bool on) {
    if (!started_) { ap_on_ = on; return; }   // asked before Wi-Fi is up: net_start applies it
    if (on == ap_on_) return;
    ap_on_ = on;
    if (on) ap_since_ = esp_timer_get_time();
    apply_mode();
}

static void watch(void* arg) {   // every 10 s: bring the hotspot up when stuck offline, down when no longer needed
    (void)arg;
    const int64_t now = esp_timer_get_time();
    if (!connected_ && !ap_on_ && (!have_creds_ || now - lost_since_ > (int64_t)AP_AFTER_MIN * 60000000)) ap_set(true);
    if (ap_on_ && connected_ && now - ap_since_ > (int64_t)SETUP_MIN * 60000000) ap_set(false);
}

static void on_event(void* arg, esp_event_base_t base, int32_t id, void* data) {
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        if (connected_) lost_since_ = esp_timer_get_time();
        connected_ = false;
        ip_[0] = 0;
        if (have_creds_) esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t* e = data;
        esp_ip4addr_ntoa(&e->ip_info.ip, ip_, sizeof ip_);
        wifi_ap_record_t ap;
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) strlcpy(ssid_, (const char*)ap.ssid, sizeof ssid_);
        connected_ = true;
    }
}

void net_radio(radio_t* r) {
    memset(r, 0, sizeof *r);
    r->wifi = connected_ ? WIFI_CONNECTED : WIFI_ON;
    r->ap_on = ap_on_;
    strlcpy(r->ap_pass, ap_pass_, sizeof r->ap_pass);
    if (connected_) {
        strlcpy(r->ssid, ssid_, sizeof r->ssid);
        strlcpy(r->ip, ip_, sizeof r->ip);
        wifi_ap_record_t ap;
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) r->rssi = ap.rssi;
        r->signal = r->rssi > -60 ? 4 : r->rssi > -70 ? 3 : r->rssi > -80 ? 2 : 1;
    }
    time_t now = time(NULL);
    struct tm lt;
    localtime_r(&now, &lt);
    if (lt.tm_year + 1900 >= 2025) r->local_time = (uint32_t)now + (lt.tm_isdst ? 13 : 12) * 3600;   // NZDT / NZST
}

void net_apply(const radio_req_t* req) {
    // Phase 1: only "hotspot on" is taken from the gun. Its Bluetooth builds send Wi-Fi off / hotspot off at every
    // start, which would cut the only way in; the gun's Wi-Fi switches are obeyed again from gun build bt24.
    if (req->set_ap && req->ap_on) ap_set(true);
}

// ---- page ----

static bool from_hotspot(httpd_req_t* req) {   // the request came in on the hotspot's own address
    struct sockaddr_storage a;
    socklen_t n = sizeof a;
    if (getsockname(httpd_req_to_sockfd(req), (struct sockaddr*)&a, &n) != 0) return false;
    if (a.ss_family == AF_INET) return ((struct sockaddr_in*)&a)->sin_addr.s_addr == ipaddr_addr(AP_IP);
    if (a.ss_family == AF_INET6) {   // IPv4-mapped: ::ffff:a.b.c.d
        const struct sockaddr_in6* s6 = (const struct sockaddr_in6*)&a;
        static const uint8_t pre[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
        uint32_t v4;
        memcpy(&v4, (const uint8_t*)&s6->sin6_addr + 12, 4);
        return memcmp(&s6->sin6_addr, pre, 12) == 0 && v4 == ipaddr_addr(AP_IP);
    }
    return false;
}

static esp_err_t h_page(httpd_req_t* req) {
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, setup_html_start, setup_html_end - setup_html_start);
}

static void json_str(char* out, size_t cap, const char* s) {
    size_t k = 0;
    for (; *s && k + 7 < cap; s++) {
        const unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') out[k++] = '\\', out[k++] = (char)c;
        else if (c < 0x20) k += snprintf(out + k, cap - k, "\\u%04x", c);
        else out[k++] = (char)c;
    }
    out[k] = 0;
}

static esp_err_t h_status(httpd_req_t* req) {
    radio_t r;
    net_radio(&r);
    char s[80], buf[220];
    json_str(s, sizeof s, r.ssid);
    snprintf(buf, sizeof buf, "{\"version\":\"%s\",\"connected\":%s,\"ssid\":\"%s\",\"ip\":\"%s\",\"rssi\":%d,\"time\":%lu}",
             esp_ota_get_app_description()->version, connected_ ? "true" : "false", s, r.ip, r.rssi, (unsigned long)r.local_time);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, buf);
}

static esp_err_t h_scan(httpd_req_t* req) {
    if (!from_hotspot(req)) return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "setup hotspot only");
    wifi_scan_config_t sc = {0};
    if (esp_wifi_scan_start(&sc, true) != ESP_OK) return httpd_resp_send_500(req);
    uint16_t n = 20;
    static wifi_ap_record_t recs[20];
    esp_wifi_scan_get_ap_records(&n, recs);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr_chunk(req, "[");
    for (int i = 0; i < n; i++) {
        char s[80], item[120];
        json_str(s, sizeof s, (const char*)recs[i].ssid);
        snprintf(item, sizeof item, "%s{\"ssid\":\"%s\",\"rssi\":%d}", i ? "," : "", s, recs[i].rssi);
        httpd_resp_sendstr_chunk(req, item);
    }
    httpd_resp_sendstr_chunk(req, "]");
    return httpd_resp_sendstr_chunk(req, NULL);
}

static int hexval(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

static void url_decode(char* out, const char* in, size_t cap) {   // form encoding: %XX and '+'
    size_t k = 0;
    for (; *in && k + 1 < cap; in++) {
        if (*in == '%' && hexval(in[1]) >= 0 && hexval(in[2]) >= 0) out[k++] = (char)(hexval(in[1]) << 4 | hexval(in[2])), in += 2;
        else out[k++] = *in == '+' ? ' ' : *in;
    }
    out[k] = 0;
}

// body: ssid=<url-encoded>&pass=<url-encoded>
static esp_err_t h_join(httpd_req_t* req) {
    if (!from_hotspot(req)) return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "setup hotspot only");
    char body[256], raw[200], ssid[33] = "", pass[65] = "";
    const int n = httpd_req_recv(req, body, sizeof body - 1);
    if (n <= 0) return httpd_resp_send_500(req);
    body[n] = 0;
    if (httpd_query_key_value(body, "ssid", raw, sizeof raw) == ESP_OK) url_decode(ssid, raw, sizeof ssid);
    if (httpd_query_key_value(body, "pass", raw, sizeof raw) == ESP_OK) url_decode(pass, raw, sizeof pass);
    if (!ssid[0]) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "no network");
    nvs_handle_t h;
    bool saved = nvs_open("h312", NVS_READWRITE, &h) == ESP_OK;
    if (saved) {
        saved = nvs_set_str(h, "ssid", ssid) == ESP_OK && nvs_set_str(h, "pass", pass) == ESP_OK && nvs_commit(h) == ESP_OK;
        nvs_close(h);
    }
    wifi_config_t c = {0};
    strlcpy((char*)c.sta.ssid, ssid, sizeof c.sta.ssid);
    strlcpy((char*)c.sta.password, pass, sizeof c.sta.password);
    have_creds_ = true;
    esp_wifi_disconnect();
    esp_wifi_set_config(WIFI_IF_STA, &c);
    esp_wifi_connect();
    return httpd_resp_sendstr(req, saved ? "saved" : "joining, but not saved: it will be asked again after a restart");
}

// ---- signed update ----

static size_t unhex(const char* s, uint8_t* out, size_t cap) {
    size_t n = 0;
    for (; s[0] && s[1] && n < cap; s += 2) {
        const int a = hexval(s[0]), b = hexval(s[1]);
        if (a < 0 || b < 0) return 0;
        out[n++] = (uint8_t)(a << 4 | b);
    }
    return s[0] ? 0 : n;   // odd length or too long: refused
}

static esp_err_t h_update(httpd_req_t* req) {
    char hx[160], ver[17] = "";
    uint8_t sha[32], sig[80];
    size_t sn;
    if (httpd_req_get_hdr_value_str(req, "X-Sha256", hx, sizeof hx) != ESP_OK || unhex(hx, sha, sizeof sha) != 32 ||
        httpd_req_get_hdr_value_str(req, "X-Version", ver, sizeof ver) != ESP_OK ||
        httpd_req_get_hdr_value_str(req, "X-Sig", hx, sizeof hx) != ESP_OK || !(sn = unhex(hx, sig, sizeof sig)))
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "needs X-Sha256, X-Version, X-Sig");
    char ver16[16] = {0};
    memcpy(ver16, ver, strnlen(ver, 16));
    const int rc = ota_begin(req->content_len, ver16, sha, sig, sn);
    if (rc != OTA_OK) {
        char msg[40];
        snprintf(msg, sizeof msg, "refused (%d)", rc);
        return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, msg);
    }
    static uint8_t buf[2048];
    uint32_t at = 0;
    int stalls = 0;
    while (at < req->content_len) {
        const size_t want = req->content_len - at < sizeof buf ? req->content_len - at : sizeof buf;
        const int n = httpd_req_recv(req, (char*)buf, want);
        if (n == HTTPD_SOCK_ERR_TIMEOUT && ++stalls < 3) continue;
        if (n <= 0 || ota_write(at, buf, n) != OTA_OK) { ota_cancel(); return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "upload failed"); }
        stalls = 0;
        at += n;
    }
    const int end = ota_end();
    if (end != OTA_OK) {
        char msg[40];
        snprintf(msg, sizeof msg, "refused (%d)", end);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, msg);
    }
    httpd_resp_sendstr(req, "installed, restarting");
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
    return ESP_OK;
}

// ---- start ----

void net_start(void) {
    load_ap_pass();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    ap_netif_ = esp_netif_create_default_wifi_ap();
    esp_netif_ip_info_t ip = {0};
    ip.ip.addr = ipaddr_addr(AP_IP);
    ip.gw.addr = ip.ip.addr;
    ip.netmask.addr = ipaddr_addr("255.255.255.0");
    esp_netif_dhcps_stop(ap_netif_);
    esp_netif_set_ip_info(ap_netif_, &ip);
    esp_netif_dhcps_start(ap_netif_);

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    cfg.nvs_enable = 0;   // the Wi-Fi driver must not read or write AiXun's saved networks
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL);

    wifi_config_t c = {0};
    have_creds_ = load_creds(&c);
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    if (have_creds_) esp_wifi_set_config(WIFI_IF_STA, &c);
    ESP_ERROR_CHECK(esp_wifi_start());
    started_ = true;
    if (have_creds_) esp_wifi_connect();
    if (!have_creds_ || ap_on_) ap_on_ = false, ap_set(true);
    lost_since_ = esp_timer_get_time();

    const esp_timer_create_args_t t = {.callback = watch, .name = "net_watch"};
    esp_timer_handle_t th;
    esp_timer_create(&t, &th);
    esp_timer_start_periodic(th, 10 * 1000000);

    setenv("TZ", "NZST-12NZDT,M9.5.0,M4.1.0/3", 1);
    tzset();
    sntp_setoperatingmode(SNTP_OPMODE_POLL);
    sntp_setservername(0, "pool.ntp.org");
    sntp_init();

    httpd_config_t hc = HTTPD_DEFAULT_CONFIG();
    hc.recv_wait_timeout = 10;
    httpd_handle_t srv;
    if (httpd_start(&srv, &hc) != ESP_OK) return;
    const httpd_uri_t uris[] = {
        {.uri = "/", .method = HTTP_GET, .handler = h_page},
        {.uri = "/status", .method = HTTP_GET, .handler = h_status},
        {.uri = "/scan", .method = HTTP_GET, .handler = h_scan},
        {.uri = "/join", .method = HTTP_POST, .handler = h_join},
        {.uri = "/update", .method = HTTP_POST, .handler = h_update},
    };
    for (size_t i = 0; i < sizeof uris / sizeof uris[0]; i++) httpd_register_uri_handler(srv, &uris[i]);
}
