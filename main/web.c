// HTTP API and page, see web.h.

#include "web.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_app_desc.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_mac.h"
#include "esp_http_server.h"
#include "esp_lvgl_port.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_psram.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "cJSON.h"
#include "lvgl.h"

#include "app.h"
#include "board.h"
#include "bridge.h"
#include "h264dec.h"
#include "player.h"
#include "rotate.h"
#include "setup.h"
#include "stream.h"
#include "tv.h"
#include "ui.h"
#include "update.h"

extern const char index_html[] asm("_binary_index_html_start");
extern const char setup_html[] asm("_binary_setup_html_start");
extern const char chips_html[] asm("_binary_chips_html_start");
extern const uint8_t favicon_start[] asm("_binary_favicon_ico_start");
extern const uint8_t favicon_end[] asm("_binary_favicon_ico_end");

// key=... of a query string or form body, percent-decoded into out; false if it isn't there.
static bool form_str(const char *q, const char *key, char *out, size_t len)
{
    char *raw = malloc(len * 3 + 1);
    bool ok = q && raw && httpd_query_key_value(q, key, raw, len * 3 + 1) == ESP_OK;
    if (ok) {
        size_t o = 0;
        for (const char *s = raw; *s && o + 1 < len; s++) {
            if (*s == '%' && s[1] && s[2]) {
                char hex[3] = {s[1], s[2], 0};
                out[o++] = (char)strtol(hex, NULL, 16);
                s += 2;
            } else {
                out[o++] = *s == '+' ? ' ' : *s;
            }
        }
        out[o] = '\0';
    }
    free(raw);
    return ok;
}

// ?key=... percent-decoded into out; false if it isn't there.
static bool query_str(httpd_req_t *req, const char *key, char *out, size_t len)
{
    size_t qlen = httpd_req_get_url_query_len(req) + 1;
    char *q = qlen > 1 ? malloc(qlen) : NULL;
    bool ok = q && httpd_req_get_url_query_str(req, q, qlen) == ESP_OK && form_str(q, key, out, len);
    free(q);
    return ok;
}

static int query_int(httpd_req_t *req, const char *key, int fallback)
{
    char v[16];
    return query_str(req, key, v, sizeof(v)) ? atoi(v) : fallback;
}

static esp_err_t send_json(httpd_req_t *req, cJSON *root)
{
    char *s = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_sendstr(req, s ? s : "{}");
    free(s);
    return err;
}

static esp_err_t send_raw_json(httpd_req_t *req, const char *s)
{
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, s);
}

static esp_err_t send_page(httpd_req_t *req, const char *html)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, html);
}

// The setup page while the hotspot is open, the status page otherwise.
static esp_err_t page(httpd_req_t *req)
{
    return send_page(req, setup_active() ? setup_html : index_html);
}

static esp_err_t wifi_page(httpd_req_t *req)
{
    return send_page(req, setup_html);
}

// The calibration and the last touch points, raw and mapped.
static void add_touch(cJSON *root)
{
    cJSON *t = cJSON_AddObjectToObject(root, "touch");
    touch_cal_t c;
    board_touch_cal(&c);
    cJSON *cal = cJSON_AddObjectToObject(t, "calibration");
    cJSON_AddBoolToObject(cal, "swap", c.swap);
    cJSON_AddNumberToObject(cal, "ax", c.ax);
    cJSON_AddNumberToObject(cal, "bx", c.bx);
    cJSON_AddNumberToObject(cal, "ay", c.ay);
    cJSON_AddNumberToObject(cal, "by", c.by);
    touch_log_t log[TOUCH_LOG_N];
    int n = board_touch_log(log, TOUCH_LOG_N);
    cJSON *pts = cJSON_AddArrayToObject(t, "points"); // [ms, raw x, raw y, x, y]; x = -1: lifted
    for (int i = 0; i < n; i++) {
        cJSON *p = cJSON_CreateArray();
        cJSON_AddItemToArray(p, cJSON_CreateNumber(log[i].ms));
        cJSON_AddItemToArray(p, cJSON_CreateNumber(log[i].raw_x));
        cJSON_AddItemToArray(p, cJSON_CreateNumber(log[i].raw_y));
        cJSON_AddItemToArray(p, cJSON_CreateNumber(log[i].x));
        cJSON_AddItemToArray(p, cJSON_CreateNumber(log[i].y));
        cJSON_AddItemToArray(pts, p);
    }
}

static void add_board(cJSON *root)
{
    const board_info_t *bi = board_info();
    cJSON *b = cJSON_AddObjectToObject(root, "board");
    cJSON_AddStringToObject(b, "name", bi->name);
    cJSON_AddStringToObject(b, "rev", bi->rev);
    cJSON_AddStringToObject(b, "display", bi->display);
    cJSON_AddStringToObject(b, "touch", bi->touch);
    cJSON_AddNumberToObject(b, "width", LCD_W);
    cJSON_AddNumberToObject(b, "height", LCD_H);
}

