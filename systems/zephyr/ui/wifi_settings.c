#include "aster_services.h"
#include "aster_port_util.h"
#include "aster_os.h"
#include "aster_device.h"
/* SPDX-License-Identifier: MIT
 * Native Wi-Fi and personal-hotspot settings. Radio work stays off the UI thread.
 */
#include "wifi_settings.h"
#include "wifi_editor_layout.h"
#include "launcher/keyboard.h"
#include "aster_platform.h"
#include "ui_font.h"
#include "ui_controls.h"
#include "font_sd.h"
#include "ui_lvgl.h"
#include "ui_wifi.h"
#include "aster_mdns.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>

#if IS_ENABLED(CONFIG_ASTER_LAUNCHER_FLUX)
#define BG 0x181b18
#define PANEL 0x252d22
#define FG 0xf3f3e8
#define MUTED 0x879376
#define ACCENT 0xd8ff8c
#define GREEN 0x89eac6
#define RULE 0x394330
#define RED 0xff9898
#else
#define BG 0x11151c
#define PANEL 0x1c232d
#define FG 0xf1f4f8
#define MUTED 0x96a3b5
#define ACCENT 0x7db2ff
#define GREEN 0x79d4a0
#define RULE 0x2c3542
#define RED 0xff9898
#endif

enum page { WIFI_LIST, WIFI_JOIN, WIFI_DETAILS, WIFI_FORGET_CONFIRM, HOTSPOT, HOTSPOT_EDIT };
static enum page page;
static void (*owner_close)(void);
static lv_obj_t *root, *connection_name, *connection_info, *networks, *scan_label;
static lv_obj_t *ssid_field, *password_field, *input, *hint, *toast;
static aster_launcher_keyboard_t *keyboard;
static lv_obj_t *ssid_label, *password_label, *reveal_button, *submit_button;
static struct wifi_editor_layout editor;
static lv_obj_t *hotspot_switch, *hotspot_name, *hotspot_info;
static aster_wifi_ap_t aps[ASTER_WIFI_AP_MAX];
static int ap_count, w, h;
static aster_ui_metrics_t metrics;
static uint32_t pending;
static uint32_t toast_until;
static bool require_password;
static aster_wifi_hotspot_status_t ap_state;
static void show(enum page next, const char *ssid);
static void editor_keyboard(bool shown);

static void style(lv_obj_t *o, int x, int y, int width, int height, uint32_t color)
{
	lv_obj_set_pos(o, x, y);
	lv_obj_set_size(o, width, height);
	lv_obj_set_style_bg_color(o, lv_color_hex(color), 0);
	lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
	lv_obj_set_style_border_width(o, 0, 0);
	lv_obj_set_style_pad_all(o, 0, 0);
	lv_obj_set_style_shadow_width(o, 0, 0);
	lv_obj_set_style_text_font(o, aster_ui_font(metrics.body_font), 0);
	lv_obj_set_style_text_color(o, lv_color_hex(FG), 0);
	lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE);
}

static lv_obj_t *text(lv_obj_t *parent, const char *s, int x, int y, int width, uint32_t color)
{
	lv_obj_t *o = aster_ui_control_label(parent, s, width, metrics.body_font, color);
	lv_obj_set_pos(o, x, y);
	return o;
}

static void set_text(lv_obj_t *o, const char *s)
{
	if (o && strcmp(lv_label_get_text(o), s)) {
		aster_ui_font_warm(metrics.body_font, s);
		lv_label_set_text(o, s);
	}
}

static lv_obj_t *button(lv_obj_t *parent, const char *s, int x, int y, int width, int height,
                        lv_event_cb_t cb, void *data)
{
	return aster_ui_action_button(parent, (aster_ui_rect_t){x, y, width, height},
	                              &metrics, s, PANEL, RULE, FG, cb, data);
}

