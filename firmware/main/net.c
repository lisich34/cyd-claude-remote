// Bridge discovery (mDNS), WebSocket link, pairing/auth handshake and message dispatch.
#include "net.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_websocket_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "lwip/ip4_addr.h"
#include "mdns.h"

#include "led.h"
#include "proto.h"
#include "settings.h"
#include "ui.h"
#include "ui_setup.h"
#include "wifi.h"

static const char *TAG = "net";

#define EV_WS_DONE    BIT0
#define EV_WS_AUTHED  BIT1
#define EV_PAIR_CODE  BIT2
#define EV_RECONNECT  BIT3

typedef enum { S_IDLE, S_HELLO, S_PAIR_WAIT, S_AUTH_WAIT, S_READY } link_state_t;

static EventGroupHandle_t s_ev;
static SemaphoreHandle_t s_tx_lock;
static esp_websocket_client_handle_t s_ws;
static volatile link_state_t s_state;
static channel_t s_ch;

static char s_nonce[33];
static char s_pair_code[8];
static const char *s_pair_err;
static uint8_t s_shared[32];
static char s_bridge_name[48] = "";
static char s_bridge_addr[80] = "";

#define RX_MAX 6144
static char *s_rx;
static size_t s_rx_len;
static char s_tx[RX_MAX];

// ------------------------------------------------------------------------- sending
static bool send_raw(const char *txt)
{
    if (!s_ws || !esp_websocket_client_is_connected(s_ws)) {
        return false;
    }
    return esp_websocket_client_send_text(s_ws, txt, strlen(txt), pdMS_TO_TICKS(2000)) >= 0;
}

static bool send_plain(cJSON *msg)
{
    char *s = cJSON_PrintUnformatted(msg);
    cJSON_Delete(msg);
    bool ok = s && send_raw(s);
    cJSON_free(s);
    return ok;
}

bool net_send(cJSON *msg)
{
    if (s_state != S_READY) {
        cJSON_Delete(msg);
        return false;
    }
    xSemaphoreTake(s_tx_lock, portMAX_DELAY);
    cJSON_AddNumberToObject(msg, "s", ++s_ch.tx_seq);
    char *body = cJSON_PrintUnformatted(msg);
    cJSON_Delete(msg);
    bool ok = false;
    if (body && channel_sign(&s_ch, body, s_tx, sizeof(s_tx)) > 0) {
        ok = send_raw(s_tx);
    }
    cJSON_free(body);
    xSemaphoreGive(s_tx_lock);
    return ok;
}

static cJSON *msg_new(const char *type)
{
    cJSON *m = cJSON_CreateObject();
    cJSON_AddStringToObject(m, "t", type);
    return m;
}

bool net_send_decide(const char *id, const char *d)
{
    cJSON *m = msg_new("decide");
    cJSON_AddStringToObject(m, "id", id);
    cJSON_AddStringToObject(m, "d", d);
    return net_send(m);
}

bool net_send_prompt(const char *txt)
{
    cJSON *m = msg_new("prompt");
    cJSON_AddStringToObject(m, "txt", txt);
    return net_send(m);
}

bool net_send_macro(const char *id)
{
    cJSON *m = msg_new("macro");
    cJSON_AddStringToObject(m, "id", id);
    return net_send(m);
}

bool net_send_simple(const char *type)
{
    return net_send(msg_new(type));
}

bool net_send_project(int i)
{
    cJSON *m = msg_new("project");
    cJSON_AddNumberToObject(m, "i", i);
    return net_send(m);
}

bool net_send_sess(const char *id)
{
    cJSON *m = msg_new("sess");
    cJSON_AddStringToObject(m, "id", id);
    return net_send(m);
}

bool net_is_online(void)
{
    return s_state == S_READY;
}

const char *net_bridge_name(void)
{
    return s_bridge_name;
}

const char *net_bridge_addr(void)
{
    return s_bridge_addr;
}

void net_reconnect(void)
{
    xEventGroupSetBits(s_ev, EV_RECONNECT | EV_WS_DONE);
}

void net_forget_pairing(void)
{
    settings_clear_token();
    s_pair_code[0] = 0;
    s_pair_err = NULL;
    net_reconnect();
}

static void on_pair_code(const char *code)
{
    strlcpy(s_pair_code, code, sizeof(s_pair_code));
    xEventGroupSetBits(s_ev, EV_PAIR_CODE);
}