// Each memory: what it is and how big, what is free in it now; and the flash's partitions.
static void add_memory(cJSON *root)
{
    cJSON *mem = cJSON_AddArrayToObject(root, "memory");
    char id[64], now[64];
    // read from the flash chip once: each read stops the caches, and with them the video, for a moment
    static uint32_t flash, jedec;
    if (!jedec) {
        esp_flash_get_physical_size(NULL, &flash);
        esp_flash_read_id(NULL, &jedec);
    }
    const char *maker = "";
    switch (jedec >> 16) {
    case 0xc8: maker = "GigaDevice, "; break;
    case 0xef: maker = "Winbond, "; break;
    case 0x20: maker = "XMC, "; break;
    case 0x68: maker = "Boya, "; break;
    case 0x5e: maker = "Zbit, "; break;
    case 0xc2: maker = "Macronix, "; break;
    }
#if CONFIG_ESPTOOLPY_FLASHFREQ_120M
    const int flash_mhz = 120;
#else
    const int flash_mhz = 80;
#endif
#if CONFIG_ESPTOOLPY_FLASHMODE_QIO
    const char *flash_mode = "QIO";
    const int flash_bits = 4;
#else
    const char *flash_mode = "DIO";
    const int flash_bits = 2;
#endif
    // peak bandwidths: 4 (QIO) or 2 (DIO) bits a clock from the flash; 16 bits a clock (8 lines, both
    // edges) from octal PSRAM, 8 from quad; 32 bits a clock from the SRAM and ROM
    snprintf(id, sizeof(id), "%sID %06lx, %s %d MHz, %d MB/s", maker, (unsigned long)jedec, flash_mode, flash_mhz,
             flash_mhz * flash_bits / 8);
    const esp_partition_t *run = esp_ota_get_running_partition();
    snprintf(now, sizeof(now), "running from %s", run ? run->label : "?");
    struct {
        const char *part;
        size_t size;
        const char *id, *now;
    } m[5];
    int n = 0;
    m[n++] = (typeof(m[0])){"Flash", flash, id, now};
    char pid[48] = "", pnow[64] = "";
    if (esp_psram_get_size()) {
#if CONFIG_SPIRAM_MODE_OCT
        snprintf(pid, sizeof(pid), "octal, %d MHz, %d MB/s", CONFIG_SPIRAM_SPEED, CONFIG_SPIRAM_SPEED * 2);
#else
        snprintf(pid, sizeof(pid), "quad, %d MHz, %d MB/s", CONFIG_SPIRAM_SPEED, CONFIG_SPIRAM_SPEED);
#endif
        snprintf(pnow, sizeof(pnow), "%u KB free, largest %u KB", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) >> 10),
                 (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) >> 10));
        m[n++] = (typeof(m[0])){"PSRAM", esp_psram_get_size(), pid, pnow};
    }
    char inow[64];
    snprintf(inow, sizeof(inow), "%u KB free, largest %u KB, lowest %u KB",
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) >> 10),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) >> 10),
             (unsigned)(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) >> 10));
    char cpu[40];
    snprintf(cpu, sizeof(cpu), "ESP32-S3, %d MHz, %d MB/s", CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
             CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ * 4); // the CPU's clock
    m[n++] = (typeof(m[0])){"SRAM", 512 << 10, cpu, inow};
    m[n++] = (typeof(m[0])){"RTC RAM", 16 << 10, "ESP32-S3", "-"};
    m[n++] = (typeof(m[0])){"ROM", 384 << 10, cpu, "-"};
    for (int i = 0; i < n; i++) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "part", m[i].part);
        cJSON_AddNumberToObject(o, "size", m[i].size);
        cJSON_AddStringToObject(o, "id", m[i].id);
        cJSON_AddStringToObject(o, "now", m[i].now);
        cJSON_AddItemToArray(mem, o);
    }
    cJSON *parts = cJSON_AddArrayToObject(root, "partitions");
    esp_partition_iterator_t it = esp_partition_find(ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY, NULL);
    for (; it; it = esp_partition_next(it)) {
        const esp_partition_t *p = esp_partition_get(it);
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "label", p->label);
        cJSON_AddNumberToObject(o, "offset", p->address);
        cJSON_AddNumberToObject(o, "size", p->size);
        cJSON_AddItemToArray(parts, o);
    }
    esp_partition_iterator_release(it);
}

// The board, its chips and what they read now, for the chips page.
static esp_err_t chips(httpd_req_t *req)
{
    cJSON *root = cJSON_CreateObject();
    add_board(root);
    char *buf = malloc(3072);
    if (buf) {
        board_chips_json(buf, 3072);
        cJSON_AddItemToObject(root, "chips", cJSON_Parse(buf));
        free(buf);
    }
    cJSON_AddStringToObject(root, "i2c", board_i2c_devices());
    float a[3];
    if (board_accel(&a[0], &a[1], &a[2])) {
        cJSON *acc = cJSON_AddArrayToObject(root, "accel_g");
        for (int i = 0; i < 3; i++) {
            cJSON_AddItemToArray(acc, cJSON_CreateNumber(round(a[i] * 100.0) / 100));
        }
    }
    cJSON_AddNumberToObject(root, "imu_temp_c", round(board_imu_temp() * 10.0) / 10);
    cJSON_AddNumberToObject(root, "chip_temp_c", round(board_chip_temp() * 10.0) / 10);
    battery_t bat;
    board_battery(&bat);
    cJSON *b = cJSON_AddObjectToObject(root, "battery");
    cJSON_AddNumberToObject(b, "mv", bat.mv);
    cJSON_AddNumberToObject(b, "percent", bat.percent);
    cJSON_AddBoolToObject(b, "charging", bat.charging);
    cJSON_AddBoolToObject(b, "usb", bat.usb);
    cJSON_AddNumberToObject(root, "screen_w", LCD_W);
    cJSON_AddNumberToObject(root, "screen_h", LCD_H);
    add_memory(root);
    add_touch(root);
    return send_json(req, root);
}

// tools/favicon.py draws it
static esp_err_t favicon(httpd_req_t *req)
{
    httpd_resp_set_type(req, "image/x-icon");
    httpd_resp_set_hdr(req, "Cache-Control", "max-age=86400");
    return httpd_resp_send(req, (const char *)favicon_start, favicon_end - favicon_start);
}

static esp_err_t chips_page(httpd_req_t *req)
{
    return send_page(req, chips_html);
}