static void notify(const char *s)
{
	if (hint) {
		set_text(hint, s);
		return;
	}
	if (!toast) {
		toast = lv_obj_create(root);
		lv_obj_add_flag(toast, LV_OBJ_FLAG_FLOATING);
		const int height = metrics.tap + 2 * metrics.gap;
		style(toast, (w - metrics.content_w) / 2, h - height - metrics.gap,
		      metrics.content_w, height, RULE);
		lv_obj_set_style_radius(toast, metrics.gap, 0);
		lv_obj_t *label = text(toast, "", metrics.gap, metrics.gap,
		                       metrics.content_w - 2 * metrics.gap, FG);
		lv_obj_set_height(label, height - 2 * metrics.gap);
		lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_DOTS);
		lv_obj_remove_flag(toast, LV_OBJ_FLAG_CLICKABLE);
	}
	set_text(lv_obj_get_child(toast, 0), s);
	lv_obj_clear_flag(toast, LV_OBJ_FLAG_HIDDEN);
	lv_obj_move_foreground(toast);
	toast_until = aster_os_uptime32() + 4000;
}

static void failed(int err)
{
	editor_keyboard(false);
	switch (err) {
	case -EBUSY:
		notify("正在处理，请稍候");
		break;
	case -ENOMEM:
		notify("内存不足，请稍后重试");
		break;
	case -EINVAL:
		notify("名称最多32字节，密码8–63位");
		break;
	case -ENOENT:
		notify("尚未保存网络，请先连接");
		break;
	case -ETIMEDOUT:
		notify("连接超时，请检查网络与密码");
		break;
	default:
		notify("连接失败，请检查密码后重试");
		break;
	}
}

static void close_cb(lv_event_t *e)
{
	(void)e;
	if (owner_close)
		owner_close();
	else if (root)
		lv_obj_delete(root);
}

static void wifi_cb(lv_event_t *e)
{
	(void)e;
	show(WIFI_LIST, NULL);
}

static void hotspot_cb(lv_event_t *e)
{
	(void)e;
	show(HOTSPOT, NULL);
}

static void manual_cb(lv_event_t *e)
{
	(void)e;
	require_password = false;
	show(WIFI_JOIN, "");
}

static void details_cb(lv_event_t *e)
{
	(void)e;
	show(WIFI_DETAILS, NULL);
}

static void scan_failed(int err)
{
	aster_service_logf(2, "Wi-Fi scan failed (%d)", err);
	if (err == -EBUSY)
		notify("正在处理，请稍候");
	else
		notify(err == -ENOMEM ? "内存不足，无法扫描网络" : "扫描失败，请稍后重试");
}

static void scan_cb(lv_event_t *e)
{
	(void)e;
	int err = aster_device_wifi_scan_start();
	if (err)
		scan_failed(err);
	else {
		pending = ASTER_PLAT_WIFI_OP_SCAN;
		set_text(scan_label, "扫描中");
	}
}

static void action_cb(lv_event_t *e)
{
	uint32_t op = (uint32_t)(uintptr_t)lv_event_get_user_data(e);
	int err = op == ASTER_PLAT_WIFI_OP_FORGET      ? aster_device_wifi_forget_start()
	          : op == ASTER_PLAT_WIFI_OP_RECONNECT ? aster_device_wifi_reconnect_start()
	                                               : aster_device_wifi_disconnect_start();
	if (err)
		failed(err);
	else {
		pending = op;
		show(WIFI_LIST, NULL);
	}
}

static void forget_cb(lv_event_t *e)
{
	(void)e;
	show(WIFI_FORGET_CONFIRM, NULL);
}

static void cancel_forget_cb(lv_event_t *e)
{
	(void)e;
	show(WIFI_DETAILS, NULL);
}

static void select_cb(lv_event_t *e)
{
	int i = (int)(intptr_t)lv_event_get_user_data(e);
	uint32_t security = aster_device_wifi_security_class(aps[i].security);
	if (security != ASTER_PLAT_WIFI_SECURITY_OPEN &&
	    security != ASTER_PLAT_WIFI_SECURITY_PERSONAL) {
		notify("暂不支持此网络的认证方式");
		return;
	}
	require_password = security != ASTER_PLAT_WIFI_SECURITY_OPEN;
	show(WIFI_JOIN, aps[i].ssid);
}

