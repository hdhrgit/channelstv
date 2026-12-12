// Updates from the project's releases, see update.h.

#include "update.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_flash.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "mbedtls/sha256.h"
#include "nvs_flash.h"

#include "app.h"
#include "tv.h"

static const char *TAG = "update";

#define RELEASES     "https://github.com/" CONFIG_CHANNELSTV_UPDATE_REPO "/releases/"
#define LIST_URL     RELEASES "latest/download/versions.tsv"
#define IMAGE_PREFIX RELEASES "download/"
#define MAX_RELEASES 6
#define LIST_MAX     4096

typedef struct {
    char version[24];
    int boot;
    int size;
    char sha[65];
    char url[200];
} release_t;

static SemaphoreHandle_t s_lock; // the list, the error and the last result
static release_t s_list[MAX_RELEASES];
static int s_n;
static release_t s_target;
static volatile update_state_t s_state;
static volatile unsigned s_gen;
static volatile int s_percent;
static char s_error[96];
static char s_last[96];
static bool s_pending; // the running image is the one just installed, not yet confirmed

static void set_state(update_state_t st)
{
    s_state = st;
    s_gen++;
}

static void fail(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    vsnprintf(s_error, sizeof(s_error), fmt, ap);
    xSemaphoreGive(s_lock);
    va_end(ap);
    ESP_LOGW(TAG, "%s", s_error);
    set_state(UPDATE_ERROR);
}

// ---------------------------------------------------------------- versions

// "1.2.3", "1.2.3-rc1": the three numbers, and whether something follows them. False if it
// isn't one.
static bool version_parse(const char *v, int num[3], const char **pre)
{
    int used = 0;
    if (sscanf(v, "%d.%d.%d%n", &num[0], &num[1], &num[2], &used) != 3) {
        return false;
    }
    *pre = v + used;
    return **pre == '\0' || **pre == '-';
}

// -1, 0, 1 as a is older than, the same as or newer than b; 2 if either isn't a version.
static int version_cmp(const char *a, const char *b)
{
    int x[3], y[3];
    const char *pa, *pb;
    if (!version_parse(a, x, &pa) || !version_parse(b, y, &pb)) {
        return 2;
    }
    for (int i = 0; i < 3; i++) {
        if (x[i] != y[i]) {
            return x[i] < y[i] ? -1 : 1;
        }
    }
    if (!*pa || !*pb) {
        return *pa ? -1 : *pb ? 1 : 0; // 1.2.3 is newer than 1.2.3-rc1
    }
    int c = strcmp(pa, pb);
    return c < 0 ? -1 : c > 0;
}

static bool is_sha(const char *s)
{
    for (int i = 0; i < 64; i++) {
        if (!strchr("0123456789abcdef", s[i]) || !s[i]) {
            return false;
        }
    }
    return s[64] == '\0';
}

// One line of the list into r. False for a comment, a line that isn't one, or an image this
// project didn't release or the spare slot can't hold.
static bool line_parse(char *line, release_t *r)
{
    char *f[5]; // and whatever fields a later list adds after them
    int n = 0;
    for (char *p = line; n < 5; n++) {
        f[n] = p;
        char *tab = strchr(p, '\t');
        if (!tab) {
            n++;
            break;
        }
        *tab = '\0';
        p = tab + 1;
    }
    int num[3];
    const char *pre;
    const esp_partition_t *slot = esp_ota_get_next_update_partition(NULL);
    if (n < 5 || line[0] == '#' || !version_parse(f[0], num, &pre) || strlen(f[0]) >= sizeof(r->version) ||
        strlen(f[4]) >= sizeof(r->url) || !is_sha(f[3])) {
        return false;
    }
    strlcpy(r->version, f[0], sizeof(r->version));
    r->boot = atoi(f[1]);
    r->size = atoi(f[2]);
    strlcpy(r->sha, f[3], sizeof(r->sha));
    strlcpy(r->url, f[4], sizeof(r->url));
    bool ours = !strncmp(r->url, IMAGE_PREFIX, strlen(IMAGE_PREFIX));
    // the test hook's list may name images next to itself
    const char *list = CONFIG_CHANNELSTV_UPDATE_TEST_LIST, *dir = strrchr(list, '/');
    ours = ours || (list[0] && dir && !strncmp(r->url, list, dir - list + 1));
    return ours && slot && r->size >= 64 * 1024 && r->size <= slot->size;
}