static esp_err_t status(httpd_req_t *req)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "fw", CHANNELSTV_VERSION);
    cJSON_AddStringToObject(root, "name", bridge_board_name());
    cJSON_AddStringToObject(root, "idf", esp_app_get_description()->idf_ver);
    cJSON_AddNumberToObject(root, "uptime_s", esp_timer_get_time() / 1000000);
    cJSON_AddStringToObject(root, "reset_reason", app_reset_reason());
    add_board(root);
    const esp_partition_t *run = esp_ota_get_running_partition();
    cJSON_AddStringToObject(root, "partition", run ? run->label : "");
    cJSON_AddBoolToObject(root, "ota_enabled", app_ota_enabled());
    cJSON_AddStringToObject(root, "last_update", update_last());
    static const char *const modes[] = {"full", "read-only", "off"};
    cJSON_AddStringToObject(root, "web_control", modes[app_web_mode()]);
    net_t net;
    app_net(&net);
    cJSON *wifi = cJSON_AddObjectToObject(root, "wifi");
    cJSON_AddBoolToObject(wifi, "connected", net.connected);
    cJSON_AddStringToObject(wifi, "ssid", net.ssid);
    cJSON_AddStringToObject(wifi, "ip", net.ip);
    cJSON_AddNumberToObject(wifi, "rssi", net.rssi);
    cJSON_AddNumberToObject(wifi, "drops", net.drops);
    cJSON_AddNumberToObject(wifi, "last_reason", net.last_reason);
    battery_t bat;
    board_battery(&bat);
    cJSON *b = cJSON_AddObjectToObject(root, "battery");
    cJSON_AddBoolToObject(b, "present", bat.mv > 0); // the radio firmware's sign of a battery: a reading
    cJSON_AddNumberToObject(b, "mv", bat.mv);
    cJSON_AddNumberToObject(b, "percent", bat.percent);
    cJSON_AddBoolToObject(b, "charging", bat.charging);
    cJSON_AddBoolToObject(b, "usb", bat.usb);
    cJSON_AddNumberToObject(root, "chip_temp_c", board_chip_temp());
    cJSON *ram = cJSON_AddObjectToObject(root, "internal_ram");
    cJSON_AddNumberToObject(ram, "free", heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(ram, "largest", heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(ram, "lowest", heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(root, "backlight", board_backlight_percent()); // now: dimmed, dark or the screensaver's
    cJSON_AddNumberToObject(root, "volume", app_volume());
    cJSON_AddStringToObject(root, "sound", player_state());
    add_touch(root);
    char *buf = malloc(2048);
    if (buf) {
        bridge_status_json(buf, 2048);
        cJSON_AddItemToObject(root, "bridge", cJSON_Parse(buf));
        tv_status_json(buf, 2048);
        cJSON_AddItemToObject(root, "tv", cJSON_Parse(buf));
        free(buf);
    }
    return send_json(req, root);
}

static esp_err_t settings(httpd_req_t *req)
{
    char v[64];
    if (query_str(req, "bridge", v, sizeof(v))) {
        bridge_set_override(v);
    }
    if (query_str(req, "name", v, sizeof(v))) {
        bridge_set_board_name(v);
    }
    if (query_str(req, "picture", v, sizeof(v))) {
        bridge_set_picture(v);
    }
    int te = query_int(req, "tesync", -1);
    if (te >= 0) {
        board_set_te_sync(te); // until the next restart
    }
    if (query_str(req, "size", v, sizeof(v))) {
        int w = 0, h = 0;
        sscanf(v, "%dx%d", &w, &h); // "320x180"; "0x0": the board's own
        bridge_set_size(w, h);
    }
    if (query_str(req, "fps", v, sizeof(v))) {
        bridge_set_fps(atoi(v));
    }
    if (query_str(req, "bitrate", v, sizeof(v))) {
        bridge_set_kbps(atoi(v)); // "auto" (or anything else): Auto
    }
    int vol = query_int(req, "volume", -1);
    if (vol >= 0) {
        app_set_volume(vol);
    }
    int bright = query_int(req, "brightness", -1);
    if (bright >= 0) {
        ui_set_brightness(bright);
    }
    if (query_str(req, "dim", v, sizeof(v))) {
        // "30s", or minutes
        ui_set_dim_seconds(!strcmp(v, "never") ? 0 : strchr(v, 's') ? atoi(v) : atoi(v) * 60);
    }
    if (query_str(req, "off", v, sizeof(v))) {
        ui_set_off_minutes(!strcmp(v, "never") ? 0 : atoi(v));
    }
    static const char *const savers[] = {"clock", "dim", "dark", "none"};
    if (query_str(req, "saver", v, sizeof(v))) {
        for (int i = 0; i < 4; i++) {
            if (!strcmp(v, savers[i])) {
                ui_set_saver(i);
            }
        }
    }
    int clock_bright = query_int(req, "clockbright", -1);
    if (clock_bright >= 0) {
        ui_set_clock_brightness(clock_bright);
    }
    static const char *const texts[] = {"small", "medium", "large"};
    if (query_str(req, "text", v, sizeof(v))) {
        for (int i = 0; i < 3; i++) {
            if (!strcmp(v, texts[i])) {
                ui_set_text(i);
            }
        }
    }
    int rows = query_int(req, "rows", -1);
    if (rows >= 0) {
        ui_set_rows(rows);
    }
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "bridge", bridge_override());
    cJSON_AddStringToObject(root, "name", bridge_board_name());
    cJSON_AddStringToObject(root, "picture", bridge_picture());
    int pw, ph;
    bridge_size(&pw, &ph);
    char size[16];
    snprintf(size, sizeof(size), "%dx%d", pw, ph);
    cJSON_AddStringToObject(root, "size", size);
    cJSON_AddBoolToObject(root, "tesync", board_te_sync());
    cJSON_AddNumberToObject(root, "te_period_us", board_te_period_us());
    if (LCD_W * LCD_H > 240 * 240) { // the 1.54 has neither: always 24 fps, 1:1
        cJSON_AddNumberToObject(root, "fps", bridge_fps());
    }
    if (bridge_kbps()) {
        cJSON_AddNumberToObject(root, "bitrate", bridge_kbps());
    } else {
        cJSON_AddStringToObject(root, "bitrate", "auto");
    }
    cJSON_AddNumberToObject(root, "volume", app_volume());
    cJSON_AddNumberToObject(root, "brightness", ui_brightness());
    if (!ui_dim_seconds()) {
        cJSON_AddStringToObject(root, "dim", "never");
    } else if (ui_dim_seconds() < 60) {
        cJSON_AddStringToObject(root, "dim", "30s");
    } else {
        cJSON_AddNumberToObject(root, "dim", ui_dim_seconds() / 60);
    }
    if (ui_off_minutes()) {
        cJSON_AddNumberToObject(root, "off", ui_off_minutes());
    } else {
        cJSON_AddStringToObject(root, "off", "never");
    }
    cJSON_AddStringToObject(root, "saver", savers[ui_saver()]);
    cJSON_AddNumberToObject(root, "clockbright", ui_clock_brightness());
    if (LCD_W * LCD_H > 240 * 240) { // the AMOLEDs' menus
        cJSON_AddStringToObject(root, "text", texts[ui_text()]);
        cJSON_AddNumberToObject(root, "rows", ui_rows());
    }
    return send_json(req, root);
}

static esp_err_t rescan(httpd_req_t *req)
{
    bridge_rescan();
    return send_raw_json(req, "{\"ok\":true}");
}

// A page of a folder or a search, as JSON: {"total":N,"entries":[...]}
static esp_err_t send_entries(httpd_req_t *req, const cd_entry_t *e, int n, int total)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "total", total);
    cJSON *arr = cJSON_AddArrayToObject(root, "entries");
    for (int i = 0; i < n; i++) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "id", e[i].id);
        cJSON_AddStringToObject(o, "title", e[i].title);
        cJSON_AddBoolToObject(o, "container", e[i].container);
        if (e[i].container) {
            cJSON_AddNumberToObject(o, "children", e[i].children);
        } else {
            cJSON_AddBoolToObject(o, "live", e[i].live);
            cJSON_AddStringToObject(o, "url", e[i].url);
            cJSON_AddNumberToObject(o, "duration_s", e[i].duration_s);
            cJSON_AddBoolToObject(o, "time_seek", e[i].time_seek);
            if (e[i].last_pos_s >= 0) {
                cJSON_AddNumberToObject(o, "last_pos_s", e[i].last_pos_s);
            }
            if (e[i].play_count >= 0) {
                cJSON_AddNumberToObject(o, "play_count", e[i].play_count);
            }
        }
        cJSON_AddItemToArray(arr, o);
    }
    return send_json(req, root);
}

