/*
 * TV Ad presence beacon (ESP8266, ESP8266_RTOS_SDK v3.4).
 *
 * Plugged into a TV's USB port. The TV app talks to it over the CH340 serial port (UART0, 115200 8N1),
 * one JSON object per line:
 *
 *   TV -> {"op":"info"}
 *   <- {"op":"info","beaconId":"B-0001","ref":"R7K2QXDM","fw":"1.0.0","mac":"f4:cf:a2:e0:25:38","ctr":12,"screen":"HYD-0005","provisioned":true}
 *
 *   TV -> {"op":"sign","nonce":"<hex from the server>","ts":1764170000,"screen":"HYD-0005"}
 *   <- {"op":"sig","beaconId":"B-0001","ref":"R7K2QXDM","nonce":"…","ts":1764170000,"screen":"HYD-0005","ctr":13,"sig":"<64 hex>","code":"482913"}
 *
 * sig = HMAC-SHA256(secret, "tvad-beacon-v1|beaconId|ref|nonce|ts|screen|ctr"); code = first 4 bytes of sig
 * (big endian) mod 1 000 000. The nonce comes from the backend, so a signature proves this beacon was attached
 * to that TV at that moment. ctr only ever grows (kept in NVS), so the backend can spot a cloned beacon.
 *
 * Identity and secret live in the "beacon" partition, written by the backend's flash files, never in this
 * firmware. Lines that are not JSON (the ROM boot message at 74880 baud) are ignored by the TV.
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "cJSON.h"
#include "mbedtls/md.h"

#define FW_VERSION "1.0.0"
#define UART UART_NUM_0
#define LINE_MAX 512
#define LED GPIO_NUM_2 /* on-board LED of most ESP-12 boards, active low */
#define CONFIG_MAGIC "TVADBCN1"

static char beacon_id[24], ref[24], mac_text[18], screen[32];
static uint8_t secret[32];
static bool provisioned;
static uint32_t counter;
static nvs_handle store; // v3.4 still calls it nvs_handle

static uint32_t crc32(const uint8_t *p, size_t n) {
    uint32_t c = 0xFFFFFFFF;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320 & -(c & 1));
    }
    return ~c;
}

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Partition layout: "TVADBCN1" | u16 length (LE) | JSON {"beaconId","ref","secret":"<64 hex>"} | u32 CRC32 of the JSON (LE). */
static void load_config(void) {
    const esp_partition_t *part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, 0x40, "beacon");
    if (!part) return;
    static uint8_t buf[1024];
    if (esp_partition_read(part, 0, buf, sizeof buf) != ESP_OK) return;
    if (memcmp(buf, CONFIG_MAGIC, 8) != 0) return;
    uint16_t len = buf[8] | (buf[9] << 8);
    if (len == 0 || len > sizeof buf - 14) return;
    const uint8_t *json = buf + 10;
    uint32_t want = json[len] | (json[len + 1] << 8) | (json[len + 2] << 16) | ((uint32_t)json[len + 3] << 24);
    if (crc32(json, len) != want) return;
    char *text = strndup((const char *)json, len);
    cJSON *c = cJSON_Parse(text);
    free(text);
    if (!c) return;
    const cJSON *id = cJSON_GetObjectItem(c, "beaconId"), *r = cJSON_GetObjectItem(c, "ref"), *s = cJSON_GetObjectItem(c, "secret");
    if (cJSON_IsString(id) && cJSON_IsString(r) && cJSON_IsString(s) && strlen(s->valuestring) == 64) {
        bool ok = true;
        for (int i = 0; i < 32 && ok; i++) {
            int hi = hexval(s->valuestring[2 * i]), lo = hexval(s->valuestring[2 * i + 1]);
            if (hi < 0 || lo < 0) ok = false; else secret[i] = (uint8_t)(hi << 4 | lo);
        }
        if (ok) {
            strlcpy(beacon_id, id->valuestring, sizeof beacon_id);
            strlcpy(ref, r->valuestring, sizeof ref);
            provisioned = true;
        }
    }
    cJSON_Delete(c);
}

static void send(cJSON *o) {
    char *s = cJSON_PrintUnformatted(o);
    if (s) {
        uart_write_bytes(UART, s, strlen(s));
        uart_write_bytes(UART, "\n", 1);
        free(s);
    }
    cJSON_Delete(o);
}

static void send_error(const char *code) {
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "op", "error");
    cJSON_AddStringToObject(o, "code", code);
    send(o);
}

static void reply_info(void) {
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "op", "info");
    cJSON_AddStringToObject(o, "beaconId", beacon_id);
    cJSON_AddStringToObject(o, "ref", ref);
    cJSON_AddStringToObject(o, "fw", FW_VERSION);
    cJSON_AddStringToObject(o, "mac", mac_text);
    cJSON_AddNumberToObject(o, "ctr", counter);
    cJSON_AddStringToObject(o, "screen", screen);
    cJSON_AddBoolToObject(o, "provisioned", provisioned);
    send(o);
}

