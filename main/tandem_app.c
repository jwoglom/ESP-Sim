/*
 * The simulated Tandem pump on the board: wires the portable engine
 * (tandemsim) to the radio, the clock and flash, hands it what the phone
 * writes, ticks it once a second, and takes the control panel's commands.
 *
 * The phone's writes are handled here, not in the Bluetooth host's task:
 * pairing's elliptic-curve work takes long enough to hold that task up.
 *
 * TEST EQUIPMENT ONLY: it delivers nothing. Its pairing code and keys are its
 * own, made at random.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "app.h"
#include "esp_log.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "tandem";

static tandem_t pump;
static SemaphoreHandle_t mu;

#define LOCKED(stmt)                       \
    do {                                   \
        xSemaphoreTake(mu, portMAX_DELAY); \
        stmt;                              \
        xSemaphoreGive(mu);                \
    } while (0)

static int64_t now_ms(void *ctx)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (int64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

static int32_t utc_offset(void *ctx)
{
    time_t t = time(NULL);
    struct tm lt, ut;
    localtime_r(&t, &lt);
    gmtime_r(&t, &ut);
    lt.tm_isdst = 0;
    return (int32_t)difftime(mktime(&lt), mktime(&ut));
}

static void random_bytes(void *ctx, uint8_t *out, size_t n)
{
    esp_fill_random(out, n);
}

static void notify(void *ctx, td_chr_t chr, const uint8_t *p, size_t n)
{
    ble_tandem_notify(chr, p, n);
}

static void disconnect(void *ctx)
{
    ble_tandem_disconnect();
}

static void log_line(void *ctx, const char *msg)
{
    ESP_LOGI(TAG, "%s", msg);
}

static const tandem_io_t io = {
    .now_ms = now_ms,
    .utc_offset = utc_offset,
    .random = random_bytes,
    .notify = notify,
    .disconnect = disconnect,
    .save = store_save_tandem,
    .log = log_line,
};

/* What the advertisement says follows the pump: its name, and whether it is
 * showing its pairing code. */
static void advertise(void)
{
    char name[24];
    tandem_name(&pump.st, name);
    ble_tandem_advertise((td_pairing_state_t)pump.st.pairing_state, name);
}

static void handle(const tandem_ev_t *ev)
{
    switch (ev->type) {
    case TANDEM_EV_CONNECTED:
        if (!tandem_on_connect(&pump, ev->number)) {
            ESP_LOGW(TAG, "the pump is taking no connection: dropping the phone");
            ble_tandem_disconnect();
        }
        break;
    case TANDEM_EV_DISCONNECTED:
        tandem_on_disconnect(&pump);
        break;
    case TANDEM_EV_MTU:
        tandem_on_mtu(&pump, ev->number);
        break;
    case TANDEM_EV_SUBSCRIBE:
        tandem_on_subscribe(&pump, (td_chr_t)ev->chr, ev->number != 0);
        break;
    case TANDEM_EV_WRITE:
        tandem_on_write(&pump, (td_chr_t)ev->chr, ev->data, ev->len);
        break;
    }
}

static void tandem_task(void *arg)
{
    static tandem_ev_t ev; /* too large for the stack to hold twice over */
    TickType_t last_tick = xTaskGetTickCount();
    for (;;) {
        TickType_t since = xTaskGetTickCount() - last_tick;
        TickType_t wait = since >= pdMS_TO_TICKS(1000) ? 0 : pdMS_TO_TICKS(1000) - since;
        if (ble_tandem_next_event(&ev, wait)) {
            LOCKED(handle(&ev));
        }
        if (xTaskGetTickCount() - last_tick >= pdMS_TO_TICKS(1000)) {
            last_tick = xTaskGetTickCount();
            LOCKED(tandem_tick(&pump));
        }
    }
}

const tandem_state_t *tandem_app_state(void)
{
    return &pump.st;
}

void tandem_app_start(void)
{
    mu = xSemaphoreCreateMutex();
    static tandem_state_t st;
    if (!store_load_tandem(&st)) {
        tandem_state_fresh(&st, &io);
        store_save_tandem(NULL, &st);
        ESP_LOGI(TAG, "a new Tandem pump");
    }
    tandem_init(&pump, &st, &io);
    char name[24];
    tandem_name(&pump.st, name);
    ESP_LOGW(TAG, "simulating %s, serial %s: delivers nothing, for test phones only", name, pump.st.serial);
    ESP_LOGW(TAG, "pairing code %s%s", pump.st.pairing_code, pump.st.paired ? " (a phone has paired)" : "");
    /* The pairing's elliptic-curve arithmetic runs on this stack. */
    xTaskCreatePinnedToCore(tandem_task, "tandem", 12288, NULL, 5, NULL, tskNO_AFFINITY);
}