static esp_err_t browse(httpd_req_t *req)
{
    char id[80] = "0";
    query_str(req, "id", id, sizeof(id));
    int start = query_int(req, "start", 0), total = 0;
    cd_entry_t *e = heap_caps_malloc(20 * sizeof(cd_entry_t), MALLOC_CAP_SPIRAM);
    int n = e ? bridge_browse(id, start < 0 ? 0 : start, 20, e, &total) : -1;
    esp_err_t err = n < 0 ? httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "the bridge didn't answer")
                          : send_entries(req, e, n, total);
    heap_caps_free(e);
    return err;
}

// ?q=words[&start=N]: recordings, movies and shows whose titles hold every word, 20 at a time
// (the bridge's UPnP Search); {"no_search":true} if the bridge has none, for the page to search
// by itself.
static esp_err_t search(httpd_req_t *req)
{
    char q[128] = "";
    query_str(req, "q", q, sizeof(q));
    int start = query_int(req, "start", 0), total = 0;
    cd_entry_t *e = heap_caps_malloc(20 * sizeof(cd_entry_t), MALLOC_CAP_SPIRAM);
    int n = e ? bridge_search(q, start < 0 ? 0 : start, 20, e, &total) : -1;
    esp_err_t err = n == -2  ? send_raw_json(req, "{\"no_search\":true,\"total\":0,\"entries\":[]}")
                    : n < 0 ? httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "the bridge didn't answer")
                            : send_entries(req, e, n, total);
    heap_caps_free(e);
    return err;
}

static esp_err_t play(httpd_req_t *req)
{
    char *url = malloc(256), title[96] = "";
    if (!url || !query_str(req, "url", url, 256)) {
        free(url);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "url=");
    }
    query_str(req, "title", title, sizeof(title));
    char why[96];
    if (bridge_profile_problem(why, sizeof(why))) {
        free(url);
        cJSON *root = cJSON_CreateObject();
        cJSON_AddBoolToObject(root, "ok", false);
        cJSON_AddStringToObject(root, "error", bridge_problem_help());
        cJSON_AddStringToObject(root, "profile_problem", why);
        return send_json(req, root);
    }
    char id[80] = "";
    query_str(req, "id", id, sizeof(id));
    bool ok = ui_play(url, title[0] ? title : url, query_int(req, "live", 0), id, query_int(req, "duration", 0),
                      query_int(req, "seek", 0), query_int(req, "at", -1));
    free(url);
    return send_raw_json(req, ok ? "{\"ok\":true}" : "{\"ok\":false,\"error\":\"another start is under way\"}");
}

