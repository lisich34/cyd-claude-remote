#include "ui_setup.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "net.h"
#include "touch.h"
#include "wifi.h"

static const char *TAG = "setup";

#define C_BG     lv_color_hex(0x16161a)
#define C_ACCENT lv_color_hex(0xd97757)
#define C_DIM    lv_color_hex(0x8a8a93)
#define C_RED    lv_color_hex(0xe5534b)

static lv_obj_t *s_setup_scr;

#define LOCK()   if (!lvgl_port_lock(2000)) { ESP_LOGW(TAG, "lvgl lock timeout"); return; }
#define UNLOCK() lvgl_port_unlock()

void ui_setup_discard(lv_obj_t *scr)
{
    if (scr && scr == s_setup_scr) {
        lv_obj_delete_async(scr);
        s_setup_scr = NULL;
    }
}

static lv_obj_t *new_screen(const char *title)
{
    lv_obj_t *old = s_setup_scr;
    lv_obj_t *scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(scr, C_BG, 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    if (title) {
        lv_obj_t *t = lv_label_create(scr);
        lv_label_set_text(t, title);
        lv_obj_set_style_text_font(t, &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(t, C_ACCENT, 0);
        lv_obj_align(t, LV_ALIGN_TOP_LEFT, 6, 4);
    }
    lv_screen_load(scr);
    s_setup_scr = scr;
    if (old) {
        lv_obj_delete_async(old);
    }
    return scr;
}

static lv_obj_t *err_label(lv_obj_t *scr, const char *err, int y)
{
    lv_obj_t *l = lv_label_create(scr);
    lv_obj_set_width(l, 308);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_color(l, C_RED, 0);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_12, 0);
    lv_label_set_text(l, err ? err : "");
    lv_obj_align(l, LV_ALIGN_TOP_LEFT, 6, y);
    return l;
}

// =================================================================== calibration
static const int16_t CAL_PTS[3][2] = {{30, 30}, {290, 30}, {30, 210}};
static struct {
    ui_cal_done_cb done;
    int step;
    int32_t sx, sy;
    int n;
    int16_t raw[3][2];
    lv_obj_t *cross, *hint;
    lv_timer_t *timer;
    bool released;
} cal;

static void cal_place(void)
{
    lv_obj_align(cal.cross, LV_ALIGN_TOP_LEFT, CAL_PTS[cal.step][0] - 15, CAL_PTS[cal.step][1] - 15);
}

static void cal_timer_cb(lv_timer_t *t)
{
    int16_t x, y;
    bool down = touch_read_raw(&x, &y);
    if (!cal.released) {  // wait for the finger from the previous step to lift
        cal.released = !down;
        return;
    }
    if (down) {
        cal.sx += x;
        cal.sy += y;
        cal.n++;
        return;
    }
    if (cal.n < 4) {
        cal.n = 0, cal.sx = 0, cal.sy = 0;
        return;
    }
    cal.raw[cal.step][0] = cal.sx / cal.n;
    cal.raw[cal.step][1] = cal.sy / cal.n;
    ESP_LOGI(TAG, "cal point %d raw %d,%d", cal.step, cal.raw[cal.step][0], cal.raw[cal.step][1]);
    cal.n = 0, cal.sx = 0, cal.sy = 0;
    cal.released = false;
    if (++cal.step < 3) {
        cal_place();
        return;
    }
    touch_cal_t c = touch_compute_cal(cal.raw, CAL_PTS);
    int sx = abs(c.x_max - c.x_min), sy = abs(c.y_max - c.y_min);
    if (sx < 1500 || sx > 9000 || sy < 1500 || sy > 9000) {
        // taps landed in the wrong places (or the panel reads noise): start over
        ESP_LOGW(TAG, "calibration rejected: span %d x %d", sx, sy);
        lv_label_set_text(cal.hint, "That didn't look right - let's try again.\nTap the centre of each cross.");
        lv_obj_set_style_text_color(cal.hint, C_RED, 0);
        cal.step = 0;
        cal_place();
        return;
    }
    lv_timer_delete(cal.timer);
    cal.timer = NULL;
    cal.done(&c);
}

void ui_setup_calibrate(ui_cal_done_cb done)
{
    LOCK();
    if (cal.timer) {
        lv_timer_delete(cal.timer);  // calibration restarted while one was running
    }
    lv_obj_t *scr = new_screen(NULL);
    memset(&cal, 0, sizeof(cal));
    cal.done = done;
    cal.hint = lv_label_create(scr);
    lv_label_set_text(cal.hint, "Touch calibration\nTap the centre of each cross\n(a stylus or fingernail works best)");
    lv_obj_set_style_text_align(cal.hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(cal.hint);
    cal.cross = lv_label_create(scr);
    lv_label_set_text(cal.cross, LV_SYMBOL_PLUS);
    lv_obj_set_style_text_font(cal.cross, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(cal.cross, C_ACCENT, 0);
    lv_obj_set_size(cal.cross, 30, 30);
    lv_obj_set_style_text_align(cal.cross, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_pad_top(cal.cross, 4, 0);
    cal_place();
    cal.timer = lv_timer_create(cal_timer_cb, 25, NULL);
    UNLOCK();
}

// =================================================================== wifi
// Personal networks: password. Enterprise (eduroam, company WiFi): username -> password -> server domain.
enum { WF_USER, WF_PASS, WF_DOMAIN };
static struct {
    ui_wifi_done_cb done;
    lv_obj_t *list, *status, *ta;
    char ssid[33];
    char user[96];
    char pass[65];
    bool enterprise;
    int step;
    wifi_ap_t aps[16];
    int naps;
} wf;

static void wifi_build_list(const char *err);
static void wifi_show_step(void);

static void wifi_back_cb(lv_event_t *e)
{
    if (wf.enterprise && wf.step > WF_USER) {
        wf.step--;
        wifi_show_step();
    } else {
        wifi_build_list(NULL);
    }
}

static void wifi_next_cb(lv_event_t *e)
{
    const char *txt = lv_textarea_get_text(wf.ta);
    if (!wf.enterprise) {
        wf.done(wf.ssid, txt, "", "");
        return;
    }
    switch (wf.step) {
    case WF_USER:
        if (!txt[0]) return;
        strlcpy(wf.user, txt, sizeof(wf.user));
        wf.step = WF_PASS;
        wifi_show_step();
        break;
    case WF_PASS:
        strlcpy(wf.pass, txt, sizeof(wf.pass));
        wf.step = WF_DOMAIN;
        wifi_show_step();
        break;
    default: {
        char domain[64];
        strlcpy(domain, txt, sizeof(domain));
        wf.done(wf.ssid, wf.pass, wf.user, domain);
        break;
    }
    }
}

static void wifi_show_step(void)
{
    lv_obj_t *scr = new_screen(NULL);
    const char *title, *hint, *init = "";
    bool secret = false;
    int max = 64;
    if (!wf.enterprise) {
        title = "Password";
        hint = wf.ssid;
        secret = true;
    } else if (wf.step == WF_USER) {
        title = "Username (1/3)";
        hint = "e.g. name@school.edu or DOMAIN\\name";
        init = wf.user;
        max = 95;
    } else if (wf.step == WF_PASS) {
        title = "Password (2/3)";
        hint = wf.user;
        secret = true;
    } else {
        title = "Server domain (3/3, optional)";
        hint = "Checks the network's certificate, e.g. radius.school.edu. Empty = skip check.";
    }
    lv_obj_t *t = lv_label_create(scr);
    lv_label_set_text(t, title);
    lv_obj_set_style_text_color(t, C_ACCENT, 0);
    lv_obj_align(t, LV_ALIGN_TOP_LEFT, 6, 4);
    lv_obj_t *h = lv_label_create(scr);
    lv_label_set_text(h, hint);
    lv_obj_set_width(h, 236);
    lv_label_set_long_mode(h, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(h, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(h, C_DIM, 0);
    lv_obj_align(h, LV_ALIGN_TOP_LEFT, 6, 24);

    lv_obj_t *back = lv_button_create(scr);
    lv_obj_set_size(back, 64, 26);
    lv_obj_align(back, LV_ALIGN_TOP_RIGHT, -4, 4);
    lv_obj_t *bl = lv_label_create(back);
    lv_label_set_text(bl, LV_SYMBOL_LEFT " Back");
    lv_obj_set_style_text_font(bl, &lv_font_montserrat_12, 0);
    lv_obj_center(bl);
    lv_obj_add_event_cb(back, wifi_back_cb, LV_EVENT_CLICKED, NULL);

    wf.ta = lv_textarea_create(scr);
    lv_textarea_set_one_line(wf.ta, true);
    lv_textarea_set_max_length(wf.ta, max);
    lv_textarea_set_password_mode(wf.ta, secret);
    lv_textarea_set_text(wf.ta, init);
    lv_obj_set_size(wf.ta, 308, 38);
    lv_obj_align(wf.ta, LV_ALIGN_TOP_MID, 0, 42);
    lv_obj_t *kb = lv_keyboard_create(scr);
    lv_obj_set_size(kb, 320, 156);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_textarea(kb, wf.ta);
    lv_obj_add_event_cb(kb, wifi_next_cb, LV_EVENT_READY, NULL);
}

static void wifi_pick_cb(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    strlcpy(wf.ssid, wf.aps[i].ssid, sizeof(wf.ssid));
    wf.enterprise = wf.aps[i].enterprise;
    if (!wf.aps[i].secure) {
        wf.done(wf.ssid, "", "", "");
        return;
    }
    wf.step = WF_USER;
    wf.user[0] = wf.pass[0] = 0;
    if (wf.enterprise && !strcmp(wf.ssid, g_settings.ssid)) {
        strlcpy(wf.user, g_settings.eap_user, sizeof(wf.user));  // prefill when retrying
    }
    wifi_show_step();
}

static void wifi_fill_list(void)
{
    lv_obj_clean(wf.list);
    for (int i = 0; i < wf.naps; i++) {
        char label[56];
        snprintf(label, sizeof(label), "%s%s  (%d)", wf.aps[i].ssid, wf.aps[i].enterprise ? "  [login]" : "",
                 wf.aps[i].rssi);
        lv_obj_t *b = lv_list_add_button(wf.list, wf.aps[i].secure ? LV_SYMBOL_EYE_CLOSE : LV_SYMBOL_WIFI, label);
        lv_obj_add_event_cb(b, wifi_pick_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }
    lv_label_set_text(wf.status, wf.naps ? "Tap your network (2.4 GHz only)" : "No networks found. Tap Scan.");
}

static void scan_task(void *arg)
{
    lv_obj_t *scr = arg;
    int n = wifi_scan(wf.aps, 16);
    if (lvgl_port_lock(2000)) {
        if (s_setup_scr == scr) {  // screen still shown
            wf.naps = n;
            wifi_fill_list();
        }
        lvgl_port_unlock();
    }
    vTaskDelete(NULL);
}

static void wifi_scan_cb(lv_event_t *e)
{
    lv_label_set_text(wf.status, "Scanning...");
    xTaskCreate(scan_task, "scan", 4096, s_setup_scr, 3, NULL);
}

static void wifi_build_list(const char *err)
{
    lv_obj_t *scr = new_screen("WiFi setup");
    lv_obj_t *scan = lv_button_create(scr);
    lv_obj_set_size(scan, 70, 28);
    lv_obj_align(scan, LV_ALIGN_TOP_RIGHT, -4, 2);
    lv_obj_t *sl = lv_label_create(scan);
    lv_label_set_text(sl, LV_SYMBOL_REFRESH " Scan");
    lv_obj_set_style_text_font(sl, &lv_font_montserrat_12, 0);
    lv_obj_center(sl);
    lv_obj_add_event_cb(scan, wifi_scan_cb, LV_EVENT_CLICKED, NULL);

    wf.status = lv_label_create(scr);
    lv_obj_set_style_text_font(wf.status, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(wf.status, C_DIM, 0);
    lv_obj_align(wf.status, LV_ALIGN_TOP_LEFT, 6, 26);
    err_label(scr, err, 42);
    wf.list = lv_list_create(scr);
    lv_obj_set_size(wf.list, 312, err ? 160 : 190);
    lv_obj_align(wf.list, LV_ALIGN_BOTTOM_MID, 0, -4);
    lv_label_set_text(wf.status, "Scanning...");
    xTaskCreate(scan_task, "scan", 4096, scr, 3, NULL);
}

void ui_setup_wifi(const char *err, ui_wifi_done_cb done)
{
    LOCK();
    wf.done = done;
    wifi_build_list(err);
    UNLOCK();
}

// =================================================================== pairing
static struct {
    ui_pair_done_cb done;
    lv_obj_t *ta;
} pr;

static void pair_ok_cb(lv_event_t *e)
{
    const char *code = lv_textarea_get_text(pr.ta);
    if (strlen(code) == 6) {
        char c[8];
        strlcpy(c, code, sizeof(c));
        pr.done(c);
    }
}

static void pair_ip_cb(lv_event_t *e)
{
    ui_bridge_ip_dialog();
}

void ui_setup_pair(const char *err, ui_pair_done_cb done)
{
    LOCK();
    pr.done = done;
    lv_obj_t *scr = new_screen("Pair with bridge");
    lv_obj_t *ip = lv_button_create(scr);
    lv_obj_set_size(ip, 86, 26);
    lv_obj_align(ip, LV_ALIGN_TOP_RIGHT, -4, 2);
    lv_obj_t *il = lv_label_create(ip);
    lv_label_set_text(il, "Bridge IP...");
    lv_obj_set_style_text_font(il, &lv_font_montserrat_12, 0);
    lv_obj_center(il);
    lv_obj_add_event_cb(ip, pair_ip_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *h = lv_label_create(scr);
    char hint[160];
    snprintf(hint, sizeof(hint), "On the PC run: vibe-bridge run\nType the 6-digit code it prints.   [%s]",
             g_settings.dev_id);
    lv_label_set_text(h, hint);
    lv_obj_set_style_text_font(h, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(h, C_DIM, 0);
    lv_obj_align(h, LV_ALIGN_TOP_LEFT, 6, 28);
    if (err) {
        lv_obj_t *el = err_label(scr, err, 58);
        lv_obj_set_width(el, 150);
    }
    pr.ta = lv_textarea_create(scr);
    lv_textarea_set_one_line(pr.ta, true);
    lv_textarea_set_max_length(pr.ta, 6);
    lv_textarea_set_accepted_chars(pr.ta, "0123456789");
    lv_obj_set_style_text_font(pr.ta, &lv_font_montserrat_20, 0);
    lv_obj_set_size(pr.ta, 140, 42);
    lv_obj_align(pr.ta, LV_ALIGN_TOP_RIGHT, -6, 58);
    lv_obj_t *kb = lv_keyboard_create(scr);
    lv_keyboard_set_mode(kb, LV_KEYBOARD_MODE_NUMBER);
    lv_obj_set_size(kb, 320, 132);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_textarea(kb, pr.ta);
    lv_obj_add_event_cb(kb, pair_ok_cb, LV_EVENT_READY, NULL);
    UNLOCK();
}

// =================================================================== bridge address (overlay)
static lv_obj_t *s_ip_panel, *s_ip_ta;

static void ip_close(void)
{
    if (s_ip_panel) {
        lv_obj_delete_async(s_ip_panel);
        s_ip_panel = NULL;
    }
}

static void ip_save_cb(lv_event_t *e)
{
    const char *txt = lv_textarea_get_text(s_ip_ta);
    settings_save_bridge(txt, 0);
    ip_close();
    net_reconnect();
}

static void ip_auto_cb(lv_event_t *e)
{
    settings_save_bridge("", 0);
    ip_close();
    net_reconnect();
}

static void ip_cancel_cb(lv_event_t *e)
{
    ip_close();
}

static lv_obj_t *mini_btn(lv_obj_t *p, const char *txt, lv_event_cb_t cb, lv_align_t al, int x)
{
    lv_obj_t *b = lv_button_create(p);
    lv_obj_set_size(b, 70, 26);
    lv_obj_align(b, al, x, 0);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, txt);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_12, 0);
    lv_obj_center(l);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, NULL);
    return b;
}

void ui_bridge_ip_dialog(void)
{
    LOCK();
    ip_close();
    lv_obj_t *p = lv_obj_create(lv_layer_top());
    s_ip_panel = p;
    lv_obj_set_size(p, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(p, C_BG, 0);
    lv_obj_set_style_radius(p, 0, 0);
    lv_obj_set_style_border_width(p, 0, 0);
    lv_obj_set_style_pad_all(p, 4, 0);
    lv_obj_remove_flag(p, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *t = lv_label_create(p);
    lv_label_set_text(t, "Bridge IP (empty = auto/mDNS)");
    lv_obj_set_style_text_font(t, &lv_font_montserrat_12, 0);
    lv_obj_align(t, LV_ALIGN_TOP_LEFT, 2, 0);
    mini_btn(p, "Auto", ip_auto_cb, LV_ALIGN_TOP_RIGHT, -76);
    mini_btn(p, "Cancel", ip_cancel_cb, LV_ALIGN_TOP_RIGHT, 0);

    s_ip_ta = lv_textarea_create(p);
    lv_textarea_set_one_line(s_ip_ta, true);
    lv_textarea_set_max_length(s_ip_ta, 15);
    lv_textarea_set_accepted_chars(s_ip_ta, "0123456789.");
    lv_textarea_set_text(s_ip_ta, g_settings.bridge_host);
    lv_textarea_set_placeholder_text(s_ip_ta, "192.168.1.10");
    lv_obj_set_size(s_ip_ta, 312, 40);
    lv_obj_align(s_ip_ta, LV_ALIGN_TOP_MID, 0, 30);
    lv_obj_t *kb = lv_keyboard_create(p);
    lv_keyboard_set_mode(kb, LV_KEYBOARD_MODE_NUMBER);
    lv_obj_set_size(kb, 320, 150);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 4);
    lv_keyboard_set_textarea(kb, s_ip_ta);
    lv_obj_add_event_cb(kb, ip_save_cb, LV_EVENT_READY, NULL);
    lv_obj_add_event_cb(kb, ip_cancel_cb, LV_EVENT_CANCEL, NULL);
    UNLOCK();
}