static void network_indicator(lv_obj_t *row, int x, bool locked, int8_t rssi)
{
    const int scale = metrics.scale;
    if (locked) {
        lv_obj_t *shackle = lv_obj_create(row);
        style(shackle, x + aster_ui_px(scale, 2), metrics.tap / 2 - aster_ui_px(scale, 6),
              aster_ui_px(scale, 6), aster_ui_px(scale, 8), PANEL);
        lv_obj_set_style_radius(shackle, aster_ui_px(scale, 4), 0);
        lv_obj_set_style_border_width(shackle, 1, 0);
        lv_obj_set_style_border_color(shackle, lv_color_hex(MUTED), 0);
        lv_obj_remove_flag(shackle, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t *lock = lv_obj_create(row);
        style(lock, x, metrics.tap / 2 - 1, aster_ui_px(scale, 10), aster_ui_px(scale, 8), MUTED);
        lv_obj_remove_flag(lock, LV_OBJ_FLAG_CLICKABLE);
        return;
    }
    const int bars = rssi >= -55 ? 3 : rssi >= -72 ? 2 : 1;
    for (int i = 0; i < 3; i++) {
        const int height = aster_ui_px(scale, (i + 1) * 4);
        lv_obj_t *bar = lv_obj_create(row);
        style(bar, x + aster_ui_px(scale, i * 6), metrics.tap / 2 + aster_ui_px(scale, 6) - height,
              aster_ui_px(scale, 4), height, i < bars ? MUTED : RULE);
        lv_obj_remove_flag(bar, LV_OBJ_FLAG_CLICKABLE);
    }
}

static void list_rows(void)
{
    if (!networks)
        return;
    lv_obj_clean(networks);
    aster_wifi_status_t st = {0};
    aster_device_wifi_status(&st);
    const int width = metrics.content_w;
    for (int i = 0; i < ap_count; i++) {
        lv_obj_t *row = button(networks, NULL, 0, 0, width, metrics.tap,
                                select_cb, (void *)(intptr_t)i);
        const int right = aster_ui_px(metrics.scale, 48);
        const bool current = st.state == ASTER_PLAT_WIFI_STATE_COMPLETED &&
                             strcmp(st.ssid, aps[i].ssid) == 0;
        lv_obj_t *name = text(row, aps[i].ssid, 0, 0, width - 2 * metrics.gap - right,
                              current ? ACCENT : FG);
        lv_obj_align(name, LV_ALIGN_LEFT_MID, metrics.gap, 0);
        lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);
        if (aster_device_wifi_security_class(aps[i].security) != ASTER_PLAT_WIFI_SECURITY_OPEN)
            network_indicator(row, width - right, true, 0);
        network_indicator(row, width - aster_ui_px(metrics.scale, 26), false, aps[i].rssi);
    }
    if (!ap_count)
        text(networks, "未发现网络，点击扫描重试", 0, 0, width, MUTED);
}

static int editor_px(int value)
{
	return aster_launcher_keyboard_px(editor.keyboard.scale, value);
}

static void editor_visibility(lv_obj_t *obj, bool visible)
{
	if (visible)
		lv_obj_clear_flag(obj, LV_OBJ_FLAG_HIDDEN);
	else
		lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
}

static void editor_keyboard(bool shown)
{
	if (!ssid_field || !password_field)
		return;
	if (shown)
		shown = aster_launcher_keyboard_show(keyboard, input);
	else
		aster_launcher_keyboard_hide(keyboard);
	bool single = shown && editor.single_field;
	bool ssid = input == ssid_field;

	/* Short landscape screens have room to edit a single field above the
	 * keyboard. Closing it restores both fields without changing their text. */
	lv_obj_set_y(password_label, editor_px(single ? 48 : 116));
	lv_obj_set_y(password_field, editor_px(single ? 72 : 140));
	lv_obj_set_y(reveal_button, editor_px(single ? 72 : 140));
	editor_visibility(ssid_label, !single || ssid);
	editor_visibility(ssid_field, !single || ssid);
	editor_visibility(password_label, !single || !ssid);
	editor_visibility(password_field, !single || !ssid);
	editor_visibility(reveal_button, !single || !ssid);
	editor_visibility(hint, !shown || editor.show_hint);
	lv_obj_set_y(submit_button, shown ? editor.submit_y : h - editor_px(48));
	editor_visibility(submit_button, !shown || editor.show_submit);
}