static void reply_sign(const cJSON *req) {
    if (!provisioned) { send_error("not_provisioned"); return; }
    const cJSON *nonce = cJSON_GetObjectItem(req, "nonce"), *ts = cJSON_GetObjectItem(req, "ts"), *scr = cJSON_GetObjectItem(req, "screen");
    if (!cJSON_IsString(nonce) || strlen(nonce->valuestring) < 16 || strlen(nonce->valuestring) > 64 || !cJSON_IsNumber(ts) || !cJSON_IsString(scr) || strlen(scr->valuestring) >= sizeof screen) {
        send_error("bad_request");
        return;
    }
    counter++;
    nvs_set_u32(store, "ctr", counter);
    if (strcmp(screen, scr->valuestring) != 0) { // the TV it is plugged into; reported back in "info"
        strlcpy(screen, scr->valuestring, sizeof screen);
        nvs_set_str(store, "screen", screen);
    }
    nvs_commit(store);

    char msg[256];
    long long t = (long long)ts->valuedouble;
    snprintf(msg, sizeof msg, "tvad-beacon-v1|%s|%s|%s|%lld|%s|%u", beacon_id, ref, nonce->valuestring, t, screen, counter);
    uint8_t mac[32];
    mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), secret, sizeof secret, (const uint8_t *)msg, strlen(msg), mac);
    char sig[65], code[7];
    for (int i = 0; i < 32; i++) sprintf(sig + 2 * i, "%02x", mac[i]);
    uint32_t n = ((uint32_t)mac[0] << 24) | (mac[1] << 16) | (mac[2] << 8) | mac[3];
    snprintf(code, sizeof code, "%06u", n % 1000000);

    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "op", "sig");
    cJSON_AddStringToObject(o, "beaconId", beacon_id);
    cJSON_AddStringToObject(o, "ref", ref);
    cJSON_AddStringToObject(o, "nonce", nonce->valuestring);
    cJSON_AddNumberToObject(o, "ts", (double)t);
    cJSON_AddStringToObject(o, "screen", screen);
    cJSON_AddNumberToObject(o, "ctr", counter);
    cJSON_AddStringToObject(o, "sig", sig);
    cJSON_AddStringToObject(o, "code", code);
    send(o);

    gpio_set_level(LED, 0); // short blink: a code was signed
    vTaskDelay(pdMS_TO_TICKS(80));
    gpio_set_level(LED, 1);
}

static void handle(char *line) {
    cJSON *req = cJSON_Parse(line);
    if (!req) { send_error("bad_json"); return; }
    const cJSON *op = cJSON_GetObjectItem(req, "op");
    if (cJSON_IsString(op) && strcmp(op->valuestring, "info") == 0) reply_info();
    else if (cJSON_IsString(op) && strcmp(op->valuestring, "sign") == 0) reply_sign(req);
    else send_error("unknown_op");
    cJSON_Delete(req);
}

void app_main(void) {
    gpio_config_t led = { .pin_bit_mask = 1ULL << LED, .mode = GPIO_MODE_OUTPUT };
    gpio_config(&led);
    gpio_set_level(LED, 1);

    if (nvs_flash_init() != ESP_OK) { nvs_flash_erase(); nvs_flash_init(); }
    nvs_open("beacon", NVS_READWRITE, &store);
    nvs_get_u32(store, "ctr", &counter);
    size_t len = sizeof screen;
    if (nvs_get_str(store, "screen", screen, &len) != ESP_OK) screen[0] = 0;

    uint8_t m[6];
    esp_read_mac(m, ESP_MAC_WIFI_STA);
    snprintf(mac_text, sizeof mac_text, "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
    load_config();

    uart_config_t cfg = { .baud_rate = 115200, .data_bits = UART_DATA_8_BITS, .parity = UART_PARITY_DISABLE, .stop_bits = UART_STOP_BITS_1, .flow_ctrl = UART_HW_FLOWCTRL_DISABLE };
    uart_param_config(UART, &cfg);
    uart_driver_install(UART, 2048, 0, 0, NULL, 0);
    reply_info(); // announce once on boot; the TV also asks

    static char line[LINE_MAX];
    size_t n = 0;
    uint8_t ch;
    for (;;) {
        if (uart_read_bytes(UART, &ch, 1, portMAX_DELAY) != 1) continue;
        if (ch == '\r') continue;
        if (ch == '\n') {
            line[n] = 0;
            if (n) handle(line);
            n = 0;
        } else if (n < LINE_MAX - 1) {
            line[n++] = (char)ch;
        } else {
            n = 0; // over-long line: drop it
            send_error("too_long");
        }
    }
}
