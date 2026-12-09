#include "ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "display.h"
#include "esp_log.h"
#include "esp_lvgl_port.h"
#include "led.h"
#include "net.h"
#include "settings.h"
#include "ui_setup.h"
#include "wifi.h"

static const char *TAG = "ui";

#define C_BG      lv_color_hex(0x16161a)
#define C_PANEL   lv_color_hex(0x242429)
#define C_ACCENT  lv_color_hex(0xd97757)
#define C_TEXT    lv_color_hex(0xe8e6e3)
#define C_DIM     lv_color_hex(0x8a8a93)
#define C_GREEN   lv_color_hex(0x4cc38a)
#define C_RED     lv_color_hex(0xe5534b)
#define C_BLUE    lv_color_hex(0x6cb6ff)
#define C_YELLOW  lv_color_hex(0xe3b341)

#define FEED_MAX  50
#define ASK_MAX   8

static lv_obj_t *s_main;
static lv_obj_t *s_dot, *s_state_lbl, *s_proj_lbl, *s_conn_lbl;
static lv_obj_t *s_tabs;
static lv_obj_t *s_feed, *s_stats_lbl;
static lv_obj_t *s_macro_box;
static lv_obj_t *s_prompt_ta;
static lv_obj_t *s_proj_dd, *s_sess_list, *s_info_lbl;

static char s_macro_ids[12][16];
static char s_sess_ids[16][40];
static char s_cur_src[8];
static bool s_working;

typedef struct {
    char  id[12];
    char  tool[28];
    char *sum;
    char *det;
    char  src[8];
    char  proj[28];
} ask_t;
static ask_t s_asks[ASK_MAX];
static int s_nasks;
static lv_obj_t *s_ask_panel, *s_ask_title, *s_ask_meta, *s_ask_det, *s_ask_btns[3];
static lv_timer_t *s_arm_timer;

#define LOCK()   if (!lvgl_port_lock(1000)) { ESP_LOGW(TAG, "lvgl lock timeout"); return; }
#define UNLOCK() lvgl_port_unlock()

// ------------------------------------------------------------------ helpers
static lv_obj_t *mk_btn(lv_obj_t *parent, const char *txt, lv_color_t bg, lv_event_cb_t cb, void *ud)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_style_bg_color(b, bg, 0);
    lv_obj_set_style_radius(b, 6, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, txt);
    lv_obj_center(l);
    if (cb) {
        lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
    }
    return b;
}