// ------------------------------------------------------------------------- handshake
static void abort_link(const char *why)
{
    ESP_LOGW(TAG, "closing link: %s", why);
    s_state = S_IDLE;
    xEventGroupSetBits(s_ev, EV_WS_DONE);  // net task tears the client down
}

static void send_auth(void)
{
    char cnonce[33], msg[200];
    uint8_t mac[32], key[32];
    char mac_hex[65];
    random_hex(cnonce, 16);
    snprintf(msg, sizeof(msg), "auth|%s|%s|%s", s_nonce, cnonce, g_settings.dev_id);
    vr_hmac_sha256_str(g_settings.token, 32, msg, mac);
    to_hex(mac, 32, mac_hex);
    snprintf(msg, sizeof(msg), "sess|%s|%s", s_nonce, cnonce);
    vr_hmac_sha256_str(g_settings.token, 32, msg, key);
    memset(&s_ch, 0, sizeof(s_ch));
    memcpy(s_ch.key, key, 32);

    cJSON *m = msg_new("auth");
    cJSON_AddStringToObject(m, "dev", g_settings.dev_id);
    cJSON_AddStringToObject(m, "cnonce", cnonce);
    cJSON_AddStringToObject(m, "mac", mac_hex);
    s_state = S_AUTH_WAIT;
    send_plain(m);
}

static void on_hello(cJSON *j)
{
    const char *nonce = cJSON_GetStringValue(cJSON_GetObjectItem(j, "nonce"));
    const char *pub_hex = cJSON_GetStringValue(cJSON_GetObjectItem(j, "pub"));
    const char *bname = cJSON_GetStringValue(cJSON_GetObjectItem(j, "bridge"));
    if (!nonce || strlen(nonce) != 32) {
        abort_link("bad hello");
        return;
    }
    strlcpy(s_nonce, nonce, sizeof(s_nonce));
    strlcpy(s_bridge_name, bname ? bname : "?", sizeof(s_bridge_name));

    if (g_settings.has_token) {
        send_auth();
        return;
    }
    uint8_t peer[32], mine[32];
    if (!pub_hex || !from_hex(pub_hex, peer, 32)) {
        s_pair_err = "Bridge is not in pairing mode.\nRun: vibe-bridge run --pair";
        s_pair_code[0] = 0;
        abort_link("bridge not pairing");
        return;
    }
    if (!s_pair_code[0] || !x25519_pair(peer, mine, s_shared)) {
        abort_link("pairing setup failed");
        return;
    }
    char msg[64], mine_hex[65], proof_hex[65];
    uint8_t proof[32];
    snprintf(msg, sizeof(msg), "pair|%s|%s", s_pair_code, g_settings.dev_id);
    vr_hmac_sha256_str(s_shared, 32, msg, proof);
    to_hex(mine, 32, mine_hex);
    to_hex(proof, 32, proof_hex);
    cJSON *m = msg_new("pair");
    cJSON_AddStringToObject(m, "dev", g_settings.dev_id);
    cJSON_AddStringToObject(m, "pub", mine_hex);
    cJSON_AddStringToObject(m, "proof", proof_hex);
    s_state = S_PAIR_WAIT;
    send_plain(m);
}

static void on_paired(void)
{
    char msg[32];
    uint8_t token[32];
    snprintf(msg, sizeof(msg), "token|%s", s_pair_code);
    vr_hmac_sha256_str(s_shared, 32, msg, token);
    memset(s_shared, 0, sizeof(s_shared));
    settings_save_token(token);
    s_pair_code[0] = 0;
    ESP_LOGI(TAG, "paired with %s", s_bridge_name);
    beep_done();
    send_auth();
}

static void on_auth_fail(cJSON *j)
{
    const char *why = cJSON_GetStringValue(cJSON_GetObjectItem(j, "why"));
    ESP_LOGW(TAG, "auth_fail: %s", why ? why : "?");
    if (s_state == S_PAIR_WAIT) {
        s_pair_err = (why && !strcmp(why, "bad_code")) ? "Wrong code, try again." : "Pairing was refused.";
        s_pair_code[0] = 0;
    } else if (why && (!strcmp(why, "unknown_device") || !strcmp(why, "bad_mac"))) {
        settings_clear_token();
        s_pair_err = "The bridge does not know this device.\nRun: vibe-bridge run --pair";
    }
    abort_link("auth failed");
}

// ------------------------------------------------------------------------- dispatch
static const char *jstr(cJSON *j, const char *k)
{
    const char *s = cJSON_GetStringValue(cJSON_GetObjectItem(j, k));
    return s ? s : "";
}