static void field_focus(lv_obj_t *o)
{
	input = o;
	lv_obj_set_style_border_width(ssid_field, input == ssid_field ? 1 : 0, 0);
	lv_obj_set_style_border_width(password_field, input == password_field ? 1 : 0, 0);
	lv_obj_add_state(input, LV_STATE_FOCUSED);
	lv_obj_clear_state(input == ssid_field ? password_field : ssid_field, LV_STATE_FOCUSED);
	editor_keyboard(true);
}

static void field_cb(lv_event_t *e)
{
	field_focus(lv_event_get_target_obj(e));
}

static void reveal_cb(lv_event_t *e)
{
	bool hidden = lv_textarea_get_password_mode(password_field);
	lv_textarea_set_password_mode(password_field, !hidden);
	set_text(lv_obj_get_child(lv_event_get_target_obj(e), 0), hidden ? "隐藏" : "显示");
}

static void keyboard_done(lv_event_t *event)
{
	(void)event;
	editor_keyboard(false);
}

static void submit_cb(lv_event_t *e)
{
	(void)e;
	const char *ssid = lv_textarea_get_text(ssid_field),
	           *psk = lv_textarea_get_text(password_field);
	if (page == WIFI_JOIN && require_password && !psk[0]) {
		failed(-EINVAL);
		return;
	}
	int err = page == HOTSPOT_EDIT ? aster_device_wifi_hotspot_start(ssid, psk)
	                               : aster_device_wifi_connect_start(ssid, psk);
	if (err) {
		failed(err);
		return;
	}
	pending = page == HOTSPOT_EDIT ? ASTER_PLAT_WIFI_OP_HOTSPOT_START
	                               : ASTER_PLAT_WIFI_OP_CONNECT;
	show(page == HOTSPOT_EDIT ? HOTSPOT : WIFI_LIST, NULL);
}

static void hotspot_edit_cb(lv_event_t *e)
{
	(void)e;
	show(HOTSPOT_EDIT, ap_state.ssid);
}

static void hotspot_toggle_cb(lv_event_t *e)
{
	lv_obj_t *sw = lv_event_get_target_obj(e);
	bool enable = lv_obj_has_state(sw, LV_STATE_CHECKED);
	if (enable && !ap_state.configured) {
		show(HOTSPOT_EDIT, ap_state.ssid);
		return;
	}
	int err = enable ? aster_device_wifi_hotspot_start(NULL, NULL)
	                 : aster_device_wifi_hotspot_stop();
	if (err) {
		failed(err);
		if (enable)
			lv_obj_clear_state(sw, LV_STATE_CHECKED);
		else
			lv_obj_add_state(sw, LV_STATE_CHECKED);
	} else
		pending =
		        enable ? ASTER_PLAT_WIFI_OP_HOTSPOT_START : ASTER_PLAT_WIFI_OP_HOTSPOT_STOP;
}

static lv_obj_t *field(int y, const char *value, int max)
{
	lv_obj_t *o = lv_textarea_create(root);
	lv_textarea_set_one_line(o, true);
	const lv_font_t *font = aster_ui_font(editor_px(16));
	int height = editor_px(36);
	style(o, editor.form_x, editor_px(y), editor.form_w, height, PANEL);
	lv_obj_set_style_radius(o, editor_px(8), 0);
	lv_obj_set_style_border_color(o, lv_color_hex(ACCENT), 0);
	lv_obj_set_style_text_font(o, font, 0);
	lv_obj_set_style_pad_left(o, editor_px(8), 0);
	lv_obj_set_style_pad_right(o, editor_px(8), 0);
	lv_obj_set_style_pad_top(o, MAX(0, (height - lv_font_get_line_height(font)) / 2 - 1), 0);
	lv_textarea_set_max_length(o, max);
	aster_ui_font_warm(editor_px(16), value);
	lv_textarea_set_text(o, value);
	lv_obj_add_event_cb(o, field_cb, LV_EVENT_CLICKED, NULL);
	return o;
}