/* Once the radio is up. */
void tandem_app_advertise(void)
{
    LOCKED(advertise());
}

/* ---- the panel -------------------------------------------------------------------- */

static bool json_number(const char *j, const char *key, long *out)
{
    char pat[24];
    snprintf(pat, sizeof pat, "\"%s\"", key);
    const char *p = strstr(j, pat);
    if (!p) {
        return false;
    }
    p += strlen(pat);
    while (*p == ' ' || *p == ':') {
        p++;
    }
    char *end;
    long v = strtol(p, &end, 10);
    if (end == p) {
        return false;
    }
    *out = v;
    return true;
}

static bool json_str(const char *j, const char *key, char *out, size_t cap)
{
    char pat[24];
    snprintf(pat, sizeof pat, "\"%s\"", key);
    const char *p = strstr(j, pat);
    if (!p) {
        return false;
    }
    p += strlen(pat);
    while (*p == ' ' || *p == ':') {
        p++;
    }
    if (*p++ != '"') {
        return false;
    }
    size_t n = 0;
    while (*p && *p != '"' && n + 1 < cap) {
        out[n++] = *p++;
    }
    out[n] = 0;
    return *p == '"';
}

size_t tandem_app_status_json(char *out, size_t cap)
{
    if (mu == NULL) {
        return 0;
    }
    size_t n;
    LOCKED({
        char name[24];
        tandem_name(&pump.st, name);
        n = (size_t)snprintf(out, cap,
                             "{\"name\":\"%s\",\"serial\":\"%s\",\"pairingCode\":\"%s\",\"pairingState\":%u,"
                             "\"paired\":%s,\"connected\":%s,\"session\":%s,\"apiVersion\":\"%u.%u\","
                             "\"timeSinceReset\":%lu}",
                             name, pump.st.serial, pump.st.pairing_code, (unsigned)pump.st.pairing_state,
                             pump.st.paired ? "true" : "false", pump.connected ? "true" : "false",
                             pump.authenticated ? "true" : "false", (unsigned)pump.st.api_major,
                             (unsigned)pump.st.api_minor, (unsigned long)tandem_time_since_reset(&pump));
    });
    return n < cap ? n : 0;
}

/* {"command": "tandemPairingCode", "code": "123456"}, "tandemPairingState"
 * {state: 0 not discoverable | 1 discoverable | 2 showing its code | 3},
 * "tandemForget" (the phone's pairing), "tandemNew" (another pump). Returns
 * NULL, or what was wrong. */
const char *tandem_app_command(const char *body)
{
    if (mu == NULL) {
        return "the board is not a Tandem pump";
    }
    char cmd[32], code[16];
    long v;
    if (!json_str(body, "command", cmd, sizeof cmd)) {
        return "want {\"command\": ...}";
    }
    const char *err = NULL;
    if (strcmp(cmd, "tandemPairingCode") == 0) {
        if (!json_str(body, "code", code, sizeof code)) {
            return "code is six digits";
        }
        LOCKED({
            if (!tandem_set_pairing_code(&pump, code)) {
                err = "code is six digits";
            }
        });
    } else if (strcmp(cmd, "tandemPairingState") == 0) {
        if (!json_number(body, "state", &v) || v < TD_NOT_DISCOVERABLE || v > TD_PAIR_STEP2) {
            return "state is 0 (not discoverable), 1 (discoverable), 2 or 3 (pairing)";
        }
        LOCKED({
            tandem_set_pairing_state(&pump, (td_pairing_state_t)v);
            advertise();
        });
    } else if (strcmp(cmd, "tandemForget") == 0) {
        LOCKED(tandem_forget_pairing(&pump));
    } else if (strcmp(cmd, "tandemNew") == 0) {
        LOCKED({
            if (pump.connected) {
                ble_tandem_disconnect();
                tandem_on_disconnect(&pump);
            }
            static tandem_state_t st;
            tandem_state_fresh(&st, &io);
            tandem_init(&pump, &st, &io);
            store_save_tandem(NULL, &pump.st);
            advertise();
        });
        ESP_LOGI(TAG, "a new Tandem pump");
    } else {
        return "unknown Tandem command";
    }
    return err;
}