// ---------------------------------------------------------------- fetching

// GETs url, following the redirects GitHub answers a release download with (the last one's
// address runs to 900 characters), up to the headers of the 200. NULL with the error set.
static esp_http_client_handle_t get(const char *url)
{
    esp_http_client_config_t cfg = {
        .url = url,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 20000,
        .buffer_size = 2048,
        .buffer_size_tx = 2048,
        .disable_auto_redirect = true,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    for (int hop = 0; c && hop < 5; hop++) {
        esp_err_t err = esp_http_client_open(c, 0);
        if (err != ESP_OK) {
            fail("No connection to the releases (%s)", esp_err_to_name(err));
            break;
        }
        if (esp_http_client_fetch_headers(c) < 0) {
            fail("The releases' server broke off");
            break;
        }
        int status = esp_http_client_get_status_code(c);
        if (status == 200) {
            return c;
        }
        if (status != 301 && status != 302 && status != 303 && status != 307 && status != 308) {
            if (status == 404) {
                fail("The latest release has no version list (404)");
            } else {
                fail("The releases' server answered %d", status);
            }
            break;
        }
        esp_http_client_set_redirection(c);
        esp_http_client_close(c);
    }
    if (c) {
        if (s_state != UPDATE_ERROR) {
            fail("Too many redirects");
        }
        esp_http_client_cleanup(c);
    } else {
        fail("No memory for the connection");
    }
    return NULL;
}

static void check_task(void *arg)
{
    esp_http_client_handle_t c = get(CONFIG_CHANNELSTV_UPDATE_TEST_LIST[0] ? CONFIG_CHANNELSTV_UPDATE_TEST_LIST : LIST_URL);
    char *body = c ? malloc(LIST_MAX + 1) : NULL;
    if (body) {
        int len = 0, n;
        while (len < LIST_MAX && (n = esp_http_client_read(c, body + len, LIST_MAX - len)) > 0) {
            len += n;
        }
        body[len] = '\0';
        release_t *list = calloc(MAX_RELEASES, sizeof(release_t));
        int count = 0;
        char *save;
        for (char *line = strtok_r(body, "\r\n", &save); list && line && count < MAX_RELEASES; line = strtok_r(NULL, "\r\n", &save)) {
            if (line_parse(line, &list[count])) {
                count++;
            }
        }
        if (count) {
            xSemaphoreTake(s_lock, portMAX_DELAY);
            memcpy(s_list, list, sizeof(s_list));
            s_n = count;
            xSemaphoreGive(s_lock);
            ESP_LOGI(TAG, "%d on offer, the newest %s", count, list[0].version);
            set_state(UPDATE_CHECKED);
        } else {
            fail("The version list is empty");
        }
        free(list);
    } else if (c) {
        fail("No memory for the list");
    }
    free(body);
    if (c) {
        esp_http_client_cleanup(c);
    }
    vTaskDelete(NULL);
}

// Nothing draws on the screen while the flash is written: a panel transfer that ends during a
// flash write has its interrupt held back until the write is over, and the SPI driver then
// crashed in it (LoadProhibited in spi_bus_lock_bg_exit, seen with the Update row counting
// the percent). Holding LVGL's lock keeps new drawing out (playback holds it too, so this
// also waits for it to stop); the wait lets what was already on its way to the panel finish.
bool update_screen_hold(void)
{
    lvgl_port_lock(0);
    vTaskDelay(pdMS_TO_TICKS(40));
    return true;
}

void update_screen_release(void)
{
    lvgl_port_unlock();
}

static void install_task(void *arg)
{
    const release_t *r = &s_target;
    ESP_LOGI(TAG, "installing %s from %s", r->version, r->url);
    tv_stop(); // the flash writes would stall the picture, and the board restarts anyway
    esp_http_client_handle_t c = get(r->url);
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    esp_ota_handle_t h = 0;
    char *buf = c ? malloc(8192) : NULL;
    bool begun = false, held = false;
    if (!c) {
        // the error is set
    } else if (!buf) {
        fail("No memory for the download");
    } else if (esp_http_client_get_content_length(c) != r->size) {
        fail("The image's size differs from the list's");
    } else if ((held = update_screen_hold()) && esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &h) != ESP_OK) {
        fail("The spare slot can't be written");
    } else {
        begun = true;
        mbedtls_sha256_context sha;
        mbedtls_sha256_init(&sha);
        mbedtls_sha256_starts(&sha, 0);
        int got = 0;
        while (got < r->size) {
            int n = esp_http_client_read(c, buf, r->size - got < 8192 ? r->size - got : 8192);
            if (n <= 0) {
                fail("The download broke off at %d %%", s_percent);
                break;
            }
            if (esp_ota_write(h, buf, n) != ESP_OK) {
                fail("Writing the image failed");
                break;
            }
            mbedtls_sha256_update(&sha, (const unsigned char *)buf, n);
            got += n;
            int percent = (int)((int64_t)got * 100 / r->size);
            if (percent != s_percent) {
                s_percent = percent;
                s_gen++;
                if (percent % 5 == 0 && percent < 100) {
                    // the screen gets a moment to show how far it is
                    update_screen_release();
                    vTaskDelay(pdMS_TO_TICKS(250));
                    update_screen_hold();
                }
            }
        }
        unsigned char sum[32];
        char hex[65];
        mbedtls_sha256_finish(&sha, sum);
        mbedtls_sha256_free(&sha);
        for (int i = 0; i < 32; i++) {
            sprintf(hex + i * 2, "%02x", sum[i]);
        }
        esp_app_desc_t desc;
        if (got < r->size) {
            // the error is set
        } else if (strcmp(hex, r->sha)) {
            fail("The image's SHA-256 differs from the list's");
        } else if (esp_ota_end(h) != ESP_OK) {
            begun = false; // esp_ota_end frees the handle either way
            fail("The image isn't valid");
        } else if (esp_ota_get_partition_description(part, &desc) != ESP_OK ||
                   strcmp(desc.project_name, esp_app_get_description()->project_name)) {
            begun = false;
            fail("The image isn't this firmware");
        } else if (esp_ota_set_boot_partition(part) != ESP_OK) {
            begun = false;
            fail("The image can't be started");
        } else {
            update_record(part);
            ESP_LOGI(TAG, "%s installed, restarting", r->version);
            set_state(UPDATE_RESTARTING);
            update_screen_release();
            vTaskDelay(pdMS_TO_TICKS(1500)); // the screen and the page get to say so
            esp_restart();
        }
    }
    if (begun) {
        esp_ota_abort(h);
    }
    if (held) {
        update_screen_release();
    }
    free(buf);
    if (c) {
        esp_http_client_cleanup(c);
    }
    vTaskDelete(NULL);
}

