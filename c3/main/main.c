/*
 * TV Ad presence beacon, ESP32-C3 / ESP8685 (ESP-IDF v5.3).
 *
 * Same protocol as the ESP8266 beacon (../main/main.c, ../README.md), one JSON object per line, on two links:
 *  - the chip's own USB port (USB Serial/JTAG, 303a:1001, GPIO18/19): the TV talks to it directly, no USB chip needed;
 *  - UART0 (115200 8N1), for boards with a CH340 or another USB-to-TTL chip: OFF unless built with UART_LINK 1.
 *    The beacon is powered by the TV through the same USB port; with UART off its pins are released (inputs), so a
 *    USB-to-TTL adapter left connected neither gets data nor is fed through TX. Flashing over UART still works (ROM).
 * Each request is answered on the link it came in on.
 *
 *
 *   TV -> {"op":"info"}
 *   <- {"op":"info","beaconId":"B-0001","ref":"R7K2QXDM","fw":"2.0.0","chip":"esp32c3","hwKey":true,"mac":"…","ctr":12,"screen":"HYD-0005","provisioned":true}
 *
 *   TV -> {"op":"sign","nonce":"<hex from the server>","ts":1764170000,"screen":"HYD-0005"}
 *   <- {"op":"sig","beaconId":"B-0001","ref":"R7K2QXDM","nonce":"…","ts":1764170000,"screen":"HYD-0005","ctr":13,"sig":"<64 hex>","code":"482913"}
 *
 * sig = HMAC-SHA256(secret, "tvad-beacon-v1|beaconId|ref|nonce|ts|screen|ctr"); code = first 4 bytes of sig
 * (big endian) mod 1 000 000. The difference from the ESP8266: the secret is never in flash or in this firmware.
 * It is burned once into an eFuse key block with purpose HMAC_UP, read-protected, and the chip's HMAC unit signs
 * with it. Nothing on the chip, this firmware included, can read the key, so a board cannot be cloned.
 *
 * Identity (beaconId, ref) lives in the "beacon" partition, written by the backend's flash file.
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/uart.h"
#include "driver/usb_serial_jtag.h"
#include "driver/gpio.h"
#include "esp_partition.h"
#include "esp_mac.h"
#include "esp_efuse.h"
#include "esp_hmac.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "cJSON.h"

#define FW_VERSION "2.2.0"
/** 1 = also answer on UART0 (CH340 boards). Off: the chip's own USB port only. */
#ifndef UART_LINK
#define UART_LINK 0
#endif
#define UART UART_NUM_0
#define LINE_LEN 512
#define CONFIG_MAGIC "TVADBCN1"

static char beacon_id[24], ref[24], mac_text[18], screen[32];
static bool identity, has_key;
static hmac_key_id_t key_id;
static uint32_t counter;
static nvs_handle_t store;
/** Where a request came from, and where its answer goes. */
typedef enum { LINK_UART, LINK_USB } link_t;
static SemaphoreHandle_t busy; // one request at a time (counter, NVS)

static uint32_t crc32(const uint8_t *p, size_t n) {
    uint32_t c = 0xFFFFFFFF;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320 & -(c & 1));
    }
    return ~c;
}

/* Partition layout: "TVADBCN1" | u16 length (LE) | JSON {"beaconId","ref"} | u32 CRC32 of the JSON (LE). A "secret"
 * field, if a flash file for the ESP8266 is written here by mistake, is ignored. */
static void load_identity(void) {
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
    const cJSON *id = cJSON_GetObjectItem(c, "beaconId"), *r = cJSON_GetObjectItem(c, "ref");
    if (cJSON_IsString(id) && cJSON_IsString(r)) {
        strlcpy(beacon_id, id->valuestring, sizeof beacon_id);
        strlcpy(ref, r->valuestring, sizeof ref);
        identity = true;
    }
    cJSON_Delete(c);
}

/* The eFuse key block burned with purpose HMAC_UP (any of the six). */
static void find_key(void) {
    esp_efuse_block_t block;
    if (esp_efuse_find_purpose(ESP_EFUSE_KEY_PURPOSE_HMAC_UP, &block)) {
        key_id = (hmac_key_id_t)(block - EFUSE_BLK_KEY0);
        has_key = true;
    }
}

static void write_link(link_t l, const char *s, size_t n) {
    if (l == LINK_UART) uart_write_bytes(UART, s, n);
    else usb_serial_jtag_write_bytes(s, n, pdMS_TO_TICKS(50)); // nobody reading the USB port: drop it after 50 ms
}

static void send(link_t l, cJSON *o) {
    char *s = cJSON_PrintUnformatted(o);
    if (s) {
        write_link(l, s, strlen(s));
        write_link(l, "\n", 1);
        free(s);
    }
    cJSON_Delete(o);
}

static void send_error(link_t l, const char *code) {
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "op", "error");
    cJSON_AddStringToObject(o, "code", code);
    send(l, o);
}