// ?set=auto|0..3, ?fake=x,y,z (g) or fake=off; the rotation either way.
static esp_err_t rotation(httpd_req_t *req)
{
    char v[40];
    if (query_str(req, "set", v, sizeof(v))) {
        rotate_set(!strcmp(v, "auto") ? ROTATE_AUTO : atoi(v));
    }
    if (query_str(req, "fake", v, sizeof(v))) {
        float x, y, z;
        bool fake = sscanf(v, "%f,%f,%f", &x, &y, &z) == 3;
        rotate_fake(fake, fake ? x : 0, fake ? y : 0, fake ? z : 0);
    }
    char buf[256];
    rotate_status_json(buf, sizeof(buf));
    return send_raw_json(req, buf);
}

// ?by=±seconds seeks the recording that plays; without it, where it is.
static esp_err_t seek(httpd_req_t *req)
{
    int at, dur;
    bool ok = ui_seek(query_int(req, "by", 0), &at, &dur);
    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "ok", ok);
    cJSON_AddBoolToObject(root, "seekable", at >= 0);
    cJSON_AddNumberToObject(root, "position_s", at);
    cJSON_AddNumberToObject(root, "duration_s", dur);
    return send_json(req, root);
}

static esp_err_t stop(httpd_req_t *req)
{
    tv_stop();
    return send_raw_json(req, "{\"ok\":true}");
}

// ?gesture=tap|long|up|down|left|right&x=..&y=.. acts as a finger would; reports the last
// touch points either way.
static esp_err_t touch(httpd_req_t *req)
{
    char g[12];
    cJSON *root = cJSON_CreateObject();
    if (query_str(req, "gesture", g, sizeof(g))) {
        cJSON_AddBoolToObject(root, "ok", ui_touch(g, query_int(req, "x", LCD_W / 2), query_int(req, "y", LCD_H / 2)));
    }
    add_touch(root);
    return send_json(req, root);
}

static esp_err_t tv(httpd_req_t *req)
{
    if (query_int(req, "drop", 0)) {
        stream_test_drop();
    }
    char *buf = malloc(2048);
    if (!buf) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "memory");
    }
    tv_status_json(buf, 2048);
    esp_err_t err = send_raw_json(req, buf);
    free(buf);
    return err;
}

// Experiment: /api/perf[?reset=1][&hash=0|1], /api/perf/hashes[?from=N]
static esp_err_t perf(httpd_req_t *req)
{
    if (query_int(req, "reset", 0)) {
        tv_perf_reset(query_int(req, "hash", -1));
    }
    char *buf = malloc(1024);
    if (!buf) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "memory");
    }
    tv_perf_json(buf, 1024);
    esp_err_t err = send_raw_json(req, buf);
    free(buf);
    return err;
}

#if CONFIG_CHANNELSTV_STAGE_TIMING
// Each task's run time (us since start) and core: two of these a while apart give each task's share
static esp_err_t tasks(httpd_req_t *req)
{
    int n = uxTaskGetNumberOfTasks() + 4;
    TaskStatus_t *ts = heap_caps_malloc(n * sizeof(*ts), MALLOC_CAP_SPIRAM);
    char *buf = heap_caps_malloc(4096, MALLOC_CAP_SPIRAM);
    if (!ts || !buf) {
        heap_caps_free(ts);
        heap_caps_free(buf);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "memory");
    }
    n = uxTaskGetSystemState(ts, n, NULL);
    int o = 0;
    for (int i = 0; i < n && o < 3900; i++) {
        BaseType_t core = xTaskGetCoreID(ts[i].xHandle);
        o += snprintf(buf + o, 4096 - o, "%s %d %d %lu\n", ts[i].pcTaskName, (int)core, (int)ts[i].uxCurrentPriority,
                      (unsigned long)ts[i].ulRunTimeCounter);
    }
    httpd_resp_set_type(req, "text/plain");
    esp_err_t e = httpd_resp_send(req, buf, o);
    heap_caps_free(ts);
    heap_caps_free(buf);
    return e;
}

static esp_err_t convcheck(httpd_req_t *req)
{
    char buf[400];
    // by default this panel's picture sideways, 1:1
    h264_convcheck(buf, sizeof(buf), query_int(req, "w", LCD_H), query_int(req, "h", LCD_W), query_int(req, "ow", LCD_H),
                   query_int(req, "oh", LCD_W), query_int(req, "rot", 1));
    return send_raw_json(req, buf);
}
#endif

static esp_err_t perf_hashes(httpd_req_t *req)
{
    char *buf = heap_caps_malloc(32768, MALLOC_CAP_SPIRAM);
    if (!buf) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "memory");
    }
    tv_perf_hashes(buf, 32768, query_int(req, "from", 0));
    httpd_resp_set_type(req, "text/plain");
    esp_err_t err = httpd_resp_sendstr(req, buf);
    free(buf);
    return err;
}

// What the screen shows, as a 24-bit BMP: the current frame while something plays (the draw
// task hands over a copy of the next one it draws) or the overlay over it, otherwise the LVGL screen with the top layer
// ("Tuning", toasts) blended over it.
// One RGB565 pixel (the panel's byte order) into a BGR BMP row
static inline void bmp_px(uint8_t *o, uint16_t c)
{
    c = c >> 8 | c << 8; // the panel's byte order back to RGB565
    o[0] = (c & 0x1f) << 3;
    o[1] = (c >> 5 & 0x3f) << 2;
    o[2] = (c >> 11) << 3;
}