// The TLS handshake with its certificate check, and the flash writes: a stack in internal RAM.
static bool spawn(TaskFunction_t fn, const char *name)
{
    if (xTaskCreate(fn, name, 8192, NULL, 4, NULL) == pdPASS) {
        return true;
    }
    fail("No memory for the task");
    return false;
}

// ---------------------------------------------------------------- the last update

// NVS, namespace channelstv: upd_from and upd_to (versions), upd_addr (the slot written) and
// upd_ok (1 once that slot's image reached the network).

void update_record(const esp_partition_t *part)
{
    esp_app_desc_t desc;
    nvs_handle_t h;
    if (esp_ota_get_partition_description(part, &desc) != ESP_OK || nvs_open("channelstv", NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    nvs_set_str(h, "upd_from", esp_app_get_description()->version);
    nvs_set_str(h, "upd_to", desc.version);
    nvs_set_u32(h, "upd_addr", part->address);
    nvs_set_u8(h, "upd_ok", 0);
    nvs_commit(h);
    nvs_close(h);
}

static void last_set(const char *from, const char *to)
{
    int cmp = version_cmp(to, from);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (cmp == 0 || cmp == 2) {
        snprintf(s_last, sizeof(s_last), "Installed %s again", to);
    } else {
        snprintf(s_last, sizeof(s_last), "%s from %s to %s", cmp > 0 ? "Updated" : "Went back", from, to);
    }
    xSemaphoreGive(s_lock);
}

void update_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    char from[32] = "", to[32] = "";
    size_t fl = sizeof(from), tl = sizeof(to);
    uint32_t addr = 0;
    uint8_t ok = 0;
    nvs_handle_t h;
    if (nvs_open("channelstv", NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    bool any = nvs_get_str(h, "upd_to", to, &tl) == ESP_OK && nvs_get_str(h, "upd_from", from, &fl) == ESP_OK &&
               nvs_get_u32(h, "upd_addr", &addr) == ESP_OK;
    nvs_get_u8(h, "upd_ok", &ok);
    nvs_close(h);
    const esp_partition_t *run = esp_ota_get_running_partition();
    const char *now = esp_app_get_description()->version;
    if (!any || !run) {
        return;
    }
    if (run->address == addr && !strcmp(now, to)) {
        if (ok) {
            last_set(from, to);
        } else {
            s_pending = true;
            snprintf(s_last, sizeof(s_last), "%s is on trial until it reaches the network", to);
        }
    } else if (!ok && run->address != addr && !strcmp(now, from)) {
        snprintf(s_last, sizeof(s_last), "%s did not start: back on %s", to, from);
    } // else an image written some other way since: nothing to say
    if (s_last[0]) {
        ESP_LOGI(TAG, "%s", s_last);
    }
}

static void confirm_task(void *arg)
{
    char from[32] = "", to[32] = "";
    size_t fl = sizeof(from), tl = sizeof(to);
    nvs_handle_t h;
    if (nvs_open("channelstv", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "upd_ok", 1);
        nvs_commit(h);
        if (nvs_get_str(h, "upd_to", to, &tl) == ESP_OK && nvs_get_str(h, "upd_from", from, &fl) == ESP_OK) {
            last_set(from, to);
            s_gen++;
        }
        nvs_close(h);
    }
    vTaskDelete(NULL);
}

void update_confirmed(void)
{
    if (s_pending) {
        s_pending = false;
        xTaskCreate(confirm_task, "updok", 3072, NULL, 3, NULL); // not on the event task's stack
    }
}

// ---------------------------------------------------------------- for the screen and the page

// Images run the flash at 120 MHz in its high performance mode: they need a bootloader that knows
// that mode (CONFIG_BOOTLOADER_PROJECT_VER 2 or later) and a flash chip IDF 5.4.2 has one for, or
// one that runs at 120 MHz without it: the AMOLED-2.06's 32 MB GigaDevice (0xC84019), which passes
// the start-up timing tuning there.
static int bootloader_version(void)
{
    esp_bootloader_desc_t boot;
    return esp_ota_get_bootloader_description(NULL, &boot) == ESP_OK ? (int)boot.version : 0;
}

bool update_board_ok(void)
{
    static const uint32_t hpm_ids[] = {0x204017, 0x204018, 0x464016, 0x464017, 0x464018,
                                       0xC84016, 0xC84017, 0xC84018, 0x5E4016, 0xC84019};
    uint32_t id = 0;
    if (bootloader_version() < CONFIG_BOOTLOADER_PROJECT_VER || esp_flash_read_id(NULL, &id) != ESP_OK) {
        return false;
    }
    for (int i = 0; i < sizeof(hpm_ids) / sizeof(hpm_ids[0]); i++) {
        if (id == hpm_ids[i]) {
            return true;
        }
    }
    return false;
}

bool update_check(void)
{
    if (update_busy() || !app_online()) {
        return false;
    }
    set_state(UPDATE_CHECKING);
    return spawn(check_task, "updcheck");
}

bool update_install(const char *version, const char **why)
{
    static const char *none = "";
    why = why ? why : &none;
    if (update_busy()) {
        *why = "busy with a check or an update";
        return false;
    }
    if (!update_board_ok()) {
        *why = "This board needs a new bootloader: flash channelstv-<version>-full.bin over USB once";
        return false;
    }
    bool found = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < s_n && !found; i++) {
        if (!version || !strcmp(version, s_list[i].version)) {
            s_target = s_list[i];
            found = true;
        }
    }
    xSemaphoreGive(s_lock);
    if (!found) {
        *why = "that version isn't on the list: check again";
        return false;
    }
    if (s_target.boot > bootloader_version()) {
        *why = "That version needs a new bootloader: flash its full image over USB once";
        return false;
    }
    s_percent = 0;
    set_state(UPDATE_INSTALLING);
    if (!spawn(install_task, "updinst")) {
        *why = "no memory";
        return false;
    }
    return true;
}

update_state_t update_state(void)
{
    return s_state;
}

bool update_busy(void)
{
    update_state_t st = s_state;
    return st == UPDATE_CHECKING || st == UPDATE_INSTALLING || st == UPDATE_RESTARTING;
}

unsigned update_gen(void)
{
    return s_gen;
}

void update_newer(char *out, size_t len)
{
    out[0] = '\0';
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_n && version_cmp(s_list[0].version, esp_app_get_description()->version) == 1) {
        strlcpy(out, s_list[0].version, len);
    }
    xSemaphoreGive(s_lock);
}

int update_percent(void)
{
    return s_percent;
}

const char *update_error(void)
{
    return s_error;
}

const char *update_last(void)
{
    return s_last;
}

cJSON *update_status(void)
{
    static const char *const names[] = {"idle", "checking", "checked", "installing", "restarting", "error"};
    update_state_t st = s_state;
    const char *now = esp_app_get_description()->version;
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "version", now);
    cJSON_AddStringToObject(root, "state", names[st]);
    cJSON_AddBoolToObject(root, "enabled", app_ota_enabled());
    cJSON_AddBoolToObject(root, "board_ok", update_board_ok());
    xSemaphoreTake(s_lock, portMAX_DELAY);
    cJSON_AddStringToObject(root, "last", s_last);
    if (st == UPDATE_ERROR) {
        cJSON_AddStringToObject(root, "error", s_error);
    }
    if (st == UPDATE_INSTALLING || st == UPDATE_RESTARTING) {
        cJSON_AddStringToObject(root, "target", s_target.version);
        cJSON_AddNumberToObject(root, "percent", s_percent);
    }
    cJSON *list = cJSON_AddArrayToObject(root, "releases");
    for (int i = 0; i < s_n; i++) {
        cJSON *r = cJSON_CreateObject();
        int cmp = version_cmp(s_list[i].version, now);
        cJSON_AddStringToObject(r, "version", s_list[i].version);
        cJSON_AddNumberToObject(r, "size", s_list[i].size);
        cJSON_AddNumberToObject(r, "newer", cmp == 2 ? 0 : cmp);
        cJSON_AddItemToArray(list, r);
    }
    xSemaphoreGive(s_lock);
    return root;
}