static void reply_info(link_t l) {
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "op", "info");
    cJSON_AddStringToObject(o, "beaconId", beacon_id);
    cJSON_AddStringToObject(o, "ref", ref);
    cJSON_AddStringToObject(o, "fw", FW_VERSION);
    cJSON_AddStringToObject(o, "chip", "esp32c3");
    cJSON_AddBoolToObject(o, "hwKey", has_key);
    cJSON_AddStringToObject(o, "mac", mac_text);
    cJSON_AddNumberToObject(o, "ctr", counter);
    cJSON_AddStringToObject(o, "screen", screen);
    cJSON_AddBoolToObject(o, "provisioned", identity && has_key);
    cJSON_AddStringToObject(o, "link", l == LINK_USB ? "usb" : "uart");
    send(l, o);
}

static void reply_sign(link_t l, const cJSON *req) {
    if (!identity || !has_key) { send_error(l, "not_provisioned"); return; }
    const cJSON *nonce = cJSON_GetObjectItem(req, "nonce"), *ts = cJSON_GetObjectItem(req, "ts"), *scr = cJSON_GetObjectItem(req, "screen");
    if (!cJSON_IsString(nonce) || strlen(nonce->valuestring) < 16 || strlen(nonce->valuestring) > 64 || !cJSON_IsNumber(ts) || !cJSON_IsString(scr) || strlen(scr->valuestring) >= sizeof screen) {
        send_error(l, "bad_request");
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
    snprintf(msg, sizeof msg, "tvad-beacon-v1|%s|%s|%s|%lld|%s|%lu", beacon_id, ref, nonce->valuestring, t, screen, (unsigned long)counter);
    uint8_t mac[32];
    if (esp_hmac_calculate(key_id, msg, strlen(msg), mac) != ESP_OK) { send_error(l, "hmac_failed"); return; }
    char sig[65], code[7];
    for (int i = 0; i < 32; i++) sprintf(sig + 2 * i, "%02x", mac[i]);
    uint32_t n = ((uint32_t)mac[0] << 24) | (mac[1] << 16) | (mac[2] << 8) | mac[3];
    snprintf(code, sizeof code, "%06lu", (unsigned long)(n % 1000000));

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
    send(l, o);
}

static void handle(link_t l, char *line) {
    cJSON *req = cJSON_Parse(line);
    if (!req) { send_error(l, "bad_json"); return; }
    const cJSON *op = cJSON_GetObjectItem(req, "op");
    xSemaphoreTake(busy, portMAX_DELAY);
    if (cJSON_IsString(op) && strcmp(op->valuestring, "info") == 0) reply_info(l);
    else if (cJSON_IsString(op) && strcmp(op->valuestring, "sign") == 0) reply_sign(l, req);
    else send_error(l, "unknown_op");
    xSemaphoreGive(busy);
    cJSON_Delete(req);
}

static int read_byte(link_t l, uint8_t *ch) {
    return l == LINK_UART ? uart_read_bytes(UART, ch, 1, portMAX_DELAY) : usb_serial_jtag_read_bytes(ch, 1, portMAX_DELAY);
}

/** One per link: collect lines and answer them. Non-JSON noise is answered with bad_json and otherwise ignored. */
static void reader(void *arg) {
    link_t l = (link_t)(intptr_t)arg;
    char *line = malloc(LINE_LEN);
    size_t n = 0;
    uint8_t ch;
    for (;;) {
        if (read_byte(l, &ch) != 1) continue;
        if (ch == '\r') continue;
        if (ch == '\n') {
            line[n] = 0;
            if (n) handle(l, line);
            n = 0;
        } else if (n < LINE_LEN - 1) {
            line[n++] = (char)ch;
        } else {
            n = 0; // over-long line: drop it
            send_error(l, "too_long");
        }
    }
}

void app_main(void) {
    if (nvs_flash_init() != ESP_OK) { nvs_flash_erase(); nvs_flash_init(); }
    nvs_open("beacon", NVS_READWRITE, &store);
    nvs_get_u32(store, "ctr", &counter);
    size_t len = sizeof screen;
    if (nvs_get_str(store, "screen", screen, &len) != ESP_OK) screen[0] = 0;

    uint8_t m[6];
    esp_read_mac(m, ESP_MAC_WIFI_STA);
    snprintf(mac_text, sizeof mac_text, "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
    load_identity();
    find_key();

    usb_serial_jtag_driver_config_t usb = { .rx_buffer_size = 1024, .tx_buffer_size = 1024 };
    usb_serial_jtag_driver_install(&usb);
    busy = xSemaphoreCreateMutex();
#if UART_LINK
    uart_config_t cfg = { .baud_rate = 115200, .data_bits = UART_DATA_8_BITS, .parity = UART_PARITY_DISABLE, .stop_bits = UART_STOP_BITS_1, .flow_ctrl = UART_HW_FLOWCTRL_DISABLE, .source_clk = UART_SCLK_DEFAULT };
    uart_driver_install(UART, 2048, 0, 0, NULL, 0);
    uart_param_config(UART, &cfg);
    reply_info(LINK_UART); // announce once on boot; the TV also asks
    xTaskCreate(reader, "uart", 4096, (void *)(intptr_t)LINK_UART, 5, NULL);
#else
    gpio_reset_pin(GPIO_NUM_20); // U0RXD
    gpio_reset_pin(GPIO_NUM_21); // U0TXD: no longer driven
#endif
    reader((void *)(intptr_t)LINK_USB);
}