static esp_err_t screen(httpd_req_t *req)
{
    // as it is seen: video turned sideways on a tall panel (and the controls over it) comes out turned with it
    int vrot = board_video_rotation() & 3;
    bool side = (vrot & 1) && LCD_W != LCD_H && (tv_playing() || tv_overlay_shown());
    int sw = side ? LCD_H : LCD_W, sh = side ? LCD_W : LCD_H;
    int row = (sw * 3 + 3) & ~3, size = 54 + row * sh; // BMP rows are padded to 4 bytes (410 x 3 is not)
    uint8_t *bmp = heap_caps_calloc(1, size, MALLOC_CAP_SPIRAM);
    if (!bmp) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "memory");
    }
    uint8_t *px = bmp + 54; // rows bottom up, BGR
    int w, h;
    const uint16_t *ov = tv_overlay_shown();
    const uint8_t *yuv = ov ? NULL : tv_capture(&w, &h, 500);
    if (ov) { // the playback controls, the details or a seek over the picture, in the panel's own order
        for (int y = 0; y < sh; y++) {
            uint8_t *o = px + (sh - 1 - y) * row;
            for (int x = 0; x < sw; x++, o += 3) {
                // seen sideways, (x, y) is panel row sw - 1 - x, column y (rot 1), or row x, column sh - 1 - y (rot 3)
                int pr = !side ? y : vrot == 1 ? sw - 1 - x : x, pc = !side ? x : vrot == 1 ? y : sh - 1 - y;
                bmp_px(o, ov[pr * LCD_W + pc]);
            }
        }
    } else if (yuv) {
        // two of the frame's rows at a time; sideways across the screen's width as drawn, stretched to it; else
        // upright, and a frame bigger than the panel (made for it sideways) shows its middle
        uint16_t *line = heap_caps_malloc(w * 2 * sizeof(uint16_t), MALLOC_CAP_SPIRAM);
        if (!line) {
            heap_caps_free(bmp);
            return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "memory");
        }
        int dw = side ? sw : w, dh = side ? (sw * h / w) & ~1 : h;
        dh = dh > sh ? sh : dh;
        int x0 = (sw - dw) / 2, y0 = (sh - dh) / 2;
        int xa = x0 < 0 ? -x0 : 0, xb = x0 + dw > sw ? sw - x0 : dw;
        const uint8_t *pu = yuv + w * h, *pv = pu + (w / 2) * (h / 2);
        for (int dy = 0, last = -2; dy < dh; dy++) {
            int y = dy * h / dh & ~1, k = dy * h / dh - y; // the source row, in its pair
            if (y != last) {
                int n = h - y < 2 ? h - y : 2;
                h264_i420_rows_to_rgb565be(yuv + y * w, pu + y / 2 * (w / 2), pv + y / 2 * (w / 2), w, w, n, line);
                last = y;
            }
            int py = y0 + dy;
            if (py < 0 || py >= sh) {
                continue;
            }
            uint8_t *o = px + (sh - 1 - py) * row + (x0 + xa) * 3;
            for (int x = xa; x < xb; x++, o += 3) {
                bmp_px(o, line[k * w + x * w / dw]);
            }
        }
        heap_caps_free(line);
    } else if (tv_playing()) {
        // playback holds LVGL, or a start is taking it over: a snapshot of the tuning screen then restarted
        // the board (interrupt watchdog)
        heap_caps_free(bmp);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, tv_first_picture_ms() ? "no frame" : "starting");
    } else {
        if (!lvgl_port_lock(1000)) {
            heap_caps_free(bmp);
            return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "busy");
        }
        lv_draw_buf_t *base = lv_snapshot_take(lv_screen_active(), LV_COLOR_FORMAT_RGB888);
        lv_draw_buf_t *top = lv_snapshot_take(lv_layer_top(), LV_COLOR_FORMAT_ARGB8888);
        lvgl_port_unlock();
        for (int y = 0; base && y < sh && y < base->header.h; y++) {
            const uint8_t *b = base->data + y * base->header.stride;
            const uint8_t *t = top && y < top->header.h ? top->data + y * top->header.stride : NULL;
            uint8_t *o = px + (sh - 1 - y) * row;
            for (int x = 0; x < sw && x < base->header.w; x++) {
                int a = t && x < top->header.w ? t[x * 4 + 3] : 0;
                for (int c = 0; c < 3; c++) {
                    o[x * 3 + c] = (b[x * 3 + c] * (255 - a) + (a ? t[x * 4 + c] * a : 0)) / 255;
                }
            }
        }
        if (base) {
            lv_draw_buf_destroy(base);
        }
        if (top) {
            lv_draw_buf_destroy(top);
        }
    }
    bmp[0] = 'B';
    bmp[1] = 'M';
    uint32_t fields[] = {size, 0, 54, 40, (uint32_t)sw, (uint32_t)sh};
    memcpy(bmp + 2, fields, sizeof(fields));
    bmp[26] = 1;
    bmp[28] = 24;
    httpd_resp_set_type(req, "image/bmp");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_send(req, (const char *)bmp, size);
    heap_caps_free(bmp);
    return err;
}

// ---------------------------------------------------------------- wi-fi setup

static esp_err_t wifi_state(httpd_req_t *req)
{
    net_t net;
    app_net(&net);
    char text[96], prev[33] = "";
    setup_status(text, sizeof(text));
    app_previous_wifi(prev, sizeof(prev), NULL, 0);
    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "hotspot", setup_active());
    cJSON_AddStringToObject(root, "status", text);
    cJSON_AddBoolToObject(root, "failed", setup_failed());
    cJSON_AddBoolToObject(root, "connected", net.connected);
    cJSON_AddStringToObject(root, "ssid", net.ssid);
    cJSON_AddStringToObject(root, "ip", net.ip);
    cJSON_AddStringToObject(root, "previous", prev);
    return send_json(req, root);
}