static int jint(cJSON *j, const char *k)
{
    cJSON *v = cJSON_GetObjectItem(j, k);
    return cJSON_IsNumber(v) ? v->valueint : 0;
}

static void dispatch(cJSON *j)
{
    const char *t = jstr(j, "t");
    if (!strcmp(t, "state")) {
        ui_on_state(jstr(j, "st"), jstr(j, "txt"), jstr(j, "src"), jstr(j, "proj"));
    } else if (!strcmp(t, "log")) {
        ui_on_log(jstr(j, "k"), jstr(j, "txt"));
    } else if (!strcmp(t, "ask")) {
        ui_on_ask(jstr(j, "id"), jstr(j, "tool"), jstr(j, "sum"), jstr(j, "det"), jstr(j, "src"), jstr(j, "proj"));
    } else if (!strcmp(t, "ask_end")) {
        ui_on_ask_end(jstr(j, "id"));
    } else if (!strcmp(t, "stats")) {
        cJSON *c = cJSON_GetObjectItem(j, "cost");
        ui_on_stats(jint(j, "files"), jint(j, "add"), jint(j, "del"), cJSON_IsNumber(c) ? c->valuedouble : -1,
                    jint(j, "secs"));
    } else if (!strcmp(t, "conf")) {
        ui_on_conf(j);
    } else if (!strcmp(t, "sessions")) {
        ui_on_sessions(cJSON_GetObjectItem(j, "items"));
    }
}

static void on_text(char *txt, size_t len)
{
    if (s_state == S_READY || (s_state == S_AUTH_WAIT && txt[0] != '{')) {
        const char *body = channel_verify(&s_ch, txt, len);
        if (!body) {
            abort_link("bad frame signature");
            return;
        }
        cJSON *j = cJSON_Parse(body);
        cJSON *s = j ? cJSON_GetObjectItem(j, "s") : NULL;
        if (!cJSON_IsNumber(s) || (uint32_t)s->valuedouble <= s_ch.rx_seq) {
            cJSON_Delete(j);
            abort_link("replayed frame");
            return;
        }
        s_ch.rx_seq = (uint32_t)s->valuedouble;
        if (s_state == S_AUTH_WAIT) {
            if (strcmp(jstr(j, "t"), "auth_ok") != 0) {
                cJSON_Delete(j);
                abort_link("expected auth_ok");
                return;
            }
            s_state = S_READY;
            s_pair_err = NULL;
            xEventGroupSetBits(s_ev, EV_WS_AUTHED);
            ESP_LOGI(TAG, "online with %s", s_bridge_name);
            ui_set_conn(CONN_ONLINE, s_bridge_name);
        } else {
            dispatch(j);
        }
        cJSON_Delete(j);
        return;
    }

    cJSON *j = cJSON_Parse(txt);
    if (!j) {
        abort_link("bad json");
        return;
    }
    const char *t = jstr(j, "t");
    if (!strcmp(t, "auth_fail")) {
        on_auth_fail(j);
    } else if (s_state == S_HELLO && !strcmp(t, "hello")) {
        on_hello(j);
    } else if (s_state == S_PAIR_WAIT && !strcmp(t, "paired")) {
        on_paired();
    } else {
        abort_link("unexpected message");
    }
    cJSON_Delete(j);
}

static void ws_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    esp_websocket_event_data_t *d = data;
    switch (id) {
    case WEBSOCKET_EVENT_CONNECTED:
        ESP_LOGI(TAG, "ws connected");
        s_state = S_HELLO;
        s_rx_len = 0;
        break;
    case WEBSOCKET_EVENT_DATA:
        if (d->op_code != 0x1 && d->op_code != 0x0) {
            break;  // ping/pong/close/binary
        }
        if (d->payload_len >= RX_MAX - 1) {
            abort_link("message too large");
            break;
        }
        if (d->payload_offset == 0) {
            s_rx_len = 0;
        }
        memcpy(s_rx + d->payload_offset, d->data_ptr, d->data_len);
        s_rx_len = d->payload_offset + d->data_len;
        if (s_rx_len >= (size_t)d->payload_len) {
            s_rx[s_rx_len] = 0;
            on_text(s_rx, s_rx_len);
            s_rx_len = 0;
        }
        break;
    case WEBSOCKET_EVENT_DISCONNECTED:
    case WEBSOCKET_EVENT_CLOSED:
    case WEBSOCKET_EVENT_ERROR:
        ESP_LOGI(TAG, "ws event %d", (int)id);
        s_state = S_IDLE;
        xEventGroupSetBits(s_ev, EV_WS_DONE);
        break;
    default:
        break;
    }
}