static lv_obj_t *flat_col(lv_obj_t *parent)
{
    lv_obj_t *c = lv_obj_create(parent);
    lv_obj_set_style_bg_opa(c, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(c, 0, 0);
    lv_obj_set_style_pad_all(c, 2, 0);
    lv_obj_set_style_pad_row(c, 3, 0);
    lv_obj_set_flex_flow(c, LV_FLEX_FLOW_COLUMN);
    return c;
}

static void toast(const char *txt)
{
    lv_obj_t *t = lv_label_create(lv_layer_top());
    lv_label_set_text(t, txt);
    lv_obj_set_style_bg_color(t, C_PANEL, 0);
    lv_obj_set_style_bg_opa(t, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(t, 6, 0);
    lv_obj_set_style_radius(t, 6, 0);
    lv_obj_align(t, LV_ALIGN_BOTTOM_MID, 0, -8);
    lv_obj_delete_delayed(t, 1800);
}

static void need_online(bool ok)
{
    if (!ok) {
        toast("Not connected to the bridge");
    }
}

// ------------------------------------------------------------------ status bar
static void set_dot(lv_color_t c)
{
    lv_obj_set_style_bg_color(s_dot, c, 0);
}

void ui_set_conn(conn_state_t st, const char *txt)
{
    LOCK();
    static const uint32_t colors[] = {0xe5534b, 0xe3b341, 0xe3b341, 0x4cc38a, 0xe5534b};
    lv_obj_set_style_text_color(s_conn_lbl, lv_color_hex(colors[st]), 0);
    if (st != CONN_ONLINE) {
        lv_label_set_text(s_state_lbl, txt);
        set_dot(C_DIM);
    } else {
        lv_label_set_text(s_state_lbl, "Connected");
        set_dot(C_GREEN);
    }
    char info[160];
    snprintf(info, sizeof(info), "Device: %s\nIP: %s\nBridge: %s %s", g_settings.dev_id, wifi_ip_str(),
             net_bridge_name()[0] ? net_bridge_name() : "-", net_bridge_addr());
    lv_label_set_text(s_info_lbl, info);
    UNLOCK();
}

void ui_on_state(const char *st, const char *txt, const char *src, const char *proj)
{
    LOCK();
    lv_label_set_text(s_state_lbl, txt);
    lv_label_set_text(s_proj_lbl, proj);
    strlcpy(s_cur_src, src, sizeof(s_cur_src));
    bool was_working = s_working;
    s_working = !strcmp(st, "work") || !strcmp(st, "wait");
    if (!strcmp(st, "work")) {
        set_dot(C_BLUE);
        if (!s_nasks) led_set(LED_BLUE);
    } else if (!strcmp(st, "wait")) {
        set_dot(C_YELLOW);
        if (!s_nasks) {
            led_set(LED_YELLOW);
            if (!strcmp(txt, "Waiting for you")) beep_attention();
        }
    } else if (!strcmp(st, "done")) {
        set_dot(C_GREEN);
        if (!s_nasks) led_set(LED_GREEN);
        if (was_working) beep_done();
    } else if (!strcmp(st, "err")) {
        set_dot(C_RED);
        if (!s_nasks) led_set(LED_RED);
    } else {
        set_dot(C_GREEN);
        if (!s_nasks) led_set(LED_OFF);
    }
    UNLOCK();
}

// ------------------------------------------------------------------ feed
void ui_on_log(const char *kind, const char *txt)
{
    LOCK();
    if (lv_obj_get_child_count(s_feed) >= FEED_MAX) {
        lv_obj_delete(lv_obj_get_child(s_feed, 0));
    }
    bool at_bottom = lv_obj_get_scroll_bottom(s_feed) < 20;
    lv_obj_t *l = lv_label_create(s_feed);
    lv_obj_set_width(l, lv_pct(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_12, 0);
    lv_color_t c = C_TEXT;
    if (!strcmp(kind, "tool")) c = C_BLUE;
    else if (!strcmp(kind, "user")) c = C_ACCENT;
    else if (!strcmp(kind, "ok")) c = C_GREEN;
    else if (!strcmp(kind, "err")) c = C_RED;
    else if (!strcmp(kind, "info")) c = C_DIM;
    lv_obj_set_style_text_color(l, c, 0);
    lv_label_set_text(l, txt);
    if (at_bottom) {
        lv_obj_update_layout(s_feed);
        lv_obj_scroll_to_y(s_feed, LV_COORD_MAX, LV_ANIM_OFF);
    }
    UNLOCK();
}

void ui_on_stats(int files, int add, int del, double cost, int secs)
{
    LOCK();
    char buf[96];
    int n = snprintf(buf, sizeof(buf), "+%d -%d in %d file%s", add, del, files, files == 1 ? "" : "s");
    if (cost >= 0.0005) n += snprintf(buf + n, sizeof(buf) - n, "   $%.3f", cost);
    if (secs > 0) snprintf(buf + n, sizeof(buf) - n, "   %dm%02ds", secs / 60, secs % 60);
    lv_label_set_text(s_stats_lbl, buf);
    UNLOCK();
}

// ------------------------------------------------------------------ approvals
static void ask_show_current(void);

static void arm_cb(lv_timer_t *t)
{
    for (int i = 0; i < 3; i++) {
        lv_obj_remove_state(s_ask_btns[i], LV_STATE_DISABLED);
    }
    s_arm_timer = NULL;
}

static void ask_free(int i)
{
    free(s_asks[i].sum);
    free(s_asks[i].det);
    memmove(&s_asks[i], &s_asks[i + 1], (s_nasks - i - 1) * sizeof(ask_t));
    s_nasks--;
}

static void ask_decide_cb(lv_event_t *e)
{
    const char *d = lv_event_get_user_data(e);
    if (!s_nasks) {
        return;
    }
    if (!net_send_decide(s_asks[0].id, d)) {
        need_online(false);
        return;
    }
    ask_free(0);  // bridge will also send ask_end; removing now keeps the UI snappy
    ask_show_current();
}

static void ask_show_current(void)
{
    if (!s_nasks) {
        lv_obj_add_flag(s_ask_panel, LV_OBJ_FLAG_HIDDEN);
        led_set(s_working ? LED_BLUE : LED_OFF);
        return;
    }
    ask_t *a = &s_asks[0];
    char buf[96];
    snprintf(buf, sizeof(buf), LV_SYMBOL_WARNING " %s", a->tool);
    lv_label_set_text(s_ask_title, buf);
    snprintf(buf, sizeof(buf), "%s  [%s]%s", a->proj, !strcmp(a->src, "sdk") ? "remote" : "terminal",
             s_nasks > 1 ? "  +more" : "");
    lv_label_set_text(s_ask_meta, buf);
    lv_label_set_text(lv_obj_get_child(s_ask_det, 0), a->det[0] ? a->det : a->sum);
    lv_obj_scroll_to_y(s_ask_det, 0, LV_ANIM_OFF);
    // "PC" (answer in the terminal) only makes sense for terminal sessions
    if (!strcmp(a->src, "term")) lv_obj_remove_flag(s_ask_btns[1], LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s_ask_btns[1], LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(s_ask_panel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_ask_panel);
    // Disarm the buttons briefly so a tap meant for the screen below can't approve by accident
    for (int i = 0; i < 3; i++) {
        lv_obj_add_state(s_ask_btns[i], LV_STATE_DISABLED);
    }
    if (s_arm_timer) lv_timer_delete(s_arm_timer);
    s_arm_timer = lv_timer_create(arm_cb, 800, NULL);
    lv_timer_set_repeat_count(s_arm_timer, 1);
    led_blink(LED_YELLOW, 600);
    display_backlight(90);
}

void ui_on_ask(const char *id, const char *tool, const char *sum, const char *det, const char *src, const char *proj)
{
    LOCK();
    for (int i = 0; i < s_nasks; i++) {
        if (!strcmp(s_asks[i].id, id)) {
            UNLOCK();
            return;
        }
    }
    if (s_nasks < ASK_MAX) {
        ask_t *a = &s_asks[s_nasks++];
        strlcpy(a->id, id, sizeof(a->id));
        strlcpy(a->tool, tool, sizeof(a->tool));
        strlcpy(a->src, src, sizeof(a->src));
        strlcpy(a->proj, proj, sizeof(a->proj));
        a->sum = strdup(sum);
        a->det = strdup(det);
        if (s_nasks == 1) {
            ask_show_current();
        } else {
            ask_show_current();  // refresh "+more"
        }
        beep_attention();
    }
    UNLOCK();
}

void ui_on_ask_end(const char *id)
{
    LOCK();
    for (int i = 0; i < s_nasks; i++) {
        if (!strcmp(s_asks[i].id, id)) {
            bool was_current = i == 0;
            ask_free(i);
            if (was_current) ask_show_current();
            break;
        }
    }
    UNLOCK();
}

void ui_clear_asks(void)
{
    LOCK();
    while (s_nasks) ask_free(0);
    ask_show_current();
    UNLOCK();
}

static void build_ask_panel(void)
{
    lv_obj_t *p = lv_obj_create(lv_layer_top());
    s_ask_panel = p;
    lv_obj_set_size(p, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(p, C_BG, 0);
    lv_obj_set_style_border_color(p, C_YELLOW, 0);
    lv_obj_set_style_border_width(p, 3, 0);
    lv_obj_set_style_radius(p, 0, 0);
    lv_obj_set_style_pad_all(p, 6, 0);
    lv_obj_remove_flag(p, LV_OBJ_FLAG_SCROLLABLE);

    s_ask_title = lv_label_create(p);
    lv_obj_set_style_text_font(s_ask_title, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_ask_title, C_YELLOW, 0);
    lv_obj_align(s_ask_title, LV_ALIGN_TOP_LEFT, 0, 0);

    s_ask_meta = lv_label_create(p);
    lv_obj_set_style_text_color(s_ask_meta, C_DIM, 0);
    lv_obj_set_style_text_font(s_ask_meta, &lv_font_montserrat_12, 0);
    lv_obj_align(s_ask_meta, LV_ALIGN_TOP_RIGHT, 0, 4);

    s_ask_det = lv_obj_create(p);
    lv_obj_set_size(s_ask_det, LV_PCT(100), 130);
    lv_obj_align(s_ask_det, LV_ALIGN_TOP_MID, 0, 28);
    lv_obj_set_style_bg_color(s_ask_det, C_PANEL, 0);
    lv_obj_set_style_border_width(s_ask_det, 0, 0);
    lv_obj_set_style_pad_all(s_ask_det, 6, 0);
    lv_obj_t *dl = lv_label_create(s_ask_det);
    lv_obj_set_width(dl, LV_PCT(100));
    lv_label_set_long_mode(dl, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(dl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(dl, C_TEXT, 0);

    lv_obj_t *row = lv_obj_create(p);
    lv_obj_set_size(row, LV_PCT(100), 50);
    lv_obj_align(row, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    s_ask_btns[0] = mk_btn(row, LV_SYMBOL_CLOSE " Deny", C_RED, ask_decide_cb, "deny");
    s_ask_btns[1] = mk_btn(row, "PC", C_PANEL, ask_decide_cb, "pc");
    s_ask_btns[2] = mk_btn(row, LV_SYMBOL_OK " Allow", C_GREEN, ask_decide_cb, "allow");
    lv_obj_set_size(s_ask_btns[0], 110, 46);
    lv_obj_set_size(s_ask_btns[1], 60, 46);
    lv_obj_set_size(s_ask_btns[2], 110, 46);
    lv_obj_add_flag(p, LV_OBJ_FLAG_HIDDEN);
}

// ------------------------------------------------------------------ macros / prompt
static void macro_cb(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    bool ok = net_send_macro(s_macro_ids[i]);
    need_online(ok);
    if (ok) lv_tabview_set_active(s_tabs, 0, LV_ANIM_OFF);
}

static void stop_cb(lv_event_t *e)
{
    need_online(net_send_simple("stop"));
}

static void send_prompt_cb(lv_event_t *e)
{
    const char *txt = lv_textarea_get_text(s_prompt_ta);
    if (!txt[0]) return;
    bool ok = net_send_prompt(txt);
    need_online(ok);
    if (ok) {
        lv_textarea_set_text(s_prompt_ta, "");
        lv_tabview_set_active(s_tabs, 0, LV_ANIM_OFF);
    }
}

void ui_on_conf(cJSON *conf)
{
    LOCK();
    lv_obj_clean(s_macro_box);
    cJSON *macros = cJSON_GetObjectItem(conf, "macros");
    int i = 0;
    cJSON *m;
    cJSON_ArrayForEach(m, macros) {
        if (i >= 12) break;
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(m, "id"));
        const char *l = cJSON_GetStringValue(cJSON_GetObjectItem(m, "l"));
        if (!id || !l) continue;
        strlcpy(s_macro_ids[i], id, sizeof(s_macro_ids[i]));
        lv_obj_t *b = mk_btn(s_macro_box, l, C_PANEL, macro_cb, (void *)(intptr_t)i);
        lv_obj_set_size(b, 146, 40);
        lv_obj_set_style_text_font(lv_obj_get_child(b, 0), &lv_font_montserrat_12, 0);
        i++;
    }
    lv_obj_t *sb = mk_btn(s_macro_box, LV_SYMBOL_STOP " Stop", C_RED, stop_cb, NULL);
    lv_obj_set_size(sb, 146, 40);

    cJSON *projects = cJSON_GetObjectItem(conf, "projects");
    char opts[512] = "";
    size_t n = 0;
    cJSON *p;
    cJSON_ArrayForEach(p, projects) {
        const char *name = cJSON_GetStringValue(p);
        if (name && n + strlen(name) + 2 < sizeof(opts)) {
            n += snprintf(opts + n, sizeof(opts) - n, "%s%s", n ? "\n" : "", name);
        }
    }
    lv_dropdown_set_options(s_proj_dd, n ? opts : "(none)");
    cJSON *pi = cJSON_GetObjectItem(conf, "proj");
    if (cJSON_IsNumber(pi)) lv_dropdown_set_selected(s_proj_dd, pi->valueint);
    UNLOCK();
}

// ------------------------------------------------------------------ sessions / settings tab
static void proj_cb(lv_event_t *e)
{
    need_online(net_send_project(lv_dropdown_get_selected(s_proj_dd)));
}

static void sess_pick_cb(lv_event_t *e)
{
    const char *id = lv_event_get_user_data(e);
    bool ok = net_send_sess(id);
    need_online(ok);
    if (ok) {
        toast(!strcmp(id, "new") ? "New session" : !strcmp(id, "last") ? "Continuing last session" : "Session resumed");
    }
}

static void sess_list_cb(lv_event_t *e)
{
    need_online(net_send_simple("sess_list"));
}

void ui_on_sessions(cJSON *items)
{
    LOCK();
    lv_obj_clean(s_sess_list);
    int i = 0;
    cJSON *it;
    cJSON_ArrayForEach(it, items) {
        if (i >= 16) break;
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(it, "id"));
        const char *title = cJSON_GetStringValue(cJSON_GetObjectItem(it, "title"));
        const char *ago = cJSON_GetStringValue(cJSON_GetObjectItem(it, "ago"));
        if (!id) continue;
        strlcpy(s_sess_ids[i], id, sizeof(s_sess_ids[i]));
        char label[80];
        snprintf(label, sizeof(label), "%s  " "%s", ago ? ago : "", title ? title : id);
        lv_obj_t *b = lv_list_add_button(s_sess_list, NULL, label);
        lv_obj_add_event_cb(b, sess_pick_cb, LV_EVENT_CLICKED, s_sess_ids[i]);
        i++;
    }
    if (!i) lv_list_add_text(s_sess_list, "No sessions yet");
    UNLOCK();
}

static void confirm_repair_cb(lv_event_t *e)
{
    lv_obj_t *mbox = lv_event_get_user_data(e);
    lv_msgbox_close(mbox);
    net_forget_pairing();
}

static void repair_cb(lv_event_t *e)
{
    lv_obj_t *mb = lv_msgbox_create(NULL);
    lv_msgbox_add_title(mb, "Forget pairing?");
    lv_msgbox_add_text(mb, "You will need a new code from the bridge.");
    lv_obj_t *yes = lv_msgbox_add_footer_button(mb, "Forget");
    lv_obj_add_event_cb(yes, confirm_repair_cb, LV_EVENT_CLICKED, mb);
    lv_msgbox_add_close_button(mb);
}

static void bridge_ip_cb(lv_event_t *e) { ui_bridge_ip_dialog(); }
static void wifi_cb(lv_event_t *e) { app_request_wifi_setup(); }
static void cal_cb(lv_event_t *e) { app_request_calibration(); }
static void rot_cb(lv_event_t *e) { app_toggle_rotation(); }

static lv_obj_t *section(lv_obj_t *parent, const char *title)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, title);
    lv_obj_set_style_text_color(l, C_ACCENT, 0);
    return l;
}

static lv_obj_t *btn_row(lv_obj_t *parent)
{
    lv_obj_t *r = lv_obj_create(parent);
    lv_obj_set_size(r, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(r, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(r, 0, 0);
    lv_obj_set_style_pad_all(r, 0, 0);
    lv_obj_set_style_pad_gap(r, 4, 0);
    lv_obj_set_flex_flow(r, LV_FLEX_FLOW_ROW_WRAP);
    return r;
}

static void small(lv_obj_t *b, int w)
{
    lv_obj_set_size(b, w, 32);
    lv_obj_set_style_text_font(lv_obj_get_child(b, 0), &lv_font_montserrat_12, 0);
}

static void build_more_tab(lv_obj_t *tab)
{
    lv_obj_t *col = flat_col(tab);
    lv_obj_set_size(col, LV_PCT(100), LV_PCT(100));

    section(col, "Project");
    s_proj_dd = lv_dropdown_create(col);
    lv_obj_set_width(s_proj_dd, LV_PCT(100));
    lv_dropdown_set_options(s_proj_dd, "(waiting for bridge)");
    lv_obj_add_event_cb(s_proj_dd, proj_cb, LV_EVENT_VALUE_CHANGED, NULL);

    section(col, "Session");
    lv_obj_t *r = btn_row(col);
    small(mk_btn(r, "New", C_PANEL, sess_pick_cb, "new"), 92);
    small(mk_btn(r, "Continue last", C_PANEL, sess_pick_cb, "last"), 110);
    small(mk_btn(r, "List...", C_PANEL, sess_list_cb, NULL), 80);
    s_sess_list = lv_list_create(col);
    lv_obj_set_size(s_sess_list, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_max_height(s_sess_list, 140, 0);
    lv_obj_set_style_text_font(s_sess_list, &lv_font_montserrat_12, 0);

    section(col, "Device");
    s_info_lbl = lv_label_create(col);
    lv_obj_set_style_text_font(s_info_lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_info_lbl, C_DIM, 0);
    lv_label_set_text(s_info_lbl, "");
    r = btn_row(col);
    small(mk_btn(r, "Bridge IP", C_PANEL, bridge_ip_cb, NULL), 92);
    small(mk_btn(r, "WiFi", C_PANEL, wifi_cb, NULL), 92);
    small(mk_btn(r, "Re-pair", C_PANEL, repair_cb, NULL), 92);
    small(mk_btn(r, "Calibrate", C_PANEL, cal_cb, NULL), 92);
    small(mk_btn(r, "Rotate 180", C_PANEL, rot_cb, NULL), 92);
}

// ------------------------------------------------------------------ build
static void dim_timer_cb(lv_timer_t *t)
{
    static bool dimmed;
    bool idle = lv_display_get_inactive_time(NULL) > 120000 && !s_nasks;
    if (idle != dimmed) {
        display_backlight(idle ? 12 : 90);
        dimmed = idle;
    }
}

void ui_init(void)
{
    lv_display_t *disp = lv_display_get_default();
    lv_theme_t *th = lv_theme_default_init(disp, C_ACCENT, C_BLUE, true, &lv_font_montserrat_14);
    lv_display_set_theme(disp, th);

    s_main = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_main, C_BG, 0);
    lv_obj_remove_flag(s_main, LV_OBJ_FLAG_SCROLLABLE);

    // status bar
    lv_obj_t *bar = lv_obj_create(s_main);
    lv_obj_set_size(bar, LV_PCT(100), 24);
    lv_obj_align(bar, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_style_bg_color(bar, C_PANEL, 0);
    lv_obj_set_style_radius(bar, 0, 0);
    lv_obj_set_style_border_width(bar, 0, 0);
    lv_obj_set_style_pad_all(bar, 0, 0);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);

    s_dot = lv_obj_create(bar);
    lv_obj_set_size(s_dot, 10, 10);
    lv_obj_set_style_radius(s_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(s_dot, 0, 0);
    lv_obj_align(s_dot, LV_ALIGN_LEFT_MID, 6, 0);
    set_dot(C_DIM);

    s_state_lbl = lv_label_create(bar);
    lv_obj_set_width(s_state_lbl, 190);
    lv_label_set_long_mode(s_state_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(s_state_lbl, &lv_font_montserrat_12, 0);
    lv_obj_align(s_state_lbl, LV_ALIGN_LEFT_MID, 22, 0);
    lv_label_set_text(s_state_lbl, "Starting...");

    s_conn_lbl = lv_label_create(bar);
    lv_label_set_text(s_conn_lbl, LV_SYMBOL_WIFI);
    lv_obj_align(s_conn_lbl, LV_ALIGN_RIGHT_MID, -6, 0);
    lv_obj_set_style_text_color(s_conn_lbl, C_RED, 0);

    s_proj_lbl = lv_label_create(bar);
    lv_obj_set_width(s_proj_lbl, 80);
    lv_label_set_long_mode(s_proj_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(s_proj_lbl, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_style_text_font(s_proj_lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_proj_lbl, C_DIM, 0);
    lv_obj_align(s_proj_lbl, LV_ALIGN_RIGHT_MID, -28, 0);
    lv_label_set_text(s_proj_lbl, "");

    // tabs
    s_tabs = lv_tabview_create(s_main);
    lv_obj_set_size(s_tabs, LV_PCT(100), 216);
    lv_obj_align(s_tabs, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_tabview_set_tab_bar_position(s_tabs, LV_DIR_BOTTOM);
    lv_tabview_set_tab_bar_size(s_tabs, 30);
    lv_obj_t *content = lv_tabview_get_content(s_tabs);
    lv_obj_remove_flag(content, LV_OBJ_FLAG_SCROLLABLE);  // no swipe between tabs: it fights scrolling
    lv_obj_t *t_feed = lv_tabview_add_tab(s_tabs, LV_SYMBOL_LIST " Feed");
    lv_obj_t *t_mac = lv_tabview_add_tab(s_tabs, LV_SYMBOL_PLAY " Run");
    lv_obj_t *t_prm = lv_tabview_add_tab(s_tabs, LV_SYMBOL_KEYBOARD);
    lv_obj_t *t_more = lv_tabview_add_tab(s_tabs, LV_SYMBOL_SETTINGS);
    lv_obj_t *tbar = lv_tabview_get_tab_bar(s_tabs);
    lv_obj_set_style_text_font(tbar, &lv_font_montserrat_12, 0);
    lv_obj_t *tabs[] = {t_feed, t_mac, t_prm, t_more};
    for (int i = 0; i < 4; i++) {
        lv_obj_set_style_pad_all(tabs[i], 3, 0);
    }

    // feed
    lv_obj_remove_flag(t_feed, LV_OBJ_FLAG_SCROLLABLE);
    s_feed = flat_col(t_feed);
    lv_obj_set_size(s_feed, LV_PCT(100), 164);
    lv_obj_align(s_feed, LV_ALIGN_TOP_MID, 0, 0);
    s_stats_lbl = lv_label_create(t_feed);
    lv_obj_set_style_text_font(s_stats_lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_stats_lbl, C_DIM, 0);
    lv_obj_align(s_stats_lbl, LV_ALIGN_BOTTOM_LEFT, 2, 0);
    lv_label_set_text(s_stats_lbl, "");

    // macros
    s_macro_box = lv_obj_create(t_mac);
    lv_obj_set_size(s_macro_box, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_opa(s_macro_box, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_macro_box, 0, 0);
    lv_obj_set_style_pad_all(s_macro_box, 2, 0);
    lv_obj_set_style_pad_gap(s_macro_box, 6, 0);
    lv_obj_set_flex_flow(s_macro_box, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_t *wait = lv_label_create(s_macro_box);
    lv_label_set_text(wait, "Waiting for the bridge...");

    // prompt
    lv_obj_remove_flag(t_prm, LV_OBJ_FLAG_SCROLLABLE);
    s_prompt_ta = lv_textarea_create(t_prm);
    lv_obj_set_size(s_prompt_ta, 250, 40);
    lv_obj_align(s_prompt_ta, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_textarea_set_placeholder_text(s_prompt_ta, "Prompt for Claude...");
    lv_textarea_set_max_length(s_prompt_ta, 400);
    lv_obj_set_style_text_font(s_prompt_ta, &lv_font_montserrat_12, 0);
    lv_obj_t *send = mk_btn(t_prm, LV_SYMBOL_UPLOAD, C_ACCENT, send_prompt_cb, NULL);
    lv_obj_set_size(send, 56, 40);
    lv_obj_align(send, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_obj_t *kb = lv_keyboard_create(t_prm);
    lv_obj_set_size(kb, LV_PCT(100), 136);
    lv_obj_align(kb, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_keyboard_set_textarea(kb, s_prompt_ta);
    lv_obj_add_event_cb(kb, send_prompt_cb, LV_EVENT_READY, NULL);

    build_more_tab(t_more);
    build_ask_panel();
    lv_timer_create(dim_timer_cb, 1000, NULL);
}

void ui_show_main(void)
{
    LOCK();
    lv_obj_t *old = lv_screen_active();
    if (old != s_main) {
        lv_screen_load(s_main);
        ui_setup_discard(old);
    }
    UNLOCK();
}