static esp_err_t wifi_scan(httpd_req_t *req)
{
    char *s = setup_scan_json();
    if (!s) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "the radio is busy, try again");
    }
    esp_err_t err = send_raw_json(req, s);
    free(s);
    return err;
}

// Form body ssid=..&password=.., or previous=1 for the network forgotten last.
static esp_err_t wifi_set(httpd_req_t *req)
{
    char body[256] = "";
    int len = req->content_len < (int)sizeof(body) - 1 ? req->content_len : (int)sizeof(body) - 1, got = 0;
    while (got < len) {
        int n = httpd_req_recv(req, body + got, len - got);
        if (n <= 0) {
            return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "body");
        }
        got += n;
    }
    body[got] = '\0';
    char ssid[33] = "", pass[65] = "", v[4];
    if (form_str(body, "previous", v, sizeof(v)) && v[0] == '1') {
        if (!app_previous_wifi(ssid, sizeof(ssid), pass, sizeof(pass))) {
            return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "no previous network");
        }
    } else if (!form_str(body, "ssid", ssid, sizeof(ssid)) || !ssid[0]) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "ssid=");
    } else {
        form_str(body, "password", pass, sizeof(pass));
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"ok\":true}"); // before: the hotspot may change channel to follow
    app_set_wifi(ssid, pass);
    return ESP_OK;
}

static void forget_soon(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(500));
    app_forget_wifi();
}

static esp_err_t wifi_forget(httpd_req_t *req)
{
    send_raw_json(req, "{\"ok\":true,\"restarting\":true}");
    xTaskCreate(forget_soon, "forget", 3072, NULL, 5, NULL);
    return ESP_OK;
}

// On every answer: which board, firmware and start this is, and the board's clock (only once
// SNTP has set it, so no Date means not synced). httpd keeps pointers to the values until the
// answer is sent, and answers one request at a time: static buffers do.
static void id_headers(httpd_req_t *req)
{
    static char server[40], board[64], id[8], uptime[24], date[32];
    snprintf(server, sizeof(server), "channelstv/%s", CHANNELSTV_VERSION);
    httpd_resp_set_hdr(req, "Server", server);
    const board_info_t *bi = board_info();
    snprintf(board, sizeof(board), bi->rev[0] ? "%s %s" : "%s", bi->name, bi->rev);
    httpd_resp_set_hdr(req, "X-Board", board);
    if (!id[0]) {
        uint8_t mac[6] = {0};
        esp_read_mac(mac, ESP_MAC_WIFI_STA);
        snprintf(id, sizeof(id), "%02x%02x%02x", mac[3], mac[4], mac[5]);
    }
    httpd_resp_set_hdr(req, "X-Board-Id", id);
    snprintf(uptime, sizeof(uptime), "%lld", esp_timer_get_time() / 1000000);
    httpd_resp_set_hdr(req, "X-Uptime", uptime);
    time_t now = time(NULL);
    struct tm tm;
    gmtime_r(&now, &tm);
    if (tm.tm_year + 1900 >= 2025 &&
        strftime(date, sizeof(date), "%a, %d %b %Y %H:%M:%S GMT", &tm)) {
        httpd_resp_set_hdr(req, "Date", date);
    }
}

// While the hotspot is open, any address the board doesn't know (a phone's captive portal
// check) goes to the setup page.
static esp_err_t not_found(httpd_req_t *req, httpd_err_code_t code)
{
    char ip[16], loc[40];
    id_headers(req);
    setup_ap_ip(ip, sizeof(ip));
    if (!ip[0]) {
        return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "not found");
    }
    snprintf(loc, sizeof(loc), "http://%s/", ip);
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", loc);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, NULL, 0);
}

static void restart_soon(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
}

#if CONFIG_CHANNELSTV_WIFI_OUTAGE_TEST
// ?s=N: restarts, then pretends the saved network is down for N seconds (Kconfig test hook)
static esp_err_t wifi_outage(httpd_req_t *req)
{
    int s = query_int(req, "s", 0);
    if (s < 30 || s > 900) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "s=30..900");
    }
    app_fake_wifi_outage(s);
    httpd_resp_sendstr(req, "{\"ok\":true}");
    xTaskCreate(restart_soon, "restart", 2048, NULL, 5, NULL);
    return ESP_OK;
}
#endif

#define OTA_OFF "OTA updates are off: enable them on the board, Settings -> OTA updates"

// The body is a raw app image (build/channelstv.bin). It goes to the spare slot and the board
// reboots into it; main.c rolls back if the new image doesn't reach Wi-Fi in time.
static esp_err_t ota(httpd_req_t *req)
{
    if (!app_ota_enabled()) {
        return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, OTA_OFF);
    }
    if (update_busy()) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "busy with an update");
    }
    if (!update_board_ok()) {
        return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "This board needs a new bootloader: flash channelstv-<version>-full.bin over USB once");
    }
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (!part || req->content_len <= 0 || req->content_len > part->size) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad size");
    }
    tv_stop(); // frees Wi-Fi bandwidth and CPU for the upload
    update_screen_hold(); // nothing draws while the flash is written
    esp_ota_handle_t h;
    if (esp_ota_begin(part, req->content_len, &h) != ESP_OK) {
        update_screen_release();
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "begin");
    }
    char *buf = malloc(8192);
    int left = req->content_len;
    while (buf && left > 0) {
        int n = httpd_req_recv(req, buf, left < 8192 ? left : 8192);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }
        if (n <= 0 || esp_ota_write(h, buf, n) != ESP_OK) {
            break;
        }
        left -= n;
    }
    free(buf);
    if (left > 0) {
        esp_ota_abort(h);
        update_screen_release();
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "upload broke off");
    }
    if (esp_ota_end(h) != ESP_OK || esp_ota_set_boot_partition(part) != ESP_OK) {
        update_screen_release();
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "image rejected");
    }
    update_record(part);
    update_screen_release();
    httpd_resp_sendstr(req, "ok, rebooting\n");
    xTaskCreate(restart_soon, "restart", 2048, NULL, 5, NULL);
    return ESP_OK;
}