static lv_obj_t *editor_label(const char *s, int y, uint32_t color)
{
	lv_obj_t *label = text(root, s, editor.form_x, editor_px(y), editor.form_w, color);
	lv_obj_set_style_text_font(label, aster_ui_font(editor_px(16)), 0);
	return label;
}

static lv_obj_t *editor_button(const char *s, int x, int y, int width, int height,
				lv_event_cb_t cb)
{
	lv_obj_t *b = button(root, s, x, y, width, height, cb, NULL);
	lv_obj_set_style_text_font(lv_obj_get_child(b, 0), aster_ui_font(editor_px(16)), 0);
	return b;
}

static int header(const char *title, lv_event_cb_t cb)
{
    const int x = (w - metrics.content_w) / 2;
    const int action = aster_ui_px(metrics.scale, 56);
    const int hotspot = page == WIFI_LIST ? aster_ui_px(metrics.scale, 84) + metrics.gap : 0;
    aster_ui_page_title(root, (aster_ui_rect_t){x, metrics.gap,
                        metrics.content_w - action - hotspot - metrics.gap, metrics.tap},
                        &metrics, title, FG);
    button(root, page == WIFI_LIST ? "关闭" : "返回", x + metrics.content_w - action,
           metrics.gap, action, metrics.tap, cb, NULL);
    if (hotspot)
        button(root, "个人热点", x + metrics.content_w - action - hotspot, metrics.gap,
               hotspot - metrics.gap, metrics.tap, hotspot_cb, NULL);
    return metrics.tap + metrics.gap * 2;
}

static void reset_view(void)
{
	connection_name = connection_info = networks = scan_label = NULL;
	ssid_field = password_field = input = hint = toast = NULL;
	keyboard = NULL;
	ssid_label = password_label = reveal_button = submit_button = NULL;
	hotspot_switch = hotspot_name = hotspot_info = NULL;
	if (root)
		lv_obj_clean(root);
}

static void build_editor(const char *selected)
{
	editor = wifi_editor_geometry(w, h);
	int size = editor_px(16);
	int title_size = editor_px(20);
	const char *title = page == WIFI_JOIN ? "连接网络" : "设置个人热点";
	const char *description = page == HOTSPOT_EDIT
	                                 ? (ap_state.configured ? "留空可保留原密码"
	                                                        : "请设置至少8位连接密码")
	                          : require_password ? "请输入热点的连接密码"
	                                             : "开放网络的密码可留空";
	aster_ui_font_warm(title_size, title);
	aster_ui_font_warm(size, "网络名称热点连接密码显示隐藏返回保存并开启");
	aster_ui_font_warm(size, description);
	int right = editor.form_x + editor.form_w;
	int action_w = editor_px(62);
	lv_obj_t *heading = text(root, title, editor.form_x, editor_px(8),
	                         editor.form_w - action_w - editor_px(8), FG);
	lv_obj_set_style_text_font(heading, aster_ui_font(title_size), 0);
	editor_button("返回", right - action_w, editor_px(4), action_w,
	              metrics.tap, page == WIFI_JOIN ? wifi_cb : hotspot_cb);
	ssid_label = editor_label(page == HOTSPOT_EDIT ? "热点名称" : "网络名称", 48, MUTED);
	ssid_field = field(72, selected, 32);
	password_label = editor_label("连接密码", 116, MUTED);
	reveal_button = editor_button("显示", right - action_w, editor_px(140), action_w,
	                              editor_px(36), reveal_cb);
	password_field = field(140, "", page == HOTSPOT_EDIT ? 63 : 64);
	lv_obj_set_width(password_field, editor.form_w - action_w - metrics.gap);
	lv_textarea_set_password_mode(password_field, true);
	hint = editor_label(description, 184, MUTED);
	submit_button = editor_button(page == WIFI_JOIN ? "连接" : "保存并开启", editor.form_x,
	                              h - editor_px(48), editor.form_w, editor_px(40), submit_cb);
	lv_obj_set_style_bg_color(submit_button, lv_color_hex(ACCENT), 0);
	lv_obj_set_style_text_color(lv_obj_get_child(submit_button, 0), lv_color_hex(BG), 0);
	const aster_launcher_keyboard_theme_t keyboard_theme = {PANEL, RULE, FG};
	keyboard = aster_launcher_keyboard_create(root, &editor.keyboard, &keyboard_theme);
	if (keyboard)
		lv_obj_add_event_cb(aster_launcher_keyboard_get_obj(keyboard), keyboard_done,
				    LV_EVENT_READY, NULL);
}