// ------------------------------------------------------------------------- discovery + main loop
static bool resolve_bridge(char *host, size_t host_len, int *port)
{
    if (g_settings.bridge_host[0]) {
        strlcpy(host, g_settings.bridge_host, host_len);
        *port = g_settings.bridge_port;
        return true;
    }
    mdns_result_t *res = NULL;
    if (mdns_query_ptr("_vibebridge", "_tcp", 3000, 4, &res) != ESP_OK || !res) {
        return false;
    }
    bool found = false;
    for (mdns_result_t *r = res; r && !found; r = r->next) {
        for (mdns_ip_addr_t *a = r->addr; a; a = a->next) {
            if (a->addr.type == ESP_IPADDR_TYPE_V4) {
                snprintf(host, host_len, IPSTR, IP2STR(&a->addr.u_addr.ip4));
                *port = r->port;
                found = true;
                break;
            }
        }
    }
    mdns_query_results_free(res);
    return found;
}

static void net_task(void *arg)
{
    int backoff_ms = 1000;
    char host[64];
    int port = 0;
    for (;;) {
        xEventGroupClearBits(s_ev, EV_WS_DONE | EV_WS_AUTHED | EV_RECONNECT);
        if (!wifi_wait_connected(5000)) {
            ui_set_conn(CONN_NO_WIFI, "No WiFi");
            continue;
        }
        if (!g_settings.has_token && !s_pair_code[0]) {
            xEventGroupClearBits(s_ev, EV_PAIR_CODE);
            ui_setup_pair(s_pair_err, on_pair_code);
            xEventGroupWaitBits(s_ev, EV_PAIR_CODE, pdTRUE, pdTRUE, portMAX_DELAY);
            ui_show_main();
        }
        ui_set_conn(CONN_SEARCHING, g_settings.bridge_host[0] ? g_settings.bridge_host : "Searching (mDNS)...");
        if (!resolve_bridge(host, sizeof(host), &port)) {
            ui_set_conn(CONN_ERROR, "Bridge not found");
            xEventGroupWaitBits(s_ev, EV_RECONNECT, pdTRUE, pdFALSE, pdMS_TO_TICKS(4000));
            continue;
        }
        snprintf(s_bridge_addr, sizeof(s_bridge_addr), "%s:%d", host, port);
        ui_set_conn(CONN_CONNECTING, s_bridge_addr);

        char uri[96];
        snprintf(uri, sizeof(uri), "ws://%s:%d/ws", host, port);
        esp_websocket_client_config_t cfg = {
            .uri = uri,
            .disable_auto_reconnect = true,
            .buffer_size = 2048,
            .task_stack = 6144,
            .network_timeout_ms = 8000,
            .ping_interval_sec = 10,
            .pingpong_timeout_sec = 30,
        };
        s_state = S_IDLE;
        s_ws = esp_websocket_client_init(&cfg);
        esp_websocket_register_events(s_ws, WEBSOCKET_EVENT_ANY, ws_event, NULL);
        esp_websocket_client_start(s_ws);

        EventBits_t b = xEventGroupWaitBits(s_ev, EV_WS_DONE | EV_WS_AUTHED, pdFALSE, pdFALSE, pdMS_TO_TICKS(20000));
        if (b & EV_WS_AUTHED) {
            backoff_ms = 1000;
            led_set(LED_OFF);
            xEventGroupWaitBits(s_ev, EV_WS_DONE, pdFALSE, pdTRUE, portMAX_DELAY);
        }
        xSemaphoreTake(s_tx_lock, portMAX_DELAY);
        s_state = S_IDLE;
        esp_websocket_client_destroy(s_ws);
        s_ws = NULL;
        xSemaphoreGive(s_tx_lock);
        ui_clear_asks();
        ui_set_conn(CONN_ERROR, s_pair_err ? "Pairing needed" : "Disconnected");
        if (!(xEventGroupGetBits(s_ev) & EV_RECONNECT)) {
            vTaskDelay(pdMS_TO_TICKS(backoff_ms));
            backoff_ms = backoff_ms * 2 > 15000 ? 15000 : backoff_ms * 2;
        }
    }
}

void net_start(void)
{
    s_ev = xEventGroupCreate();
    s_tx_lock = xSemaphoreCreateMutex();
    s_rx = malloc(RX_MAX);
    ESP_ERROR_CHECK(mdns_init());
    mdns_hostname_set(g_settings.dev_id);
    xTaskCreate(net_task, "net", 6144, NULL, 5, NULL);
}