// What the board knows of its updates: the last one's outcome, a check or an install under way,
// the versions the last check found.
static esp_err_t update_get(httpd_req_t *req)
{
    return send_json(req, update_status());
}

// ?check=1 fetches the list of versions, ?install=VERSION (or install=latest) installs one of
// them: under the OTA switch, as an image sent to /api/ota is.
static esp_err_t update_post(httpd_req_t *req)
{
    char v[24];
    const char *why = "check=1 or install=VERSION";
    if (!app_ota_enabled()) {
        return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, OTA_OFF);
    }
    bool ok = false;
    if (query_str(req, "install", v, sizeof(v))) {
        ok = update_install(strcmp(v, "latest") ? v : NULL, &why);
    } else if (query_int(req, "check", 0)) {
        ok = update_check();
        why = "busy, or not on the network";
    }
    if (!ok) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, why);
    }
    return send_json(req, update_status());
}

// ---------------------------------------------------------------- web control

// Who may use each address: anyone, the OTA switch, Web control Full (or the setup hotspot, for
// its own page), or Web control Full alone.
typedef enum { ANYONE, OTA_SWITCH, SETUP, FULL } access_t;
typedef struct {
    esp_err_t (*fn)(httpd_req_t *req);
    access_t access;
} route_t;

static esp_err_t gate(httpd_req_t *req)
{
    const route_t *r = req->user_ctx;
    id_headers(req);
    bool ok = r->access == ANYONE || r->access == OTA_SWITCH || app_web_mode() == WEB_FULL ||
              (r->access == SETUP && setup_active());
    if (!ok) {
        return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN,
                                   "Web control is read-only: change it on the board, Settings -> Web control");
    }
    return r->fn(req);
}

static httpd_handle_t s_server;

void web_apply(void)
{
    bool want = app_web_mode() != WEB_OFF || setup_active();
    if (!want && s_server) {
        httpd_stop(s_server);
        s_server = NULL;
    }
    if (!want || s_server) {
        return;
    }
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 8192;
    // above the H.264 decoder (7): a board that can't keep up with a stream still answers
    cfg.task_priority = 8;
#if CONFIG_CHANNELSTV_STAGE_TIMING
    cfg.max_uri_handlers = 32;
#else
    cfg.max_uri_handlers = 30;
#endif
    cfg.recv_wait_timeout = 15;
    cfg.max_resp_headers = 10; // id_headers' 5 and a handler's own
    // a browser keeps several connections open per page: close the idlest instead of refusing
    cfg.lru_purge_enable = true;
    if (httpd_start(&s_server, &cfg) != ESP_OK) {
        s_server = NULL;
        return;
    }
    static const struct {
        const char *uri;
        httpd_method_t method;
        route_t route;
    } uris[] = {
        {"/", HTTP_GET, {page, ANYONE}}, // the setup page while the hotspot is open
        {"/api/status", HTTP_GET, {status, ANYONE}},
        {"/favicon.ico", HTTP_GET, {favicon, ANYONE}},
        {"/chips", HTTP_GET, {chips_page, ANYONE}},
        {"/api/chips", HTTP_GET, {chips, ANYONE}},
        {"/api/ota", HTTP_POST, {ota, OTA_SWITCH}},
        {"/api/update", HTTP_GET, {update_get, ANYONE}},
        {"/api/update", HTTP_POST, {update_post, OTA_SWITCH}},
        {"/wifi", HTTP_GET, {wifi_page, SETUP}},
        {"/api/wifi", HTTP_GET, {wifi_state, SETUP}},
        {"/api/wifi", HTTP_POST, {wifi_set, SETUP}},
        {"/api/wifi/scan", HTTP_GET, {wifi_scan, SETUP}},
        {"/api/wifi/forget", HTTP_POST, {wifi_forget, SETUP}},
        {"/api/settings", HTTP_GET, {settings, FULL}},
        {"/api/rescan", HTTP_GET, {rescan, FULL}},
        {"/api/browse", HTTP_GET, {browse, FULL}},
        {"/api/search", HTTP_GET, {search, FULL}},
        {"/api/play", HTTP_GET, {play, FULL}},
        {"/api/stop", HTTP_GET, {stop, FULL}},
        {"/api/seek", HTTP_GET, {seek, FULL}},
        {"/api/rotation", HTTP_GET, {rotation, FULL}},
        {"/api/tv", HTTP_GET, {tv, FULL}},
        {"/api/perf", HTTP_GET, {perf, FULL}},
        {"/api/perf/hashes", HTTP_GET, {perf_hashes, FULL}},
#if CONFIG_CHANNELSTV_STAGE_TIMING
        {"/api/convcheck", HTTP_GET, {convcheck, FULL}},
        {"/api/tasks", HTTP_GET, {tasks, FULL}},
#endif
        {"/api/touch", HTTP_GET, {touch, FULL}},
        {"/api/screen", HTTP_GET, {screen, FULL}},
#if CONFIG_CHANNELSTV_WIFI_OUTAGE_TEST
        {"/api/wifi/outage", HTTP_GET, {wifi_outage, FULL}},
#endif
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        httpd_uri_t u = {.uri = uris[i].uri, .method = uris[i].method, .handler = gate,
                         .user_ctx = (void *)&uris[i].route};
        httpd_register_uri_handler(s_server, &u);
    }
    httpd_register_err_handler(s_server, HTTPD_404_NOT_FOUND, not_found);
}