static void hotspot_row_clicked(lv_event_t *event)
{
    (void)event;
    if (lv_obj_has_state(hotspot_switch, LV_STATE_CHECKED))
        lv_obj_remove_state(hotspot_switch, LV_STATE_CHECKED);
    else
        lv_obj_add_state(hotspot_switch, LV_STATE_CHECKED);
    lv_obj_send_event(hotspot_switch, LV_EVENT_VALUE_CHANGED, NULL);
}

static void show(enum page next, const char *ssid)
{
    char selected[33] = {0};
    if (ssid)
        snprintf(selected, sizeof(selected), "%s", ssid);
    reset_view();
    page = next;
    aster_device_wifi_hotspot_status(&ap_state);
    const int width = metrics.content_w;
    const int x = (w - width) / 2, gap = metrics.gap, tap = metrics.tap;
    const int line = lv_font_get_line_height(aster_ui_font(metrics.body_font));
    const int tall = MAX(tap, 2 * line + 2 * gap);
    if (page == WIFI_LIST) {
        int y = header("Wi-Fi", close_cb);
        lv_obj_t *card = button(root, NULL, x, y, width, tall, details_cb, NULL);
        connection_name = text(card, "", gap, gap, width - 2 * gap, GREEN);
        lv_label_set_long_mode(connection_name, LV_LABEL_LONG_MODE_DOTS);
        connection_info = text(card, "", gap, gap + line, width - 2 * gap, MUTED);
        lv_label_set_long_mode(connection_info, LV_LABEL_LONG_MODE_DOTS);
        y += tall + gap;
        const int action = aster_ui_px(metrics.scale, 56);
        aster_ui_page_title(root, (aster_ui_rect_t){x, y, width - 2 * action - 2 * gap, tap},
                            &metrics, "附近网络", MUTED);
        button(root, "添加", x + width - 2 * action - gap, y, action, tap, manual_cb, NULL);
        lv_obj_t *scan = button(root, "扫描", x + width - action, y, action, tap, scan_cb, NULL);
        scan_label = lv_obj_get_child(scan, 0);
        y += tap + gap;
        networks = aster_ui_scroll_column(root, (aster_ui_rect_t){x, y, width, h - y - gap}, gap);
        list_rows();
    } else if (page == WIFI_JOIN || page == HOTSPOT_EDIT) {
        build_editor(selected);
    } else if (page == HOTSPOT) {
        const int y = header("个人热点", wifi_cb);
        lv_obj_t *body = aster_ui_scroll_column(root, (aster_ui_rect_t){x, y, width, h - y - gap}, gap);
        lv_obj_t *card = button(body, NULL, 0, 0, width, tall, hotspot_row_clicked, NULL);
        const int sw = aster_ui_px(metrics.scale, 42);
        text(card, "允许设备连接", gap, gap, width - sw - 3 * gap, FG);
        hotspot_info = text(card, "", gap, gap + line, width - sw - 3 * gap, MUTED);
        hotspot_switch = lv_switch_create(card);
        lv_obj_set_size(hotspot_switch, sw, aster_ui_px(metrics.scale, 24));
        lv_obj_align(hotspot_switch, LV_ALIGN_RIGHT_MID, -gap, 0);
        lv_obj_remove_flag(hotspot_switch, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_bg_color(hotspot_switch, lv_color_hex(ACCENT),
                                  LV_PART_INDICATOR | LV_STATE_CHECKED);
        lv_obj_add_event_cb(hotspot_switch, hotspot_toggle_cb, LV_EVENT_VALUE_CHANGED, NULL);
        lv_obj_t *name = button(body, NULL, 0, 0, width, tall, hotspot_edit_cb, NULL);
        text(name, "热点名称", gap, gap, width - 2 * gap, MUTED);
        hotspot_name = text(name, ap_state.ssid, gap, gap + line, width - 2 * gap, FG);
        lv_label_set_long_mode(hotspot_name, LV_LABEL_LONG_MODE_DOTS);
        button(body, "修改连接密码", 0, 0, width, tap, hotspot_edit_cb, NULL);
        text(body, "本机 IP  192.168.4.1", 0, 0, width, FG);
    } else if (page == WIFI_FORGET_CONFIRM) {
        char saved[33] = {0};
        aster_device_wifi_last_ssid(saved, sizeof(saved));
        lv_obj_t *card = aster_ui_confirm_card(root, w, h, false, "忘记网络", saved,
            "将删除保存的连接密码。再次连接时需要重新输入。", PANEL, FG, MUTED, ACCENT);
        lv_obj_update_layout(card);
        aster_ui_action_button(card, aster_ui_confirm_action(card, &metrics, false), &metrics,
                               "取消", BG, RULE, FG, cancel_forget_cb, NULL);
        aster_ui_action_button(card, aster_ui_confirm_action(card, &metrics, true), &metrics,
            "确认忘记", BG, RULE, RED, action_cb, (void *)(uintptr_t)ASTER_PLAT_WIFI_OP_FORGET);
    } else {
        const int y = header("网络详情", wifi_cb);
        aster_wifi_status_t st = {0};
        aster_device_wifi_status(&st);
        char saved[33] = {0};
        aster_device_wifi_last_ssid(saved, sizeof(saved));
        const int bottom = h - gap - tap;
        lv_obj_t *body = aster_ui_scroll_column(root,
            (aster_ui_rect_t){x, y, width, bottom - y - gap}, gap);
        connection_name = text(body, st.ssid[0] ? st.ssid : saved, 0, 0, width, FG);
        connection_info = text(body, "", 0, 0, width, MUTED);
        const bool linked = st.state == ASTER_PLAT_WIFI_STATE_COMPLETED;
        const uintptr_t action = linked ? ASTER_PLAT_WIFI_OP_DISCONNECT : ASTER_PLAT_WIFI_OP_RECONNECT;
        aster_ui_rect_t left = aster_ui_action_pair(width, gap, tap, false);
        aster_ui_rect_t right = aster_ui_action_pair(width, gap, tap, true);
        button(root, linked ? "断开连接" : "重新连接", x, bottom, left.w, tap, action_cb, (void *)action);
        lv_obj_t *forget = button(root, "忘记此网络", x + right.x, bottom, right.w, tap, forget_cb, NULL);
        lv_obj_set_style_text_color(lv_obj_get_child(forget, 0), lv_color_hex(RED), 0);
    }
    aster_wifi_settings_tick();
}

static void deleted(lv_event_t *e)
{
	(void)e;
	root = NULL;
	owner_close = NULL;
	reset_view();
#if IS_ENABLED(CONFIG_ASTER_MDNS)
	(void)aster_mdns_svc_release(ASTER_MDNS_OWNER_UI);
#endif
}

bool aster_wifi_settings_is_open(void)
{
	return root != NULL;
}

void aster_wifi_settings_warm(void)
{
	const char *charset = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789"
	                      "!@#$%^&*()-_+=[]{}\\|;:'\",.<>/?~` ·…"
	                      "Wi-"
	                      "Fi个人热点关闭返回附近网络添加扫描未连接正在获取地址连接密码名称显示"
	                      "隐藏开放留空保存并开启允许设备已断开重新忘记此详情自动分配局域网完成"
	                      "删除空格选择失败请检查信号至少设置八位将再次时需要输入确认取消";
	aster_ui_font_warm(16, charset);
	aster_ui_font_warm(20, "Wi-Fi连接网络网络详情个人热点设置个人热点忘记网络");
}

void aster_wifi_settings_open(lv_obj_t *parent, void (*close_owner)(void))
{
	if (root)
		return;
	lv_obj_update_layout(parent);
	w = lv_obj_get_content_width(parent);
	h = lv_obj_get_content_height(parent);
	metrics = aster_ui_metrics(w, h);
	owner_close = close_owner;
	root = lv_obj_create(parent);
	lv_obj_add_flag(root, LV_OBJ_FLAG_FLOATING);
	style(root, 0, 0, w, h, BG);
	lv_obj_set_style_radius(root, 0, 0);
	lv_obj_update_layout(root);
	lv_obj_add_event_cb(root, deleted, LV_EVENT_DELETE, NULL);
	ap_count = 0;
	pending = 0;
	aster_wifi_settings_warm();
	show(WIFI_LIST, NULL);
	scan_cb(NULL);
#if IS_ENABLED(CONFIG_ASTER_MDNS)
	/* Plan A: publishing follows the settings page, no persistent toggle. */
	(void)aster_mdns_svc_acquire(ASTER_MDNS_OWNER_UI);
#endif
}

void aster_wifi_settings_tick(void)
{
	if (!root)
		return;
	if (toast && (int32_t)(aster_os_uptime32() - toast_until) >= 0)
		lv_obj_add_flag(toast, LV_OBJ_FLAG_HIDDEN);
	uint32_t op, last;
	int err;
	aster_device_wifi_operation(&op, &last, &err);
	if (pending && !op && last == pending) {
		uint32_t completed = pending;
		pending = 0;
		if (completed == ASTER_PLAT_WIFI_OP_SCAN) {
			int found = 0;
			if (!err)
				err = aster_device_wifi_scan_results(aps, ASTER_WIFI_AP_MAX, &found);
			if (!err) {
				ap_count = found;
				list_rows();
				aster_service_logf(3, "Wi-Fi scan results=%d", found);
			} else
				scan_failed(err);
		} else if (err)
			failed(err);
		else if (completed == ASTER_PLAT_WIFI_OP_FORGET)
			notify("已忘记此网络");
	}
	set_text(scan_label, op == ASTER_PLAT_WIFI_OP_SCAN ? "扫描中" : "扫描");
	if (page == HOTSPOT) {
		aster_device_wifi_hotspot_status(&ap_state);
		if (ap_state.enabled)
			lv_obj_add_state(hotspot_switch, LV_STATE_CHECKED);
		else
			lv_obj_clear_state(hotspot_switch, LV_STATE_CHECKED);
		set_text(hotspot_name, ap_state.ssid);
		set_text(hotspot_info, op == ASTER_PLAT_WIFI_OP_HOTSPOT_START  ? "正在开启…"
		                       : op == ASTER_PLAT_WIFI_OP_HOTSPOT_STOP ? "正在关闭…"
		                       : ap_state.enabled                      ? "热点已开启"
		                                                               : "热点已关闭");
		return;
	}
	if (page != WIFI_LIST && page != WIFI_DETAILS)
		return;
	aster_wifi_status_t st = {0};
	aster_device_wifi_status(&st);
	char saved[33] = {0}, info[160];
	aster_device_wifi_last_ssid(saved, sizeof(saved));
	set_text(connection_name, st.state == ASTER_PLAT_WIFI_STATE_COMPLETED ? st.ssid
	                          : op == ASTER_PLAT_WIFI_OP_CONNECT          ? "正在连接…"
	                                                                      : "未连接");
	if (page == WIFI_DETAILS) {
		set_text(connection_name, st.ssid[0] ? st.ssid : saved);
		snprintf(info, sizeof(info), "%s\n\nIP  %s\n\n安全  %s\n\n信号  %d dBm",
		         aster_ui_wifi_word(st.state), st.ip[0] ? st.ip : "未分配",
		         st.sec_txt ? st.sec_txt : "—", (int)st.rssi);
	} else
		snprintf(info, sizeof(info), "%s",
		         (st.state == ASTER_PLAT_WIFI_STATE_COMPLETED && st.ip[0]) ? st.ip
		         : st.state == ASTER_PLAT_WIFI_STATE_COMPLETED ? "正在获取 IP…"
		         : saved[0]                                    ? saved
		                    : "选择网络进行连接");
	set_text(connection_info, info);
}
