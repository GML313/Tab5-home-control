#include "shell.h"
#include "tab5_ui_icons.h"

#include "sdkconfig.h"
#include "device_control/tab5_device_control.h"
#include "esp_heap_caps.h"
#include "storage/usb_storage.h"
#include "esp_log.h"
#include "misc/cache/instance/lv_image_cache.h"

#include <stdio.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

LV_FONT_DECLARE(tab5_ui_zh_28);
LV_FONT_DECLARE(tab5_ui_zh_22);
LV_FONT_DECLARE(lv_font_montserrat_28);
LV_FONT_DECLARE(lv_font_montserrat_14);

#define TAB5_UI_MODULE_COUNT 5
#define TAB5_UI_MEDIA_ACTION_CONTEXT_COUNT 8
#define TAB5_UI_MEDIA_CONTEXT_VOLUME_DOWN 4U
#define TAB5_UI_MEDIA_CONTEXT_VOLUME_UP 5U
#define TAB5_UI_MEDIA_CONTEXT_LOOP_SINGLE 6U
#define TAB5_UI_MEDIA_CONTEXT_LOOP_LIST 7U
#define TAB5_UI_MEDIA_LABEL_MAX 256
#define TAB5_UI_UPLOAD_LABEL_MAX 160
#define TAB5_UI_PICTURE_PATH_MAX 512
#define TAB5_UI_WIFI_BUTTON_COUNT 6
#define TAB5_UI_WIFI_SSID_MAX_LEN 32
#define TAB5_UI_VOICE_BUTTON_COUNT 4
#define TAB5_UI_ROBOT_BUTTON_COUNT 18
#define TAB5_UI_TOP_BAR_MARGIN 48
#define TAB5_UI_TOP_STATUS_WIDTH 200
#define TAB5_UI_HOME_SETTINGS_SIZE 52
#define TAB5_UI_HOME_SETTINGS_GAP 24
#define TAB5_UI_CARD_RADIUS 28
#define TAB5_UI_CONTROL_RADIUS 12
#define TAB5_UI_SMALL_RADIUS 16

/* Light, single-accent palette used by the shell. */
#define TAB5_UI_COLOR_BG_TOP 0xF8FAFC
#define TAB5_UI_COLOR_BG_BOTTOM 0xEEF3F8
#define TAB5_UI_COLOR_SURFACE 0xFFFFFF
#define TAB5_UI_COLOR_SURFACE_ALT 0xF8FAFC
#define TAB5_UI_COLOR_SURFACE_TINT 0xF1FAFF
#define TAB5_UI_COLOR_BORDER 0xE2EAF2
#define TAB5_UI_COLOR_BORDER_STRONG 0xD8E2EC
#define TAB5_UI_COLOR_TEXT 0x1F2937
#define TAB5_UI_COLOR_TEXT_SECONDARY 0x5B6675
#define TAB5_UI_COLOR_TEXT_MUTED 0x94A3B8
#define TAB5_UI_COLOR_ACCENT 0x0369A1
#define TAB5_UI_COLOR_ACCENT_TINT 0xE0F2FE
#define TAB5_UI_COLOR_ACCENT_TINT3 0xC3E7FC
#define TAB5_UI_COLOR_ACCENT_PRESSED 0x075985
#define TAB5_UI_COLOR_ACCENT_PRESSED_TEXT 0xFFFFFF
#define TAB5_UI_COLOR_PRESSED 0xE8F1F8
#define TAB5_UI_COLOR_DANGER 0xB91C1C
#define TAB5_UI_COLOR_DANGER_BG 0xFEF2F2
#define TAB5_UI_COLOR_DANGER_BORDER 0xFCA5A5
#define TAB5_UI_COLOR_WARNING 0xB45309
#define TAB5_UI_COLOR_SUCCESS 0x15803D
#define TAB5_UI_COLOR_DECOR 0xCDE8F9
#define TAB5_UI_COLOR_PREVIEW_BG 0x111827
#define TAB5_UI_COLOR_PREVIEW_BORDER 0x334155
#define TAB5_UI_COLOR_SHADOW 0x0F172A

#if CONFIG_TAB5_HMI_LANG_ZH_CN
#define TAB5_UI_HOME_VOICE_BRAND "小智"
#define TAB5_UI_MEDIA_SCAN "扫描"
#define TAB5_UI_MEDIA_STOP "停止"
#define TAB5_UI_MEDIA_NOT_READY "SD卡未就绪"
#define TAB5_UI_VOLUME_LABEL "音量"
#define TAB5_UI_LOOP_SINGLE_LABEL "单曲循环"
#define TAB5_UI_LOOP_LIST_LABEL "列表循环"
#else
#define TAB5_UI_HOME_VOICE_BRAND "Xiaozhi"
#define TAB5_UI_MEDIA_SCAN "SCAN"
#define TAB5_UI_MEDIA_STOP "STOP"
#define TAB5_UI_MEDIA_NOT_READY "SD CARD NOT READY"
#define TAB5_UI_VOLUME_LABEL "VOLUME"
#define TAB5_UI_LOOP_SINGLE_LABEL "LOOP 1"
#define TAB5_UI_LOOP_LIST_LABEL "LOOP ALL"
#endif

typedef struct tab5_ui_shell_state tab5_ui_shell_state_t;
typedef struct tab5_ui_page tab5_ui_page_t;

typedef struct {
    tab5_ui_page_t *page;
    tab5_ui_media_action_t action;
    size_t token;
} tab5_ui_media_event_context_t;

typedef struct {
    tab5_ui_page_t *page;
    size_t token;
} tab5_ui_media_item_context_t;

typedef struct {
    tab5_ui_page_t *page;
    tab5_ui_wifi_action_t action;
} tab5_ui_wifi_action_context_t;

typedef struct {
    tab5_ui_page_t *page;
    size_t index;
} tab5_ui_wifi_ap_context_t;

typedef struct {
    tab5_ui_page_t *page;
    tab5_ui_voice_action_t action;
} tab5_ui_voice_action_context_t;

typedef struct {
    tab5_ui_page_t *page;
    tab5_ui_robot_action_t action;
    int action_id;
} tab5_ui_robot_action_context_t;

struct tab5_ui_page {
    tab5_ui_shell_state_t *shell;
    lv_obj_t *view;
    const char *title;
    uint32_t accent_hex;
    tab5_ui_module_id_t module_id;
    lv_obj_t *status_label;
    lv_obj_t *brightness_label;
    lv_obj_t *brightness_slider;
    bool brightness_programmatic_update;
    lv_obj_t *media_list;
    lv_coord_t media_list_width;
    lv_coord_t media_list_height;
    lv_obj_t *picture_image;
    lv_obj_t *picture_fullscreen;
    lv_obj_t *picture_fullscreen_image;
    bool picture_draw_trace_pending;
    lv_obj_t *wifi_ap_list;
    lv_obj_t *wifi_ssid_textarea;
    lv_obj_t *wifi_password_textarea;
    lv_obj_t *wifi_input_target;
    lv_obj_t *wifi_connect_button;
    lv_obj_t *wifi_remember_checkbox;
    lv_obj_t *wifi_keyboard;
    bool wifi_caps_lock;
    tab5_ui_wifi_access_point_t wifi_access_points[TAB5_UI_WIFI_MAX_ACCESS_POINTS];
    char wifi_access_point_ssids[TAB5_UI_WIFI_MAX_ACCESS_POINTS]
                                [TAB5_UI_WIFI_SSID_MAX_LEN + 1U];
    char picture_path[TAB5_UI_PICTURE_PATH_MAX];
    tab5_ui_media_event_context_t
        action_contexts[TAB5_UI_MEDIA_ACTION_CONTEXT_COUNT];
    tab5_ui_media_item_context_t item_contexts[TAB5_UI_MEDIA_PAGE_SIZE];
    lv_obj_t *media_prev_button;
    lv_obj_t *media_next_button;
    lv_obj_t *media_volume_label;
    lv_obj_t *media_loop_single_button;
    lv_obj_t *media_loop_list_button;
    lv_obj_t *settings_volume_label;
    lv_obj_t *upload_label;
    tab5_ui_wifi_action_context_t wifi_action_contexts[TAB5_UI_WIFI_BUTTON_COUNT];
    tab5_ui_wifi_ap_context_t wifi_ap_contexts[TAB5_UI_WIFI_MAX_ACCESS_POINTS];
    tab5_ui_voice_action_context_t
        voice_action_contexts[TAB5_UI_VOICE_BUTTON_COUNT];
};

struct tab5_ui_shell_state {
    lv_obj_t *root;
    lv_obj_t *home_view;
    lv_obj_t *system_status_panel;
    lv_obj_t *system_wifi_label;
    lv_obj_t *system_wifi_off_label;
    lv_obj_t *system_battery_label;
    tab5_ui_page_t pages[TAB5_UI_MODULE_COUNT];
    tab5_ui_robot_action_context_t
        robot_action_contexts[TAB5_UI_ROBOT_BUTTON_COUNT];
    tab5_ui_module_selected_cb_t module_selected_cb;
    void *module_selected_user_data;
    tab5_ui_voice_action_cb_t voice_action_cb;
    void *voice_action_user_data;
    tab5_ui_robot_action_cb_t robot_action_cb;
    void *robot_action_user_data;
    tab5_ui_brightness_changed_cb_t brightness_changed_cb;
    void *brightness_changed_user_data;
    tab5_ui_media_event_cb_t media_event_cb;
    void *media_event_user_data;
    tab5_ui_wifi_action_cb_t wifi_action_cb;
    void *wifi_action_user_data;
};

typedef struct {
    tab5_ui_module_id_t id;
    const char *title;
    uint32_t accent_hex;
} tab5_ui_module_t;

static const tab5_ui_module_t s_modules[TAB5_UI_MODULE_COUNT] = {
#if CONFIG_TAB5_HMI_LANG_ZH_CN
    {TAB5_UI_MODULE_VOICE_ASSISTANT, "语音助手",   TAB5_UI_COLOR_ACCENT},
    {TAB5_UI_MODULE_MUSIC,           "音乐",       TAB5_UI_COLOR_ACCENT},
    {TAB5_UI_MODULE_PICTURES,        "图片",       TAB5_UI_COLOR_ACCENT},
    {TAB5_UI_MODULE_DEVICE_CONTROL,  "设备控制",   TAB5_UI_COLOR_ACCENT},
    {TAB5_UI_MODULE_SETTINGS,        "设置",       TAB5_UI_COLOR_ACCENT},
#else
    {TAB5_UI_MODULE_VOICE_ASSISTANT, "Voice",          TAB5_UI_COLOR_ACCENT},
    {TAB5_UI_MODULE_MUSIC,           "Music",          TAB5_UI_COLOR_ACCENT},
    {TAB5_UI_MODULE_PICTURES,        "Pictures",       TAB5_UI_COLOR_ACCENT},
    {TAB5_UI_MODULE_DEVICE_CONTROL,  "Device Control", TAB5_UI_COLOR_ACCENT},
    {TAB5_UI_MODULE_SETTINGS,        "Settings",       TAB5_UI_COLOR_ACCENT},
#endif
};

static tab5_ui_shell_state_t s_shell;
static const char *TAG = "TAB5_UI";

#if LV_USE_STDLIB_MALLOC == LV_STDLIB_BUILTIN
/* LVGL's TLSF allocator accepts at most 65540 bytes per pool, so extend the
 * UI heap with several PSRAM pools instead of one large pool. */
#define TAB5_UI_PSRAM_POOL_BYTES (64U * 1024U)
#define TAB5_UI_PSRAM_POOL_COUNT 8U
static void *s_lvgl_psram_pools[TAB5_UI_PSRAM_POOL_COUNT];

static void add_lvgl_psram_heap(void)
{
    size_t added = 0;
    for (size_t i = 0; i < TAB5_UI_PSRAM_POOL_COUNT; ++i) {
        if (s_lvgl_psram_pools[i] != NULL) {
            ++added;
            continue;
        }
        void *memory = heap_caps_aligned_alloc(
            16, TAB5_UI_PSRAM_POOL_BYTES,
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (memory == NULL) {
            ESP_LOGW(TAG, "Could not allocate %u bytes of PSRAM for LVGL",
                     (unsigned)TAB5_UI_PSRAM_POOL_BYTES);
            break;
        }
        if (lv_mem_add_pool(memory, TAB5_UI_PSRAM_POOL_BYTES) == NULL) {
            ESP_LOGW(TAG, "Could not add a PSRAM pool to LVGL");
            heap_caps_free(memory);
            break;
        }
        s_lvgl_psram_pools[i] = memory;
        ++added;
    }
    if (added > 0) {
        ESP_LOGI(TAG,
                 "LVGL heap extended with %u bytes from PSRAM (%u pools)",
                 (unsigned)(added * TAB5_UI_PSRAM_POOL_BYTES),
                 (unsigned)added);
    }
}
#endif

static void trace_picture_draw(lv_event_t *event)
{
    tab5_ui_page_t *page = lv_event_get_user_data(event);
    if (page == NULL || !page->picture_draw_trace_pending ||
        page->picture_image == NULL) {
        return;
    }

    page->picture_draw_trace_pending = false;
    lv_area_t coords;
    lv_obj_get_coords(page->picture_image, &coords);
    ESP_LOGI(TAG,
             "PICTURE_DRAW_BEGIN visible=%d coords=%d,%d..%d,%d object=%dx%d source=%dx%d scale=%ld path=%s",
             lv_obj_is_visible(page->picture_image), (int)coords.x1,
             (int)coords.y1, (int)coords.x2, (int)coords.y2,
             (int)lv_obj_get_width(page->picture_image),
             (int)lv_obj_get_height(page->picture_image),
             (int)lv_image_get_src_width(page->picture_image),
             (int)lv_image_get_src_height(page->picture_image),
             (long)lv_image_get_scale(page->picture_image), page->picture_path);
}

static void close_picture_fullscreen(tab5_ui_page_t *page)
{
    if (page == NULL || page->picture_fullscreen == NULL ||
        lv_obj_is_hidden(page->picture_fullscreen)) {
        return;
    }

    lv_obj_set_hidden(page->picture_fullscreen, true);
    if (page->picture_fullscreen_image != NULL) {
        lv_image_set_src(page->picture_fullscreen_image, NULL);
    }
    ESP_LOGI(TAG, "PICTURE_FULLSCREEN_CLOSED path=%s", page->picture_path);
}

static bool picture_needs_quarter_turn(int32_t image_width,
                                       int32_t image_height,
                                       int32_t screen_width,
                                       int32_t screen_height)
{
    if (image_width == image_height) {
        return false;
    }

    const bool image_is_portrait = image_height > image_width;
    const bool screen_is_portrait = screen_height > screen_width;
    return image_is_portrait != screen_is_portrait;
}

static uint32_t picture_fullscreen_scale(int32_t screen_width,
                                         int32_t screen_height,
                                         int32_t image_width,
                                         int32_t image_height,
                                         bool rotate)
{
    const int32_t base_width = rotate ? image_height : image_width;
    const int32_t base_height = rotate ? image_width : image_height;
    const int32_t scale_x = (int32_t)(((int64_t)screen_width * LV_SCALE_NONE +
                                       base_width - 1) / base_width);
    const int32_t scale_y = (int32_t)(((int64_t)screen_height * LV_SCALE_NONE +
                                       base_height - 1) / base_height);
    const int32_t scale = scale_x > scale_y ? scale_x : scale_y;
    if (scale >= (int32_t)UINT16_MAX) {
        return UINT16_MAX;
    }

    /* One extra step hides integer pivot/offset rounding at the screen edge. */
    return (uint32_t)(scale + 1);
}

static void toggle_picture_fullscreen(lv_event_t *event)
{
    tab5_ui_page_t *page = lv_event_get_user_data(event);
    if (page == NULL || page->module_id != TAB5_UI_MODULE_PICTURES ||
        page->picture_image == NULL || page->picture_fullscreen == NULL ||
        page->picture_fullscreen_image == NULL) {
        return;
    }

    if (!lv_obj_is_hidden(page->picture_fullscreen)) {
        close_picture_fullscreen(page);
        return;
    }

    const void *source = lv_image_get_src(page->picture_image);
    if (source == NULL || page->picture_path[0] == '\0') {
        return;
    }

    /* The viewer and the preview share the decoded image buffer. */
    lv_obj_t *fullscreen_image = page->picture_fullscreen_image;
    lv_image_set_src(fullscreen_image, source);

    const int32_t screen_width = lv_obj_get_width(fullscreen_image);
    const int32_t screen_height = lv_obj_get_height(fullscreen_image);
    const int32_t image_width = lv_image_get_src_width(fullscreen_image);
    const int32_t image_height = lv_image_get_src_height(fullscreen_image);
    if (screen_width <= 0 || screen_height <= 0 ||
        image_width <= 0 || image_height <= 0) {
        lv_image_set_src(fullscreen_image, NULL);
        return;
    }

    /* Match the image's long edge with the screen's long edge: a portrait
     * image on a landscape screen is turned a quarter clockwise first. */
    const bool rotate = picture_needs_quarter_turn(
        image_width, image_height, screen_width, screen_height);
    const uint32_t scale = picture_fullscreen_scale(
        screen_width, screen_height, image_width, image_height, rotate);
    lv_image_set_pivot(fullscreen_image, image_width / 2, image_height / 2);
    lv_image_set_rotation(fullscreen_image, rotate ? 900 : 0);
    lv_image_set_scale(fullscreen_image, scale);

    lv_obj_set_hidden(page->picture_fullscreen, false);
    lv_obj_move_foreground(page->picture_fullscreen);
    lv_obj_update_layout(fullscreen_image);
    ESP_LOGI(TAG,
             "PICTURE_FULLSCREEN_OPENED visible=%d object=%dx%d source=%dx%d rotation=%ld scale=%ld rotate=%d path=%s",
             lv_obj_is_visible(fullscreen_image),
             (int)lv_obj_get_width(fullscreen_image),
             (int)lv_obj_get_height(fullscreen_image),
             (int)image_width, (int)image_height,
             (long)lv_image_get_rotation(fullscreen_image),
             (long)lv_image_get_scale(fullscreen_image), rotate ? 1 : 0,
             page->picture_path);
}

static lv_obj_t *create_label(lv_obj_t *parent, const char *text,
                              const lv_font_t *font, lv_color_t color)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_font(label, font, LV_PART_MAIN);
    lv_obj_set_style_text_color(label, color, LV_PART_MAIN);
    return label;
}

static lv_obj_t *create_panel(lv_obj_t *parent, lv_coord_t x, lv_coord_t y,
                              lv_coord_t width, lv_coord_t height,
                              uint32_t background_hex, uint32_t border_hex,
                              lv_coord_t radius)
{
    lv_obj_t *panel = lv_obj_create(parent);
    lv_obj_set_pos(panel, x, y);
    lv_obj_set_size(panel, width, height);
    lv_obj_set_scrollable(panel, false);
    lv_obj_set_style_bg_color(panel, lv_color_hex(background_hex), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(panel, lv_color_hex(border_hex), LV_PART_MAIN);
    lv_obj_set_style_border_width(panel, 1, LV_PART_MAIN);
    lv_obj_set_style_radius(panel, radius, LV_PART_MAIN);
    lv_obj_set_style_pad_all(panel, 0, LV_PART_MAIN);
    lv_obj_set_style_shadow_width(panel, 0, LV_PART_MAIN);
    return panel;
}

static void apply_card_shadow(lv_obj_t *panel)
{
    lv_obj_set_style_shadow_width(panel, 28, LV_PART_MAIN);
    lv_obj_set_style_shadow_color(panel,
                                  lv_color_hex(TAB5_UI_COLOR_SHADOW),
                                  LV_PART_MAIN);
    lv_obj_set_style_shadow_opa(panel, LV_OPA_20, LV_PART_MAIN);
    lv_obj_set_style_shadow_offset_y(panel, 8, LV_PART_MAIN);
}

static lv_obj_t *create_card_panel(lv_obj_t *parent, lv_coord_t x,
                                   lv_coord_t y, lv_coord_t width,
                                   lv_coord_t height, uint32_t background_hex,
                                   uint32_t border_hex, lv_coord_t radius)
{
    lv_obj_t *panel = create_panel(parent, x, y, width, height,
                                   background_hex, border_hex, radius);
    apply_card_shadow(panel);
    return panel;
}

static lv_obj_t *create_circle(lv_obj_t *parent, lv_coord_t center_x,
                               lv_coord_t center_y, lv_coord_t radius,
                               uint32_t background_hex)
{
    lv_obj_t *circle = lv_obj_create(parent);
    lv_obj_set_pos(circle, center_x - radius, center_y - radius);
    lv_obj_set_size(circle, radius * 2, radius * 2);
    lv_obj_set_scrollable(circle, false);
    lv_obj_set_clickable(circle, false);
    lv_obj_set_style_bg_color(circle, lv_color_hex(background_hex),
                              LV_PART_MAIN);
    lv_obj_set_style_bg_opa(circle, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(circle, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(circle, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_pad_all(circle, 0, LV_PART_MAIN);
    lv_obj_set_style_shadow_width(circle, 0, LV_PART_MAIN);
    return circle;
}

static lv_obj_t *create_icon(lv_obj_t *parent, const lv_image_dsc_t *image,
                             lv_coord_t x, lv_coord_t y, uint32_t color_hex)
{
    lv_obj_t *icon = lv_image_create(parent);
    lv_image_set_src(icon, image);
    lv_obj_set_pos(icon, x, y);
    lv_obj_set_clickable(icon, false);
    lv_obj_set_style_image_recolor(icon, lv_color_hex(color_hex),
                                   LV_PART_MAIN);
    lv_obj_set_style_image_recolor_opa(icon, LV_OPA_COVER, LV_PART_MAIN);
    return icon;
}

static lv_obj_t *create_icon_tile(lv_obj_t *parent, const lv_image_dsc_t *image,
                                  lv_coord_t x, lv_coord_t y)
{
    lv_obj_t *tile = create_panel(parent, x, y, 76, 76,
                                  TAB5_UI_COLOR_SURFACE_TINT,
                                  TAB5_UI_COLOR_SURFACE_TINT, 22);
    lv_obj_set_clickable(tile, false);
    lv_obj_set_style_border_width(tile, 0, LV_PART_MAIN);
    (void)create_icon(tile, image, 14, 14, TAB5_UI_COLOR_ACCENT);
    return tile;
}

static void apply_page_background(lv_obj_t *view)
{
    lv_obj_set_style_bg_color(view, lv_color_hex(TAB5_UI_COLOR_BG_TOP),
                              LV_PART_MAIN);
    lv_obj_set_style_bg_grad_color(view, lv_color_hex(TAB5_UI_COLOR_BG_BOTTOM),
                                   LV_PART_MAIN);
    lv_obj_set_style_bg_grad_dir(view, LV_GRAD_DIR_VER, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(view, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(view, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(view, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(view, 0, LV_PART_MAIN);
}

static void set_view_background(lv_obj_t *view, lv_coord_t width,
                                lv_coord_t height)
{
    lv_obj_set_pos(view, 0, 0);
    lv_obj_set_size(view, width, height);
    lv_obj_set_scrollable(view, false);
    apply_page_background(view);
}

static const char *battery_symbol_for_percent(int percent)
{
    if (percent >= 88) {
        return LV_SYMBOL_BATTERY_FULL;
    }
    if (percent >= 63) {
        return LV_SYMBOL_BATTERY_3;
    }
    if (percent >= 38) {
        return LV_SYMBOL_BATTERY_2;
    }
    if (percent >= 13) {
        return LV_SYMBOL_BATTERY_1;
    }
    return LV_SYMBOL_BATTERY_EMPTY;
}

static void set_system_status_position(bool home)
{
    if (s_shell.system_status_panel == NULL) {
        return;
    }

    const lv_coord_t width = lv_obj_get_width(s_shell.root);
    lv_coord_t x = width - TAB5_UI_TOP_BAR_MARGIN -
                   TAB5_UI_TOP_STATUS_WIDTH;
    if (home) {
        x -= TAB5_UI_HOME_SETTINGS_SIZE + TAB5_UI_HOME_SETTINGS_GAP;
    }
    lv_obj_set_x(s_shell.system_status_panel, x);
}

static void create_system_status_panel(lv_coord_t width)
{
    const lv_coord_t x = width - TAB5_UI_TOP_BAR_MARGIN -
                          TAB5_UI_TOP_STATUS_WIDTH;
    lv_obj_t *panel = lv_obj_create(s_shell.root);
    lv_obj_set_pos(panel, x, 38);
    lv_obj_set_size(panel, TAB5_UI_TOP_STATUS_WIDTH, 52);
    lv_obj_set_scrollable(panel, false);
    lv_obj_set_clickable(panel, false);
    lv_obj_set_style_bg_opa(panel, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(panel, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(panel, 0, LV_PART_MAIN);
    lv_obj_set_style_shadow_width(panel, 0, LV_PART_MAIN);
    s_shell.system_status_panel = panel;

    s_shell.system_wifi_label = create_label(
        panel, LV_SYMBOL_WIFI, &lv_font_montserrat_28,
        lv_color_hex(TAB5_UI_COLOR_TEXT_SECONDARY));
    lv_obj_align(s_shell.system_wifi_label, LV_ALIGN_LEFT_MID, 34, 0);

    s_shell.system_wifi_off_label = create_label(
        panel, LV_SYMBOL_CLOSE, &lv_font_montserrat_14,
        lv_color_hex(TAB5_UI_COLOR_DANGER));
    lv_obj_set_pos(s_shell.system_wifi_off_label, 54, 6);

    s_shell.system_battery_label = create_label(
        panel, LV_SYMBOL_BATTERY_EMPTY " --", &lv_font_montserrat_28,
        lv_color_hex(TAB5_UI_COLOR_TEXT_SECONDARY));
    lv_obj_align(s_shell.system_battery_label, LV_ALIGN_LEFT_MID, 84, 0);
}

static void show_page(tab5_ui_page_t *page)
{
    if (page == NULL || page->shell == NULL) {
        return;
    }

    lv_obj_set_hidden(page->shell->home_view, true);
    lv_obj_set_hidden(page->view, false);
    set_system_status_position(false);
    lv_obj_update_layout(page->view);

    if (page->shell->module_selected_cb != NULL) {
        page->shell->module_selected_cb(page->module_id,
                                        true,
                                        page->shell->module_selected_user_data);
    }
}

static void show_module(lv_event_t *event)
{
    show_page(lv_event_get_user_data(event));
}

static void show_home(lv_event_t *event)
{
    tab5_ui_page_t *page = lv_event_get_user_data(event);
    if (page == NULL || page->shell == NULL) {
        return;
    }

    close_picture_fullscreen(page);
    lv_obj_set_hidden(page->view, true);
    if (page->wifi_keyboard != NULL) {
        lv_obj_set_hidden(page->wifi_keyboard, true);
    }
    page->wifi_input_target = NULL;
    page->wifi_caps_lock = false;
    if (page->wifi_password_textarea != NULL) {
        lv_textarea_set_text(page->wifi_password_textarea, "");
    }
    lv_obj_set_hidden(page->shell->home_view, false);
    set_system_status_position(true);

    if (page->shell->module_selected_cb != NULL) {
        page->shell->module_selected_cb(page->module_id, false,
                                        page->shell->module_selected_user_data);
    }
}

static tab5_ui_page_t *find_module_page(tab5_ui_module_id_t module)
{
    for (size_t i = 0; i < TAB5_UI_MODULE_COUNT; ++i) {
        if (s_shell.pages[i].module_id == module) {
            return &s_shell.pages[i];
        }
    }
    return NULL;
}

static void show_settings_page(lv_event_t *event)
{
    (void)event;
    tab5_ui_page_t *page = find_module_page(TAB5_UI_MODULE_SETTINGS);
    if (page != NULL) {
        show_page(page);
    }
}

static lv_obj_t *create_home_card(lv_obj_t *parent, lv_coord_t x,
                                  lv_coord_t y, lv_coord_t width,
                                  lv_coord_t height, tab5_ui_page_t *page)
{
    lv_obj_t *card = create_card_panel(parent, x, y, width, height,
                                       TAB5_UI_COLOR_SURFACE,
                                       TAB5_UI_COLOR_BORDER,
                                       TAB5_UI_CARD_RADIUS);
    lv_obj_set_clickable(card, true);
    lv_obj_set_style_bg_color(card,
                              lv_color_hex(TAB5_UI_COLOR_SURFACE_ALT),
                              LV_PART_MAIN | LV_STATE_PRESSED);
    lv_obj_set_style_border_color(card,
                                  lv_color_hex(TAB5_UI_COLOR_ACCENT),
                                  LV_PART_MAIN | LV_STATE_PRESSED);
    lv_obj_add_event_cb(card, show_module, LV_EVENT_CLICKED, page);
    return card;
}

static lv_obj_t *create_home_title(lv_obj_t *card, const char *title,
                                   lv_coord_t height)
{
    lv_obj_t *label = create_label(card, title, &tab5_ui_zh_28,
                                   lv_color_hex(TAB5_UI_COLOR_TEXT));
    lv_obj_set_pos(label, 36, height - 74);
    return label;
}

static void create_home_equalizer(lv_obj_t *card, lv_coord_t card_width,
                                  lv_coord_t card_height)
{
    static const lv_coord_t s_bar_heights[] = {42, 74, 102, 66, 88, 54, 36};
    const lv_coord_t bar_width = 12;
    const lv_coord_t bar_gap = 10;
    const size_t bar_count = sizeof(s_bar_heights) / sizeof(s_bar_heights[0]);
    const lv_coord_t total_width =
        (lv_coord_t)(bar_count * (bar_width + bar_gap) - bar_gap);
    const lv_coord_t start_x = card_width - 36 - total_width;
    const lv_coord_t baseline = card_height - 50;

    for (size_t i = 0; i < bar_count; ++i) {
        lv_obj_t *bar = lv_obj_create(card);
        lv_obj_set_pos(bar, start_x + (lv_coord_t)i * (bar_width + bar_gap),
                       baseline - s_bar_heights[i]);
        lv_obj_set_size(bar, bar_width, s_bar_heights[i]);
        lv_obj_set_scrollable(bar, false);
        lv_obj_set_clickable(bar, false);
        lv_obj_set_style_bg_color(bar,
                                  lv_color_hex(TAB5_UI_COLOR_ACCENT_TINT3),
                                  LV_PART_MAIN);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_border_width(bar, 0, LV_PART_MAIN);
        lv_obj_set_style_radius(bar, 7, LV_PART_MAIN);
        lv_obj_set_style_pad_all(bar, 0, LV_PART_MAIN);
        lv_obj_set_style_shadow_width(bar, 0, LV_PART_MAIN);
    }
}

static void create_home_view(lv_coord_t width, lv_coord_t height)
{
    lv_obj_t *home = lv_obj_create(s_shell.root);
    set_view_background(home, width, height);
    s_shell.home_view = home;

    for (size_t i = 0; i < TAB5_UI_MODULE_COUNT; ++i) {
        tab5_ui_page_t *page = &s_shell.pages[i];
        page->shell = &s_shell;
        page->title = s_modules[i].title;
        page->accent_hex = s_modules[i].accent_hex;
        page->module_id = s_modules[i].id;
    }

    lv_obj_t *brand = create_label(home, "TAB5", &tab5_ui_zh_28,
                                   lv_color_hex(TAB5_UI_COLOR_TEXT));
    lv_obj_set_style_text_letter_space(brand, 2, LV_PART_MAIN);
    lv_obj_set_pos(brand, 48, 47);

    const lv_coord_t top = 130;
    const lv_coord_t bottom_margin = 40;
    const lv_coord_t gap = 24;
    const lv_coord_t content_height = height - top - bottom_margin;
    const lv_coord_t left_width = 468;
    const lv_coord_t right_x = TAB5_UI_TOP_BAR_MARGIN + left_width + gap;
    const lv_coord_t right_width = width - TAB5_UI_TOP_BAR_MARGIN - right_x;
    const lv_coord_t top_row_height = 258;
    const lv_coord_t bottom_row_height =
        content_height - top_row_height - gap;
    const lv_coord_t music_width = 420;
    const lv_coord_t pictures_width = right_width - music_width - gap;

    tab5_ui_page_t *voice_page =
        find_module_page(TAB5_UI_MODULE_VOICE_ASSISTANT);
    tab5_ui_page_t *music_page = find_module_page(TAB5_UI_MODULE_MUSIC);
    tab5_ui_page_t *pictures_page = find_module_page(TAB5_UI_MODULE_PICTURES);
    tab5_ui_page_t *device_page =
        find_module_page(TAB5_UI_MODULE_DEVICE_CONTROL);

    /* Voice: the large feature card. */
    lv_obj_t *voice = create_home_card(home, TAB5_UI_TOP_BAR_MARGIN, top,
                                       left_width, content_height, voice_page);
    lv_obj_t *voice_brand = create_label(voice, TAB5_UI_HOME_VOICE_BRAND,
                                         &tab5_ui_zh_22,
                                         lv_color_hex(TAB5_UI_COLOR_ACCENT));
    lv_obj_set_pos(voice_brand, 40, 40);
    const lv_coord_t orb_cx = left_width / 2;
    const lv_coord_t orb_cy = 276;
    (void)create_circle(voice, orb_cx, orb_cy, 128,
                        TAB5_UI_COLOR_SURFACE_TINT);
    (void)create_circle(voice, orb_cx, orb_cy, 104,
                        TAB5_UI_COLOR_ACCENT_TINT);
    (void)create_circle(voice, orb_cx, orb_cy, 80, TAB5_UI_COLOR_ACCENT);
    (void)create_icon(voice, &tab5_ui_icon_mic, orb_cx - 32, orb_cy - 48,
                      TAB5_UI_COLOR_SURFACE);
    lv_obj_t *voice_title = create_label(voice, voice_page->title,
                                          &tab5_ui_zh_28,
                                          lv_color_hex(TAB5_UI_COLOR_TEXT));
    lv_obj_set_pos(voice_title, 40, content_height - 74);

    /* Music: the wider card in the top-right row. */
    lv_obj_t *music = create_home_card(home, right_x, top, music_width,
                                       top_row_height, music_page);
    (void)create_icon_tile(music, &tab5_ui_icon_music, 36, 34);
    create_home_equalizer(music, music_width, top_row_height);
    (void)create_home_title(music, music_page->title, top_row_height);

    /* Pictures: the narrow card beside Music. */
    lv_obj_t *pictures = create_home_card(home, right_x + music_width + gap,
                                          top, pictures_width, top_row_height,
                                          pictures_page);
    (void)create_icon_tile(pictures, &tab5_ui_icon_picture, 36, 34);
    (void)create_home_title(pictures, pictures_page->title, top_row_height);

    /* Device control: a wide banner under Music and Pictures. */
    lv_obj_t *device = create_home_card(home, right_x,
                                        top + top_row_height + gap,
                                        right_width, bottom_row_height,
                                        device_page);
    (void)create_icon_tile(device, &tab5_ui_icon_robot, 36, 34);
    (void)create_icon(device, &tab5_ui_icon_robot_large,
                      right_width - 112 - 64, bottom_row_height / 2 - 2 - 64,
                      TAB5_UI_COLOR_DECOR);
    (void)create_home_title(device, device_page->title, bottom_row_height);

    /* Settings is a compact button in the top bar, not a full card. */
    lv_obj_t *settings = create_card_panel(
        home, width - TAB5_UI_TOP_BAR_MARGIN - TAB5_UI_HOME_SETTINGS_SIZE,
        38, TAB5_UI_HOME_SETTINGS_SIZE, TAB5_UI_HOME_SETTINGS_SIZE,
        TAB5_UI_COLOR_SURFACE, TAB5_UI_COLOR_BORDER, TAB5_UI_SMALL_RADIUS);
    lv_obj_set_clickable(settings, true);
    lv_obj_set_style_bg_color(settings,
                              lv_color_hex(TAB5_UI_COLOR_SURFACE_ALT),
                              LV_PART_MAIN | LV_STATE_PRESSED);
    lv_obj_set_style_border_color(settings,
                                  lv_color_hex(TAB5_UI_COLOR_ACCENT),
                                  LV_PART_MAIN | LV_STATE_PRESSED);
    lv_obj_add_event_cb(settings, show_settings_page, LV_EVENT_CLICKED, NULL);
    (void)create_icon(settings, &tab5_ui_icon_gear, 10, 10,
                      TAB5_UI_COLOR_ACCENT);
}

static void create_back_button(lv_obj_t *parent, tab5_ui_page_t *page)
{
    lv_obj_t *button = create_card_panel(parent, 48, 36, 56, 56,
                                         TAB5_UI_COLOR_SURFACE,
                                         TAB5_UI_COLOR_BORDER,
                                         TAB5_UI_SMALL_RADIUS);
    lv_obj_set_clickable(button, true);
    lv_obj_set_style_bg_color(button,
                              lv_color_hex(TAB5_UI_COLOR_SURFACE_ALT),
                              LV_PART_MAIN | LV_STATE_PRESSED);
    lv_obj_set_style_border_color(button,
                                  lv_color_hex(TAB5_UI_COLOR_ACCENT),
                                  LV_PART_MAIN | LV_STATE_PRESSED);
    lv_obj_add_event_cb(button, show_home, LV_EVENT_CLICKED, page);

    lv_obj_t *arrow = create_label(button, LV_SYMBOL_LEFT,
                                   &lv_font_montserrat_28,
                                   lv_color_hex(TAB5_UI_COLOR_ACCENT));
    lv_obj_center(arrow);
}

static void dispatch_media_action(lv_event_t *event)
{
    tab5_ui_media_event_context_t *context = lv_event_get_user_data(event);
    if (context == NULL || context->page == NULL ||
        context->page->shell == NULL) {
        return;
    }

    tab5_ui_shell_state_t *shell = context->page->shell;
    if (shell->media_event_cb != NULL) {
        shell->media_event_cb(context->page->module_id, context->action,
                              context->token, shell->media_event_user_data);
    }
}

static void dispatch_media_item(lv_event_t *event)
{
    tab5_ui_media_item_context_t *context = lv_event_get_user_data(event);
    if (context == NULL || context->page == NULL ||
        context->page->shell == NULL) {
        return;
    }

    tab5_ui_shell_state_t *shell = context->page->shell;
    if (shell->media_event_cb != NULL) {
        shell->media_event_cb(context->page->module_id,
                              TAB5_UI_MEDIA_ACTION_SELECT_ITEM,
                              context->token, shell->media_event_user_data);
    }
}

static void dispatch_voice_action(lv_event_t *event)
{
    tab5_ui_voice_action_context_t *context = lv_event_get_user_data(event);
    if (context == NULL || context->page == NULL ||
        context->page->shell == NULL) {
        return;
    }

    tab5_ui_shell_state_t *shell = context->page->shell;
    if (shell->voice_action_cb != NULL) {
        shell->voice_action_cb(context->action,
                               shell->voice_action_user_data);
    }
}

static void dispatch_robot_action(lv_event_t *event)
{
    tab5_ui_robot_action_context_t *context = lv_event_get_user_data(event);
    if (context == NULL || context->page == NULL ||
        context->page->shell == NULL) {
        return;
    }

    tab5_ui_shell_state_t *shell = context->page->shell;
    if (shell->robot_action_cb != NULL) {
        shell->robot_action_cb(context->action, context->action_id,
                               shell->robot_action_user_data);
    }
}

static void dispatch_brightness_changed(lv_event_t *event)
{
    tab5_ui_page_t *page = lv_event_get_user_data(event);
    if (page == NULL || page->shell == NULL ||
        page->brightness_programmatic_update ||
        page->brightness_slider == NULL) {
        return;
    }

    const int percent = (int)lv_slider_get_value(page->brightness_slider);
    if (page->shell->brightness_changed_cb != NULL) {
        page->shell->brightness_changed_cb(
            percent, page->shell->brightness_changed_user_data);
    }
}

static lv_obj_t *create_voice_action_button(
    lv_obj_t *parent, lv_coord_t x, lv_coord_t y, const char *text,
    tab5_ui_page_t *page, size_t index, tab5_ui_voice_action_t action)
{
    const bool primary = action == TAB5_UI_VOICE_ACTION_START_LISTENING;
    const bool danger = action == TAB5_UI_VOICE_ACTION_STOP_LISTENING;
    const uint32_t background_hex =
        primary ? TAB5_UI_COLOR_ACCENT : TAB5_UI_COLOR_SURFACE;
    const uint32_t border_hex = primary ? TAB5_UI_COLOR_ACCENT
        : (danger ? TAB5_UI_COLOR_DANGER_BORDER : TAB5_UI_COLOR_BORDER_STRONG);
    const uint32_t text_hex = primary ? TAB5_UI_COLOR_SURFACE
        : (danger ? TAB5_UI_COLOR_DANGER : TAB5_UI_COLOR_TEXT);
    lv_obj_t *button = create_panel(parent, x, y, 224, 64,
                                    background_hex, border_hex, 16);
    lv_obj_set_clickable(button, true);
    lv_obj_set_style_bg_color(button,
                              lv_color_hex(primary
                                               ? TAB5_UI_COLOR_ACCENT_PRESSED
                                               : TAB5_UI_COLOR_PRESSED),
                              LV_PART_MAIN | LV_STATE_PRESSED);
    lv_obj_set_style_border_color(button,
                                  lv_color_hex(danger
                                                   ? TAB5_UI_COLOR_DANGER
                                                   : TAB5_UI_COLOR_ACCENT),
                                  LV_PART_MAIN | LV_STATE_PRESSED);

    tab5_ui_voice_action_context_t *context =
        &page->voice_action_contexts[index];
    context->page = page;
    context->action = action;
    lv_obj_add_event_cb(button, dispatch_voice_action, LV_EVENT_CLICKED,
                        context);

    lv_obj_t *label = create_label(button, text, &tab5_ui_zh_28,
                                   lv_color_hex(text_hex));
    lv_obj_center(label);
    return button;
}

static void create_voice_page_content(tab5_ui_page_t *page, lv_obj_t *parent,
                                      lv_coord_t width, lv_coord_t height)
{
#if CONFIG_TAB5_HMI_LANG_ZH_CN
    const char *waiting_text = "进入后自动连接小智";
    const char *reactivate_text = "重新激活";
    const char *start_text = "开始聆听";
    const char *stop_text = "停止并发送";
#else
    const char *waiting_text = "Xiaozhi auto-connects when opened";
    const char *reactivate_text = "REACTIVATE";
    const char *start_text = "START LISTENING";
    const char *stop_text = "STOP AND SEND";
#endif
    page->status_label = create_label(parent, waiting_text, &tab5_ui_zh_28,
                                      lv_color_hex(TAB5_UI_COLOR_TEXT));
    lv_obj_set_width(page->status_label, width - 120);
    lv_label_set_long_mode(page->status_label, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_text_align(page->status_label, LV_TEXT_ALIGN_CENTER,
                                LV_PART_MAIN);
    lv_obj_align(page->status_label, LV_ALIGN_CENTER, 0, -54);

    const lv_coord_t button_y = height / 2 + 74;
    const lv_coord_t button_gap = 24;
    const lv_coord_t button_width = 224;
    const lv_coord_t buttons_width = button_width * 3 + button_gap * 2;
    const lv_coord_t button_x = (width - buttons_width) / 2;
    (void)create_voice_action_button(
        parent, button_x, button_y, reactivate_text, page, 0,
        TAB5_UI_VOICE_ACTION_REACTIVATE);
    (void)create_voice_action_button(
        parent, button_x + button_width + button_gap, button_y,
        start_text, page, 1, TAB5_UI_VOICE_ACTION_START_LISTENING);
    (void)create_voice_action_button(
        parent, button_x + (button_width + button_gap) * 2, button_y,
        stop_text, page, 2, TAB5_UI_VOICE_ACTION_STOP_LISTENING);
}

typedef struct {
    int action_id;
    const char *label;
} tab5_ui_robot_action_preset_t;

#if CONFIG_TAB5_HMI_LANG_ZH_CN
static const tab5_ui_robot_action_preset_t s_robot_action_presets[] = {
    {9, "挥手"},      {10, "鞠躬"},     {7, "俯卧撑"},
    {16, "下蹲"},     {50, "扭腰"},     {150, "街舞"},
    {17, "大鹏展翅"}, {57, "左勾拳"},   {55, "左脚射门"},
    {8, "仰卧起坐"},  {49, "原地踏步"}, {103, "体操"},
};
#else
static const tab5_ui_robot_action_preset_t s_robot_action_presets[] = {
    {9, "Wave"},   {10, "Bow"},    {7, "Pushup"},
    {16, "Squat"}, {50, "Twist"},  {150, "Dance"},
    {17, "Stretch"}, {57, "Punch"}, {55, "Kick"},
    {8, "Situp"},  {49, "March"},  {103, "Gym"},
};
#endif

static lv_obj_t *create_robot_button(
    lv_obj_t *parent, lv_coord_t x, lv_coord_t y, lv_coord_t width,
    lv_coord_t height, const char *text, tab5_ui_page_t *page,
    size_t slot, tab5_ui_robot_action_t action, int action_id,
    uint32_t background_hex, uint32_t border_hex, uint32_t text_hex)
{
    lv_obj_t *button = create_panel(parent, x, y, width, height,
                                    background_hex, border_hex, 16);
    lv_obj_set_clickable(button, true);
    lv_obj_set_style_bg_color(button,
                              lv_color_hex(TAB5_UI_COLOR_PRESSED),
                              LV_PART_MAIN | LV_STATE_PRESSED);
    lv_obj_set_style_border_color(button,
                                  lv_color_hex(TAB5_UI_COLOR_ACCENT),
                                  LV_PART_MAIN | LV_STATE_PRESSED);

    tab5_ui_robot_action_context_t *context =
        &page->shell->robot_action_contexts[slot];
    context->page = page;
    context->action = action;
    context->action_id = action_id;
    lv_obj_add_event_cb(button, dispatch_robot_action, LV_EVENT_CLICKED,
                        context);

    lv_obj_t *label = create_label(button, text, &tab5_ui_zh_28,
                                   lv_color_hex(text_hex));
    lv_obj_center(label);
    return button;
}

static void create_device_control_content(tab5_ui_page_t *page,
                                          lv_obj_t *parent,
                                          lv_coord_t width,
                                          lv_coord_t height)
{
    (void)height;
#if CONFIG_TAB5_HMI_LANG_ZH_CN
    const char *initial_status = "机器人未探测";
    const char *probe_text = "探测";
    const char *move_text = "移动";
    const char *stop_text = "停止";
    const char *forward_text = "前进";
    const char *back_text = "后退";
    const char *left_text = "左转";
    const char *right_text = "右转";
#else
    const char *initial_status = "ROBOT NOT PROBED";
    const char *probe_text = "PING";
    const char *move_text = "MOVE";
    const char *stop_text = "STOP";
    const char *forward_text = "FWD";
    const char *back_text = "BACK";
    const char *left_text = "LEFT";
    const char *right_text = "RIGHT";
#endif

    const lv_coord_t probe_width = 188;
    const lv_coord_t probe_x = width - 24 - probe_width;
    page->status_label = create_label(parent, initial_status, &tab5_ui_zh_28,
                                      lv_color_hex(TAB5_UI_COLOR_TEXT_SECONDARY));
    lv_obj_set_pos(page->status_label, 24, 20);
    lv_obj_set_width(page->status_label, probe_x - 24 - 16);
    lv_label_set_long_mode(page->status_label, LV_LABEL_LONG_MODE_DOTS);

    (void)create_robot_button(parent, probe_x, 12, probe_width, 44,
                              probe_text, page, 0, TAB5_UI_ROBOT_ACTION_PROBE,
                              -1, TAB5_UI_COLOR_SURFACE,
                              TAB5_UI_COLOR_BORDER_STRONG,
                              TAB5_UI_COLOR_TEXT);

    const lv_coord_t dpad_cell_width = 128;
    const lv_coord_t dpad_cell_height = 96;
    const lv_coord_t dpad_gap = 6;
    const lv_coord_t dpad_x = 24;
    const lv_coord_t dpad_y = 64;
    const lv_coord_t dpad_step_x = dpad_cell_width + dpad_gap;
    const lv_coord_t dpad_step_y = dpad_cell_height + dpad_gap;
    const lv_coord_t dpad_width = dpad_cell_width * 3 + dpad_gap * 2;

    (void)create_robot_button(parent, dpad_x + dpad_step_x, dpad_y,
                              dpad_cell_width, dpad_cell_height, forward_text,
                              page, 1, TAB5_UI_ROBOT_ACTION_SEND, 21,
                              TAB5_UI_COLOR_SURFACE_ALT,
                              TAB5_UI_COLOR_BORDER, TAB5_UI_COLOR_TEXT);
    (void)create_robot_button(parent, dpad_x, dpad_y + dpad_step_y,
                              dpad_cell_width, dpad_cell_height, left_text,
                              page, 2, TAB5_UI_ROBOT_ACTION_SEND, 34,
                              TAB5_UI_COLOR_SURFACE_ALT,
                              TAB5_UI_COLOR_BORDER, TAB5_UI_COLOR_TEXT);
    (void)create_robot_button(parent, dpad_x + dpad_step_x * 2,
                              dpad_y + dpad_step_y, dpad_cell_width,
                              dpad_cell_height, right_text, page, 3,
                              TAB5_UI_ROBOT_ACTION_SEND, 35,
                              TAB5_UI_COLOR_SURFACE_ALT,
                              TAB5_UI_COLOR_BORDER, TAB5_UI_COLOR_TEXT);
    (void)create_robot_button(parent, dpad_x + dpad_step_x,
                              dpad_y + dpad_step_y * 2, dpad_cell_width,
                              dpad_cell_height, back_text, page, 4,
                              TAB5_UI_ROBOT_ACTION_SEND, 22,
                              TAB5_UI_COLOR_SURFACE_ALT,
                              TAB5_UI_COLOR_BORDER, TAB5_UI_COLOR_TEXT);

    lv_obj_t *center = create_panel(parent, dpad_x + dpad_step_x,
                                    dpad_y + dpad_step_y, dpad_cell_width,
                                    dpad_cell_height,
                                    TAB5_UI_COLOR_SURFACE_TINT,
                                    TAB5_UI_COLOR_SURFACE_TINT, 16);
    lv_obj_t *center_label = create_label(center, move_text, &tab5_ui_zh_28,
                                          lv_color_hex(TAB5_UI_COLOR_TEXT_MUTED));
    lv_obj_center(center_label);

    const lv_coord_t stop_y = dpad_y + dpad_step_y * 3;
    (void)create_robot_button(parent, dpad_x, stop_y, dpad_width, 44,
                              stop_text, page, 5, TAB5_UI_ROBOT_ACTION_SEND,
                              19, TAB5_UI_COLOR_DANGER_BG,
                              TAB5_UI_COLOR_DANGER_BORDER,
                              TAB5_UI_COLOR_DANGER);

    const lv_coord_t action_x0 = dpad_x + dpad_width + 20;
    const lv_coord_t action_y0 = 64;
    const lv_coord_t action_gap_x = 12;
    const lv_coord_t action_gap_y = 12;
    const lv_coord_t action_width =
        (width - action_x0 - 24 - action_gap_x * 2) / 3;
    const lv_coord_t action_height = 68;
    const size_t action_count =
        sizeof(s_robot_action_presets) / sizeof(s_robot_action_presets[0]);
    for (size_t i = 0; i < action_count; ++i) {
        const lv_coord_t x =
            action_x0 + (lv_coord_t)(i % 3) * (action_width + action_gap_x);
        const lv_coord_t y =
            action_y0 + (lv_coord_t)(i / 3) * (action_height + action_gap_y);
        (void)create_robot_button(parent, x, y, action_width, action_height,
                                  s_robot_action_presets[i].label, page, 6 + i,
                                  TAB5_UI_ROBOT_ACTION_SEND,
                                  s_robot_action_presets[i].action_id,
                                  TAB5_UI_COLOR_SURFACE_ALT,
                                  TAB5_UI_COLOR_BORDER,
                                  TAB5_UI_COLOR_TEXT);
    }

    ESP_LOGI(TAG,
             "ROBOT_PAGE_LAYOUT actions=%u dpad=%d,%d dpad_cell=%dx%d action=%dx%d status_width=%d",
             (unsigned)action_count, (int)dpad_x, (int)dpad_y,
             (int)dpad_cell_width, (int)dpad_cell_height,
             (int)action_width, (int)action_height,
             (int)(probe_x - 24 - 16));
}

static void style_media_toggle_button(lv_obj_t *button, bool active)
{
    if (button == NULL) {
        return;
    }
    lv_obj_set_style_bg_color(button,
                              lv_color_hex(active ? TAB5_UI_COLOR_ACCENT
                                                  : TAB5_UI_COLOR_SURFACE_ALT),
                              LV_PART_MAIN);
    lv_obj_set_style_border_color(button,
                                  lv_color_hex(active ? TAB5_UI_COLOR_ACCENT
                                                      : TAB5_UI_COLOR_BORDER),
                                  LV_PART_MAIN);
    lv_obj_set_style_bg_color(
        button,
        lv_color_hex(active ? TAB5_UI_COLOR_ACCENT_PRESSED
                            : TAB5_UI_COLOR_PRESSED),
        LV_PART_MAIN | LV_STATE_PRESSED);
    lv_obj_t *label = lv_obj_get_child(button, 0);
    if (label != NULL) {
        lv_obj_set_style_text_color(
            label,
            lv_color_hex(active ? TAB5_UI_COLOR_SURFACE : TAB5_UI_COLOR_TEXT),
            LV_PART_MAIN);
    }
}

static lv_obj_t *create_media_button(lv_obj_t *parent, lv_coord_t x,
                                     lv_coord_t y, lv_coord_t width,
                                     const char *text,
                                     tab5_ui_page_t *page,
                                     size_t context_index,
                                     tab5_ui_media_action_t action,
                                     const lv_font_t *font, bool active)
{
    const bool primary = action == TAB5_UI_MEDIA_ACTION_REFRESH;
    lv_obj_t *button = create_panel(parent, x, y, width, 48,
                                    primary ? TAB5_UI_COLOR_ACCENT
                                            : TAB5_UI_COLOR_SURFACE_ALT,
                                    primary ? TAB5_UI_COLOR_ACCENT
                                            : TAB5_UI_COLOR_BORDER, 14);
    lv_obj_set_clickable(button, true);
    lv_obj_set_style_bg_color(button,
                              lv_color_hex(primary
                                               ? TAB5_UI_COLOR_ACCENT_PRESSED
                                               : TAB5_UI_COLOR_PRESSED),
                              LV_PART_MAIN | LV_STATE_PRESSED);
    lv_obj_set_style_border_color(button, lv_color_hex(TAB5_UI_COLOR_ACCENT),
                                  LV_PART_MAIN | LV_STATE_PRESSED);

    tab5_ui_media_event_context_t *context =
        &page->action_contexts[context_index];
    context->page = page;
    context->action = action;
    context->token = 0;
    lv_obj_add_event_cb(button, dispatch_media_action, LV_EVENT_CLICKED,
                        context);

    lv_obj_t *label = create_label(button, text,
                                   font != NULL ? font : &tab5_ui_zh_28,
                                   lv_color_hex(primary
                                                    ? TAB5_UI_COLOR_SURFACE
                                                    : TAB5_UI_COLOR_TEXT));
    lv_obj_center(label);
    if (active) {
        style_media_toggle_button(button, true);
    }
    return button;
}

static uint32_t decode_utf8_codepoint(const unsigned char *text,
                                      size_t available, size_t *sequence_len)
{
    const unsigned char lead = text[0];
    if (lead < 0x80) {
        *sequence_len = 1;
        return lead;
    }

    size_t length;
    uint32_t codepoint;
    if ((lead & 0xE0) == 0xC0) {
        length = 2;
        codepoint = lead & 0x1F;
    } else if ((lead & 0xF0) == 0xE0) {
        length = 3;
        codepoint = lead & 0x0F;
    } else if ((lead & 0xF8) == 0xF0) {
        length = 4;
        codepoint = lead & 0x07;
    } else {
        *sequence_len = 1;
        return UINT32_MAX;
    }

    if (available < length) {
        *sequence_len = 1;
        return UINT32_MAX;
    }
    for (size_t i = 1; i < length; ++i) {
        if ((text[i] & 0xC0) != 0x80) {
            *sequence_len = 1;
            return UINT32_MAX;
        }
        codepoint = (codepoint << 6) | (text[i] & 0x3F);
    }

    *sequence_len = length;
    return codepoint;
}

static size_t utf8_character_count(const char *text)
{
    if (text == NULL) {
        return 0;
    }

    const size_t byte_count = strlen(text);
    size_t offset = 0;
    size_t character_count = 0;
    while (offset < byte_count) {
        size_t sequence_len = 1;
        (void)decode_utf8_codepoint((const unsigned char *)&text[offset],
                                    byte_count - offset, &sequence_len);
        offset += sequence_len;
        ++character_count;
    }
    return character_count;
}

static void set_label_text_with_glyph_fallback(lv_obj_t *label,
                                               const char *text)
{
    char safe_text[TAB5_UI_MEDIA_LABEL_MAX];
    size_t source_offset = 0;
    size_t output_offset = 0;

    if (text == NULL) {
        lv_label_set_text(label, "");
        return;
    }

    while (text[source_offset] != '\0' &&
           output_offset + 4 < sizeof(safe_text)) {
        size_t sequence_len = 1;
        const uint32_t codepoint = decode_utf8_codepoint(
            (const unsigned char *)&text[source_offset],
            strlen(&text[source_offset]), &sequence_len);
        lv_font_glyph_dsc_t glyph;
        const lv_font_t *font =
            lv_obj_get_style_text_font(label, LV_PART_MAIN);
        const bool supported = codepoint != UINT32_MAX && font != NULL &&
            lv_font_get_glyph_dsc(font, &glyph, codepoint, 0);

        if (supported) {
            memcpy(&safe_text[output_offset], &text[source_offset], sequence_len);
            output_offset += sequence_len;
        } else {
            if (codepoint == 0x8F93U) {
                ESP_LOGE(TAG, "UI_FONT_GLYPH_MISSING codepoint=U+8F93");
            }
            safe_text[output_offset++] = '?';
        }
        source_offset += sequence_len;
    }
    safe_text[output_offset] = '\0';
    lv_label_set_text(label, safe_text);
}

static void dispatch_wifi_action(lv_event_t *event)
{
    tab5_ui_wifi_action_context_t *context = lv_event_get_user_data(event);
    if (context == NULL || context->page == NULL ||
        context->page->shell == NULL) {
        return;
    }

    tab5_ui_page_t *page = context->page;
    tab5_ui_shell_state_t *shell = page->shell;
    if (shell->wifi_action_cb != NULL) {
        const char *ssid = page->wifi_ssid_textarea != NULL
                               ? lv_textarea_get_text(page->wifi_ssid_textarea)
                               : "";
        const char *password = page->wifi_password_textarea != NULL
                                  ? lv_textarea_get_text(page->wifi_password_textarea)
                                  : "";
        const bool remember = page->wifi_remember_checkbox != NULL &&
                              lv_obj_has_state(page->wifi_remember_checkbox,
                                               LV_STATE_CHECKED);
        ESP_LOGI(TAG, "WIFI_ACTION action=%d ssid_len=%u password_len=%u remember=%d",
                 (int)context->action, (unsigned)strnlen(ssid, 33),
                 (unsigned)strnlen(password, 65), remember);
        shell->wifi_action_cb(context->action, ssid, password, remember,
                              shell->wifi_action_user_data);
    }

    if (page->wifi_keyboard != NULL) {
        lv_obj_set_hidden(page->wifi_keyboard, true);
    }
    page->wifi_input_target = NULL;
}

static void open_wifi_keyboard(tab5_ui_page_t *page, lv_obj_t *textarea);

static void select_wifi_access_point(lv_event_t *event)
{
    tab5_ui_wifi_ap_context_t *context = lv_event_get_user_data(event);
    if (context == NULL || context->page == NULL ||
        context->index >= TAB5_UI_WIFI_MAX_ACCESS_POINTS) {
        return;
    }

    tab5_ui_page_t *page = context->page;
    const char *ssid = page->wifi_access_point_ssids[context->index];
    const size_t ssid_length = strnlen(ssid, TAB5_UI_WIFI_SSID_MAX_LEN + 1U);
    if (page->wifi_ssid_textarea != NULL) {
        const char *previous_ssid =
            lv_textarea_get_text(page->wifi_ssid_textarea);
        if (previous_ssid == NULL || strcmp(previous_ssid, ssid) != 0) {
            if (page->wifi_password_textarea != NULL) {
                lv_textarea_set_text(page->wifi_password_textarea, "");
            }
        }
        lv_textarea_set_text(page->wifi_ssid_textarea, ssid);
    }

    const bool secured = page->wifi_access_points[context->index].secured;
    ESP_LOGI(TAG, "WIFI_AP_SELECTED index=%u ssid_len=%u secured=%d target=%s",
             (unsigned)context->index, (unsigned)ssid_length, secured,
             secured ? "password" : "none");
    if (secured && page->wifi_password_textarea != NULL &&
        page->wifi_keyboard != NULL) {
        lv_textarea_set_cursor_pos(page->wifi_password_textarea,
                                   LV_TEXTAREA_CURSOR_LAST);
        open_wifi_keyboard(page, page->wifi_password_textarea);
#if CONFIG_TAB5_HMI_LANG_ZH_CN
        set_label_text_with_glyph_fallback(page->status_label,
                                           "已选择网络，请输入密码");
#else
        set_label_text_with_glyph_fallback(page->status_label,
                                           "NETWORK SELECTED; ENTER PASSWORD");
#endif
    } else if (page->wifi_keyboard != NULL) {
        lv_obj_set_hidden(page->wifi_keyboard, true);
        page->wifi_input_target = NULL;
#if CONFIG_TAB5_HMI_LANG_ZH_CN
        set_label_text_with_glyph_fallback(page->status_label,
                                           "已选择开放网络，可直接连接");
#else
        set_label_text_with_glyph_fallback(page->status_label,
                                           "OPEN NETWORK SELECTED; READY TO CONNECT");
#endif
    }
}

static void update_wifi_password_feedback(lv_event_t *event)
{
    tab5_ui_page_t *page = lv_event_get_user_data(event);
    if (page == NULL || page->wifi_password_textarea == NULL ||
        page->status_label == NULL) {
        return;
    }

    const char *password = lv_textarea_get_text(page->wifi_password_textarea);
    const size_t password_bytes = password != NULL ? strlen(password) : 0;
    const size_t password_characters = utf8_character_count(password);
    ESP_LOGI(TAG, "WIFI_PASSWORD_INPUT characters=%u bytes=%u",
             (unsigned)password_characters, (unsigned)password_bytes);
#if CONFIG_TAB5_HMI_LANG_ZH_CN
    char status[48];
    if (password_characters == 0) {
        (void)snprintf(status, sizeof(status), "请输入密码");
    } else {
        (void)snprintf(status, sizeof(status), "已输入密码：%u 位",
                       (unsigned)password_characters);
    }
#else
    char status[48];
    (void)snprintf(status, sizeof(status), "PASSWORD LENGTH: %u",
                   (unsigned)password_characters);
#endif
    set_label_text_with_glyph_fallback(page->status_label, status);
}

static void open_wifi_keyboard(tab5_ui_page_t *page, lv_obj_t *textarea)
{
    if (page == NULL || page->wifi_keyboard == NULL || textarea == NULL) {
        return;
    }
    page->wifi_input_target = textarea;

    /* The top layer uses display coordinates that are transformed differently
     * from the rotated page tree. Keep the fallback keyboard in the settings
     * page's coordinate space so its hit area and rendered area match. */
    const lv_coord_t screen_width = lv_obj_get_width(page->view);
    const lv_coord_t screen_height = lv_obj_get_height(page->view);
    const lv_coord_t keyboard_height = screen_height >= 640
                                          ? 244
                                          : screen_height / 3;

    lv_keyboard_set_textarea(page->wifi_keyboard, textarea);
    lv_obj_set_align(page->wifi_keyboard, LV_ALIGN_TOP_LEFT);
    lv_obj_set_hidden(page->wifi_keyboard, false);
    const lv_coord_t keyboard_x = 32;
    const lv_coord_t keyboard_y = screen_height - keyboard_height - 16;
    lv_obj_set_pos(page->wifi_keyboard, keyboard_x, keyboard_y);
    lv_obj_set_size(page->wifi_keyboard, screen_width - 64,
                    keyboard_height);
    lv_obj_move_foreground(page->wifi_keyboard);
    lv_obj_update_layout(page->view);

    lv_area_t area;
    lv_area_t parent_area;
    lv_area_t view_area;
    lv_obj_get_coords(page->wifi_keyboard, &area);
    lv_obj_t *keyboard_parent = lv_obj_get_parent(page->wifi_keyboard);
    lv_obj_get_coords(keyboard_parent, &parent_area);
    lv_obj_get_coords(page->view, &view_area);
    ESP_LOGI(TAG,
             "WIFI_KEYBOARD_OPEN target=%s visible=%d self_hidden=%d parent_hidden=%d request=%d,%d actual=%d,%d size=%dx%d area=%d,%d..%d,%d style_xy=%d,%d align=%d translate_xy=%d,%d parent_scroll=%d,%d parent=%d,%d..%d,%d view_visible=%d view=%d,%d..%d,%d rotation=%d logical=%dx%d",
             textarea == page->wifi_password_textarea ? "password" : "ssid",
             lv_obj_is_visible(page->wifi_keyboard),
             lv_obj_is_hidden(page->wifi_keyboard),
             keyboard_parent != NULL && lv_obj_is_hidden(keyboard_parent),
             (int)keyboard_x, (int)keyboard_y,
             (int)lv_obj_get_x(page->wifi_keyboard),
             (int)lv_obj_get_y(page->wifi_keyboard),
             (int)lv_obj_get_width(page->wifi_keyboard),
             (int)lv_obj_get_height(page->wifi_keyboard),
             (int)area.x1, (int)area.y1, (int)area.x2, (int)area.y2,
             (int)lv_obj_get_style_x(page->wifi_keyboard, LV_PART_MAIN),
             (int)lv_obj_get_style_y(page->wifi_keyboard, LV_PART_MAIN),
             (int)lv_obj_get_style_align(page->wifi_keyboard, LV_PART_MAIN),
             (int)lv_obj_get_style_translate_x(page->wifi_keyboard,
                                               LV_PART_MAIN),
             (int)lv_obj_get_style_translate_y(page->wifi_keyboard,
                                               LV_PART_MAIN),
             (int)lv_obj_get_scroll_x(keyboard_parent),
             (int)lv_obj_get_scroll_y(keyboard_parent),
             (int)parent_area.x1, (int)parent_area.y1,
             (int)parent_area.x2, (int)parent_area.y2,
             lv_obj_is_visible(page->view),
             (int)view_area.x1, (int)view_area.y1,
             (int)view_area.x2, (int)view_area.y2,
             (int)lv_display_get_rotation(lv_display_get_default()),
             (int)lv_display_get_horizontal_resolution(
                 lv_display_get_default()),
             (int)lv_display_get_vertical_resolution(
                 lv_display_get_default()));
}

static void show_wifi_keyboard(lv_event_t *event)
{
    tab5_ui_page_t *page = lv_event_get_user_data(event);
    lv_obj_t *textarea = lv_event_get_target(event);
    open_wifi_keyboard(page, textarea);
}

static void hide_wifi_keyboard(lv_event_t *event)
{
    tab5_ui_page_t *page = lv_event_get_user_data(event);
    if (page != NULL && page->wifi_keyboard != NULL) {
        lv_obj_set_hidden(page->wifi_keyboard, true);
    }
}

static void ready_wifi_keyboard(lv_event_t *event)
{
    tab5_ui_page_t *page = lv_event_get_user_data(event);
    if (page == NULL) {
        return;
    }

    if (page->wifi_input_target == page->wifi_ssid_textarea &&
        page->wifi_password_textarea != NULL) {
        open_wifi_keyboard(page, page->wifi_password_textarea);
    } else if (page->wifi_input_target == page->wifi_password_textarea &&
               page->wifi_connect_button != NULL) {
        lv_obj_send_event(page->wifi_connect_button, LV_EVENT_CLICKED, NULL);
    } else {
        hide_wifi_keyboard(event);
    }
}

static lv_obj_t *create_wifi_button(lv_obj_t *parent, lv_coord_t x,
                                    lv_coord_t y, lv_coord_t width,
                                    lv_coord_t height, const char *text,
                                    tab5_ui_page_t *page, size_t slot,
                                    tab5_ui_wifi_action_t action)
{
    const bool primary = action == TAB5_UI_WIFI_ACTION_CONNECT;
    const bool quiet = action == TAB5_UI_WIFI_ACTION_CLEAR_SAVED ||
                       action == TAB5_UI_WIFI_ACTION_DIAGNOSTICS;
    lv_obj_t *button = create_panel(
        parent, x, y, width, height,
        primary ? TAB5_UI_COLOR_ACCENT
                : (quiet ? TAB5_UI_COLOR_SURFACE
                         : TAB5_UI_COLOR_SURFACE_ALT),
        primary ? TAB5_UI_COLOR_ACCENT
                : (quiet ? TAB5_UI_COLOR_BORDER : TAB5_UI_COLOR_BORDER_STRONG),
        TAB5_UI_CONTROL_RADIUS);
    lv_obj_set_clickable(button, true);
    lv_obj_set_style_bg_color(button,
                              lv_color_hex(primary
                                               ? TAB5_UI_COLOR_ACCENT_PRESSED
                                               : TAB5_UI_COLOR_PRESSED),
                              LV_PART_MAIN | LV_STATE_PRESSED);
    lv_obj_set_style_border_color(button, lv_color_hex(TAB5_UI_COLOR_ACCENT),
                                  LV_PART_MAIN | LV_STATE_PRESSED);

    tab5_ui_wifi_action_context_t *context =
        &page->wifi_action_contexts[slot];
    context->page = page;
    context->action = action;
    if (action == TAB5_UI_WIFI_ACTION_CONNECT) {
        page->wifi_connect_button = button;
    }
    lv_obj_add_event_cb(button, dispatch_wifi_action, LV_EVENT_CLICKED,
                        context);

    lv_obj_t *label = create_label(button, text, &tab5_ui_zh_28,
                                   lv_color_hex(primary
                                                    ? TAB5_UI_COLOR_SURFACE
                                                    : (quiet
                                                           ? TAB5_UI_COLOR_TEXT_SECONDARY
                                                           : TAB5_UI_COLOR_TEXT)));
    lv_obj_center(label);
    return button;
}

static void style_wifi_textarea(lv_obj_t *textarea)
{
    lv_obj_set_style_bg_color(textarea, lv_color_hex(TAB5_UI_COLOR_SURFACE),
                              LV_PART_MAIN);
    lv_obj_set_style_bg_opa(textarea, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_color(textarea,
                                  lv_color_hex(TAB5_UI_COLOR_BORDER_STRONG),
                                  LV_PART_MAIN);
    lv_obj_set_style_border_width(textarea, 1, LV_PART_MAIN);
    lv_obj_set_style_border_color(textarea, lv_color_hex(TAB5_UI_COLOR_ACCENT),
                                  LV_PART_MAIN | LV_STATE_FOCUSED);
    lv_obj_set_style_text_font(textarea, &tab5_ui_zh_22, LV_PART_MAIN);
    lv_obj_set_style_text_color(textarea, lv_color_hex(TAB5_UI_COLOR_TEXT),
                                LV_PART_MAIN);
    lv_obj_set_style_text_color(textarea,
                                lv_color_hex(TAB5_UI_COLOR_TEXT_MUTED),
                                LV_PART_TEXTAREA_PLACEHOLDER);
}

static void create_wifi_ap_row(tab5_ui_page_t *page, size_t index)
{
    const lv_coord_t row_height = 48;
    const lv_coord_t row_gap = 4;
    const lv_coord_t row_width = lv_obj_get_width(page->wifi_ap_list) - 16;
    lv_obj_t *row = create_panel(page->wifi_ap_list, 0,
                                 (lv_coord_t)(index * (row_height + row_gap)),
                                 row_width, row_height,
                                 TAB5_UI_COLOR_SURFACE,
                                 TAB5_UI_COLOR_BORDER, 10);
    lv_obj_set_clickable(row, true);
    lv_obj_set_style_bg_color(row, lv_color_hex(TAB5_UI_COLOR_PRESSED),
                              LV_PART_MAIN | LV_STATE_PRESSED);

    tab5_ui_wifi_ap_context_t *context = &page->wifi_ap_contexts[index];
    context->page = page;
    context->index = index;
    lv_obj_add_event_cb(row, select_wifi_access_point, LV_EVENT_CLICKED,
                        context);

    char row_text[96];
    const tab5_ui_wifi_access_point_t *access_point =
        &page->wifi_access_points[index];
    (void)snprintf(row_text, sizeof(row_text), "%s", access_point->ssid);
    lv_obj_t *label = create_label(row, "", &tab5_ui_zh_28,
                                   lv_color_hex(TAB5_UI_COLOR_TEXT));
    lv_obj_set_pos(label, 12, 6);
    lv_obj_set_width(label, row_width - 24);
    lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_DOTS);
    /* A label may be the deepest hit-test target; bubble its click to the row. */
    lv_obj_set_clickable(label, true);
    lv_obj_set_event_bubble(label, true);
    set_label_text_with_glyph_fallback(label, row_text);
}

static void create_wifi_settings_content(tab5_ui_page_t *page,
                                         lv_obj_t *body,
                                         lv_coord_t screen_width,
                                         lv_coord_t screen_height)
{
    /* The settings page is built while hidden, so resolved object widths may
     * still be zero here. The containing panel has a known screen-relative size. */
    const lv_coord_t body_width = screen_width - 96;

#if CONFIG_TAB5_HMI_LANG_ZH_CN
    const char *initial_status = "Wi-Fi 未启动";
    const char *scan_text = "扫描";
    const char *nearby_text = "附近网络";
    const char *ssid_text = "网络名称 / SSID";
    const char *password_text = "密码";
    const char *remember_text = "连接成功后保存网络";
    const char *connect_text = "连接";
    const char *disconnect_text = "断开";
    const char *saved_text = "连接已保存";
    const char *clear_text = "清除已保存";
    const char *diagnostics_text = "音频 / SD 诊断";
    const char *brightness_text = "亮度";
    const char *volume_text = TAB5_UI_VOLUME_LABEL;
    const char *initial_upload_text = "上传: 连接 Wi-Fi 后可用";
#else
    const char *initial_status = "WI-FI NOT STARTED";
    const char *scan_text = "SCAN";
    const char *nearby_text = "NEARBY NETWORKS";
    const char *ssid_text = "NETWORK NAME / SSID";
    const char *password_text = "PASSWORD";
    const char *remember_text = "SAVE AFTER SUCCESSFUL CONNECTION";
    const char *connect_text = "CONNECT";
    const char *disconnect_text = "DISCONNECT";
    const char *saved_text = "USE SAVED";
    const char *clear_text = "CLEAR SAVED";
    const char *diagnostics_text = "AUDIO / SD TEST";
    const char *brightness_text = "BRIGHTNESS";
    const char *volume_text = TAB5_UI_VOLUME_LABEL;
    const char *initial_upload_text = "UPLOAD: CONNECT WI-FI";
#endif

    page->status_label = create_label(body, initial_status, &tab5_ui_zh_28,
                                      lv_color_hex(TAB5_UI_COLOR_TEXT_SECONDARY));
    lv_obj_set_pos(page->status_label, 550, 16);
    lv_obj_set_width(page->status_label, body_width - 575);
    lv_label_set_long_mode(page->status_label, LV_LABEL_LONG_MODE_DOTS);

    create_wifi_button(body, 24, 16, 142, 44, scan_text, page, 0,
                       TAB5_UI_WIFI_ACTION_SCAN);
    lv_obj_t *nearby_label = create_label(body, nearby_text, &tab5_ui_zh_28,
                                          lv_color_hex(TAB5_UI_COLOR_TEXT));
    lv_obj_set_pos(nearby_label, 184, 25);

    page->wifi_ap_list = create_panel(body, 24, 72, 500, 240,
                                      TAB5_UI_COLOR_SURFACE_ALT,
                                      TAB5_UI_COLOR_BORDER, 14);
    lv_obj_set_scrollable(page->wifi_ap_list, true);
    lv_obj_set_style_pad_all(page->wifi_ap_list, 8, LV_PART_MAIN);
    lv_obj_set_style_pad_row(page->wifi_ap_list, 5, LV_PART_MAIN);

    lv_obj_t *ssid_label = create_label(body, ssid_text, &tab5_ui_zh_22,
                                         lv_color_hex(TAB5_UI_COLOR_TEXT_SECONDARY));
    lv_obj_set_pos(ssid_label, 550, 66);
    page->wifi_ssid_textarea = lv_textarea_create(body);
    style_wifi_textarea(page->wifi_ssid_textarea);
    lv_obj_set_pos(page->wifi_ssid_textarea, 550, 92);
    lv_obj_set_size(page->wifi_ssid_textarea, body_width - 575, 48);
    lv_textarea_set_one_line(page->wifi_ssid_textarea, true);
    lv_textarea_set_max_length(page->wifi_ssid_textarea,
                               TAB5_UI_WIFI_SSID_MAX_LEN);
    lv_textarea_set_placeholder_text(page->wifi_ssid_textarea, "SSID");
    lv_obj_add_event_cb(page->wifi_ssid_textarea, show_wifi_keyboard,
                        LV_EVENT_CLICKED, page);

    lv_obj_t *password_label = create_label(body, password_text,
                                            &tab5_ui_zh_22,
                                            lv_color_hex(TAB5_UI_COLOR_TEXT_SECONDARY));
    lv_obj_set_pos(password_label, 550, 148);
    page->wifi_password_textarea = lv_textarea_create(body);
    style_wifi_textarea(page->wifi_password_textarea);
    lv_obj_set_pos(page->wifi_password_textarea, 550, 174);
    lv_obj_set_size(page->wifi_password_textarea, body_width - 575, 48);
    lv_textarea_set_one_line(page->wifi_password_textarea, true);
    lv_textarea_set_max_length(page->wifi_password_textarea, 64);
    lv_textarea_set_password_mode(page->wifi_password_textarea, true);
    lv_textarea_set_password_show_time(page->wifi_password_textarea, 0);
    lv_textarea_set_placeholder_text(page->wifi_password_textarea, "Password");
    lv_obj_add_event_cb(page->wifi_password_textarea, show_wifi_keyboard,
                        LV_EVENT_CLICKED, page);
    lv_obj_add_event_cb(page->wifi_password_textarea,
                        update_wifi_password_feedback,
                        LV_EVENT_VALUE_CHANGED, page);

    page->wifi_remember_checkbox = lv_checkbox_create(body);
    lv_checkbox_set_text(page->wifi_remember_checkbox, remember_text);
    lv_obj_set_pos(page->wifi_remember_checkbox, 550, 233);
    lv_obj_set_style_text_font(page->wifi_remember_checkbox, &tab5_ui_zh_28,
                               LV_PART_MAIN);
    lv_obj_set_style_text_color(page->wifi_remember_checkbox,
                                lv_color_hex(TAB5_UI_COLOR_TEXT_SECONDARY),
                                LV_PART_MAIN);

    create_wifi_button(body, 550, 280, 184, 48, connect_text, page, 1,
                       TAB5_UI_WIFI_ACTION_CONNECT);
    create_wifi_button(body, 746, 280, 164, 48, disconnect_text, page, 2,
                       TAB5_UI_WIFI_ACTION_DISCONNECT);
    create_wifi_button(body, 922, 280, 238, 48, saved_text, page, 3,
                       TAB5_UI_WIFI_ACTION_CONNECT_SAVED);
    create_wifi_button(body, 550, 344, 220, 48, clear_text, page, 4,
                       TAB5_UI_WIFI_ACTION_CLEAR_SAVED);
    create_wifi_button(body, 782, 344, 250, 48, diagnostics_text, page, 5,
                       TAB5_UI_WIFI_ACTION_DIAGNOSTICS);

    const lv_coord_t brightness_y = 332;
    lv_obj_t *brightness_title = create_label(body, brightness_text,
                                               &tab5_ui_zh_28,
                                               lv_color_hex(TAB5_UI_COLOR_TEXT_SECONDARY));
    lv_obj_set_pos(brightness_title, 24, brightness_y);
#if CONFIG_TAB5_HMI_LANG_ZH_CN
    const lv_coord_t brightness_slider_x = 92;
#else
    const lv_coord_t brightness_slider_x = 176;
#endif
    page->brightness_slider = lv_slider_create(body);
    lv_obj_set_pos(page->brightness_slider, brightness_slider_x,
                   brightness_y - 2);
    lv_obj_set_size(page->brightness_slider, 430 - brightness_slider_x - 12,
                    32);
    lv_slider_set_range(page->brightness_slider,
                        TAB5_DISPLAY_BRIGHTNESS_MIN,
                        TAB5_DISPLAY_BRIGHTNESS_MAX);
    lv_slider_set_value(page->brightness_slider,
                        tab5_device_control_get_brightness(), LV_ANIM_OFF);
    lv_obj_set_style_bg_color(page->brightness_slider,
                              lv_color_hex(TAB5_UI_COLOR_BORDER_STRONG),
                              LV_PART_MAIN);
    lv_obj_set_style_bg_color(page->brightness_slider,
                              lv_color_hex(TAB5_UI_COLOR_ACCENT),
                              LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(page->brightness_slider,
                              lv_color_hex(TAB5_UI_COLOR_ACCENT), LV_PART_KNOB);
    lv_obj_set_style_bg_opa(page->brightness_slider, LV_OPA_COVER,
                            LV_PART_KNOB);
    page->brightness_label = create_label(body, "", &tab5_ui_zh_28,
                                          lv_color_hex(TAB5_UI_COLOR_TEXT_SECONDARY));
    lv_obj_set_pos(page->brightness_label, 430, brightness_y);
    char initial_brightness[16];
    (void)snprintf(initial_brightness, sizeof(initial_brightness), "%d%%",
                   tab5_device_control_get_brightness());
    set_label_text_with_glyph_fallback(page->brightness_label,
                                       initial_brightness);
    lv_obj_add_event_cb(page->brightness_slider,
                        dispatch_brightness_changed,
                        LV_EVENT_VALUE_CHANGED, page);

    const lv_coord_t volume_y = 392;
    lv_obj_t *volume_title = create_label(body, volume_text,
                                           &tab5_ui_zh_28,
                                           lv_color_hex(TAB5_UI_COLOR_TEXT_SECONDARY));
    lv_obj_set_pos(volume_title, 24, volume_y);
#if CONFIG_TAB5_HMI_LANG_ZH_CN
    const lv_coord_t settings_volume_minus_x = 92;
#else
    const lv_coord_t settings_volume_minus_x = 176;
#endif
    const lv_coord_t settings_volume_label_x = settings_volume_minus_x + 64;
    const lv_coord_t settings_volume_plus_x = settings_volume_label_x + 84;
    (void)create_media_button(
        body, settings_volume_minus_x, volume_y - 8, 56, LV_SYMBOL_MINUS, page,
        TAB5_UI_MEDIA_CONTEXT_VOLUME_DOWN, TAB5_UI_MEDIA_ACTION_VOLUME_DOWN,
        &lv_font_montserrat_28, false);
    page->settings_volume_label = create_label(
        body, "50%", &tab5_ui_zh_28,
        lv_color_hex(TAB5_UI_COLOR_TEXT_SECONDARY));
    lv_obj_set_pos(page->settings_volume_label, settings_volume_label_x,
                   volume_y);
    lv_obj_set_width(page->settings_volume_label, 76);
    lv_obj_set_style_text_align(page->settings_volume_label,
                                LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    (void)create_media_button(
        body, settings_volume_plus_x, volume_y - 8, 56, LV_SYMBOL_PLUS, page,
        TAB5_UI_MEDIA_CONTEXT_VOLUME_UP, TAB5_UI_MEDIA_ACTION_VOLUME_UP,
        &lv_font_montserrat_28, false);

    page->upload_label = create_label(body, initial_upload_text,
                                      &tab5_ui_zh_28,
                                      lv_color_hex(TAB5_UI_COLOR_TEXT_SECONDARY));
    lv_obj_set_pos(page->upload_label, 24, 456);
    lv_obj_set_width(page->upload_label, body_width - 48);
    lv_label_set_long_mode(page->upload_label, LV_LABEL_LONG_MODE_DOTS);

    page->wifi_keyboard = lv_keyboard_create(page->view);
    lv_keyboard_set_mode(page->wifi_keyboard, LV_KEYBOARD_MODE_TEXT_LOWER);
    lv_obj_set_align(page->wifi_keyboard, LV_ALIGN_TOP_LEFT);
    const lv_coord_t keyboard_height = screen_height >= 640 ? 244
                                                             : screen_height / 3;
    const lv_coord_t keyboard_bottom_margin = 16;
    lv_obj_set_pos(page->wifi_keyboard, 32,
                   screen_height - keyboard_height - keyboard_bottom_margin);
    lv_obj_set_size(page->wifi_keyboard, screen_width - 64, keyboard_height);
    lv_obj_set_hidden(page->wifi_keyboard, true);
    lv_obj_add_event_cb(page->wifi_keyboard, ready_wifi_keyboard,
                        LV_EVENT_READY, page);
    lv_obj_add_event_cb(page->wifi_keyboard, hide_wifi_keyboard,
                        LV_EVENT_CANCEL, page);

    ESP_LOGI(TAG,
             "WIFI_SETTINGS_LAYOUT screen=%dx%d body=%d fields=%dx48 keyboard=%dx%d@%d,%d",
             (int)screen_width, (int)screen_height, (int)body_width,
             (int)(body_width - 575), (int)(screen_width - 64),
             (int)keyboard_height, 32,
             (int)(screen_height - keyboard_height - keyboard_bottom_margin));
}

static void create_media_list(tab5_ui_page_t *page, lv_obj_t *parent,
                               lv_coord_t x, lv_coord_t y,
                               lv_coord_t width, lv_coord_t height)
{
    page->media_list = create_panel(parent, x, y, width, height,
                                    TAB5_UI_COLOR_SURFACE_ALT,
                                    TAB5_UI_COLOR_BORDER, 14);
    page->media_list_width = width;
    page->media_list_height = height;
    lv_obj_set_scrollable(page->media_list, true);
    lv_obj_set_style_pad_all(page->media_list, 8, LV_PART_MAIN);
    lv_obj_set_style_pad_row(page->media_list, 6, LV_PART_MAIN);
}

static void create_media_item_row(tab5_ui_page_t *page, size_t slot,
                                  const tab5_ui_media_item_t *item)
{
    const lv_coord_t row_height = 58;
    const lv_coord_t row_gap = 8;
    const lv_coord_t row_width = page->media_list_width - 16;
    const lv_coord_t action_width = 124;
    lv_obj_t *row = create_panel(page->media_list, 0,
                                 (lv_coord_t)(slot * (row_height + row_gap)),
                                 row_width, row_height,
                                 TAB5_UI_COLOR_SURFACE,
                                 TAB5_UI_COLOR_BORDER, 12);

    tab5_ui_media_item_context_t *context = &page->item_contexts[slot];
    context->page = page;
    context->token = item->token;

    lv_obj_t *label = create_label(row, "", &tab5_ui_zh_28,
                                   lv_color_hex(TAB5_UI_COLOR_TEXT));
    lv_obj_set_width(label, row_width - action_width - 28);
    lv_obj_align(label, LV_ALIGN_LEFT_MID, 12, 0);
    lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_DOTS);
    set_label_text_with_glyph_fallback(label, item->label);

#if CONFIG_TAB5_HMI_LANG_ZH_CN
    const char *action_text = page->module_id == TAB5_UI_MODULE_MUSIC
                                  ? "播放"
                                  : "预览";
#else
    const char *action_text = page->module_id == TAB5_UI_MODULE_MUSIC
                                  ? "PLAY"
                                  : "VIEW";
#endif
    lv_obj_t *action_button = create_panel(
        row, row_width - action_width - 8, 6, action_width, 46,
        TAB5_UI_COLOR_ACCENT_TINT, TAB5_UI_COLOR_ACCENT_TINT, 10);
    lv_obj_set_clickable(action_button, true);
    lv_obj_set_style_bg_color(action_button,
                              lv_color_hex(TAB5_UI_COLOR_ACCENT_TINT3),
                              LV_PART_MAIN | LV_STATE_PRESSED);
    lv_obj_set_style_border_color(action_button,
                                  lv_color_hex(TAB5_UI_COLOR_ACCENT),
                                  LV_PART_MAIN | LV_STATE_PRESSED);
    lv_obj_add_event_cb(action_button, dispatch_media_item, LV_EVENT_CLICKED,
                        context);
    lv_obj_t *action_label = create_label(action_button, action_text,
                                          &tab5_ui_zh_28,
                                          lv_color_hex(TAB5_UI_COLOR_ACCENT));
    lv_obj_center(action_label);

    ESP_LOGI(TAG,
             "MEDIA_ACTION_LAYOUT module=%u slot=%u list_w=%d resolved_w=%d row_w=%d button_x=%d button_w=%d button_h=%d text=%s",
             (unsigned)page->module_id, (unsigned)slot,
             (int)page->media_list_width,
             (int)lv_obj_get_width(page->media_list), (int)row_width,
             (int)(row_width - action_width - 8), (int)action_width, 46,
             action_text);
}

static void create_media_page_content(tab5_ui_page_t *page, lv_obj_t *body,
                                     lv_coord_t body_width,
                                     lv_coord_t body_height)
{
    const bool pictures = page->module_id == TAB5_UI_MODULE_PICTURES;

    page->status_label = create_label(body, TAB5_UI_MEDIA_NOT_READY,
                                      &tab5_ui_zh_28,
                                      lv_color_hex(TAB5_UI_COLOR_TEXT_SECONDARY));
    lv_obj_set_pos(page->status_label, 24, 18);
    lv_obj_set_width(page->status_label, body_width - 48);
    lv_label_set_long_mode(page->status_label, LV_LABEL_LONG_MODE_DOTS);

    create_media_button(body, 24, 78, 144, TAB5_UI_MEDIA_SCAN, page, 0,
                        TAB5_UI_MEDIA_ACTION_REFRESH, &tab5_ui_zh_28, false);

    const lv_coord_t nav_x = pictures ? 184 : 344;
    page->media_prev_button = create_media_button(
        body, nav_x, 78, 64, LV_SYMBOL_LEFT, page, 2,
        TAB5_UI_MEDIA_ACTION_PAGE_PREV, &lv_font_montserrat_28, false);
    page->media_next_button = create_media_button(
        body, nav_x + 72, 78, 64, LV_SYMBOL_RIGHT, page, 3,
        TAB5_UI_MEDIA_ACTION_PAGE_NEXT, &lv_font_montserrat_28, false);
    lv_obj_set_hidden(page->media_prev_button, true);
    lv_obj_set_hidden(page->media_next_button, true);

    if (pictures) {
        create_media_list(page, body, 24, 144, 310, body_height - 168);
        const lv_coord_t preview_width = body_width - 378;
        const lv_coord_t preview_height = body_height - 102;
        lv_obj_t *preview = create_panel(body, 354, 78,
                                         preview_width, preview_height,
                                         TAB5_UI_COLOR_PREVIEW_BG,
                                         TAB5_UI_COLOR_PREVIEW_BORDER, 14);
        page->picture_image = lv_image_create(preview);
        lv_obj_add_event_cb(page->picture_image, trace_picture_draw,
                            LV_EVENT_DRAW_MAIN_BEGIN, page);
        lv_obj_set_size(page->picture_image,
                        preview_width - 24, preview_height - 24);
        lv_obj_center(page->picture_image);
        lv_image_set_inner_align(page->picture_image,
                                 LV_IMAGE_ALIGN_CONTAIN_DOWNSCALE);
        lv_obj_set_clickable(page->picture_image, true);
        lv_obj_add_event_cb(page->picture_image, toggle_picture_fullscreen,
                            LV_EVENT_CLICKED, page);
        ESP_LOGI(TAG,
                 "PICTURE_PREVIEW_LAYOUT panel=%dx%d image=%dx%d clickable=1",
                 (int)preview_width, (int)preview_height,
                 (int)(preview_width - 24), (int)(preview_height - 24));
    } else {
        create_media_button(body, 184, 78, 144, TAB5_UI_MEDIA_STOP, page, 1,
                            TAB5_UI_MEDIA_ACTION_STOP, &tab5_ui_zh_28, false);

        (void)create_media_button(
            body, 496, 78, 64, LV_SYMBOL_MINUS, page,
            TAB5_UI_MEDIA_CONTEXT_VOLUME_DOWN,
            TAB5_UI_MEDIA_ACTION_VOLUME_DOWN, &lv_font_montserrat_28, false);
        page->media_volume_label = create_label(
            body, "50%", &tab5_ui_zh_28,
            lv_color_hex(TAB5_UI_COLOR_TEXT_SECONDARY));
        lv_obj_set_pos(page->media_volume_label, 564, 86);
        lv_obj_set_width(page->media_volume_label, 72);
        lv_obj_set_style_text_align(page->media_volume_label,
                                    LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
        (void)create_media_button(
            body, 640, 78, 64, LV_SYMBOL_PLUS, page,
            TAB5_UI_MEDIA_CONTEXT_VOLUME_UP,
            TAB5_UI_MEDIA_ACTION_VOLUME_UP, &lv_font_montserrat_28, false);

        page->media_loop_single_button = create_media_button(
            body, 720, 78, 154, TAB5_UI_LOOP_SINGLE_LABEL, page,
            TAB5_UI_MEDIA_CONTEXT_LOOP_SINGLE,
            TAB5_UI_MEDIA_ACTION_LOOP_SINGLE, &tab5_ui_zh_28, false);
        page->media_loop_list_button = create_media_button(
            body, 882, 78, 154, TAB5_UI_LOOP_LIST_LABEL, page,
            TAB5_UI_MEDIA_CONTEXT_LOOP_LIST,
            TAB5_UI_MEDIA_ACTION_LOOP_LIST, &tab5_ui_zh_28, false);

        create_media_list(page, body, 24, 144,
                          body_width - 48, body_height - 168);
    }

    ESP_LOGI(TAG,
             "MEDIA_PAGE_GEOMETRY module=%u body=%dx%d list_config=%dx%d list_resolved=%dx%d",
             (unsigned)page->module_id, (int)body_width, (int)body_height,
             (int)page->media_list_width, (int)page->media_list_height,
             (int)lv_obj_get_width(page->media_list),
             (int)lv_obj_get_height(page->media_list));
}

static void create_picture_fullscreen_overlay(lv_coord_t width,
                                             lv_coord_t height)
{
    tab5_ui_page_t *page = NULL;
    for (size_t i = 0; i < TAB5_UI_MODULE_COUNT; ++i) {
        if (s_shell.pages[i].module_id == TAB5_UI_MODULE_PICTURES) {
            page = &s_shell.pages[i];
            break;
        }
    }
    if (page == NULL || page->picture_image == NULL) {
        return;
    }

    lv_obj_t *viewer = lv_obj_create(s_shell.root);
    lv_obj_set_pos(viewer, 0, 0);
    lv_obj_set_size(viewer, width, height);
    lv_obj_set_scrollable(viewer, false);
    lv_obj_set_style_bg_color(viewer, lv_color_hex(0x000000), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(viewer, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(viewer, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(viewer, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(viewer, 0, LV_PART_MAIN);
    lv_obj_set_style_shadow_width(viewer, 0, LV_PART_MAIN);
    lv_obj_set_clickable(viewer, true);
    lv_obj_add_event_cb(viewer, toggle_picture_fullscreen, LV_EVENT_CLICKED,
                        page);
    page->picture_fullscreen = viewer;

    lv_obj_t *image = lv_image_create(viewer);
    lv_obj_set_pos(image, 0, 0);
    lv_obj_set_size(image, width, height);
    lv_obj_set_clickable(image, false);
    /* CENTER leaves scale/rotation under our control so the cover fit can
     * follow the image's long edge instead of its decoded orientation. */
    lv_image_set_inner_align(image, LV_IMAGE_ALIGN_CENTER);
    page->picture_fullscreen_image = image;

    lv_obj_set_hidden(viewer, true);
    ESP_LOGI(TAG,
             "PICTURE_FULLSCREEN_LAYOUT size=%dx%d align=center orientation=long-edge",
             (int)width, (int)height);
}

static void create_module_page(tab5_ui_page_t *page, lv_coord_t width,
                               lv_coord_t height)
{
    lv_obj_t *view = lv_obj_create(s_shell.root);
    set_view_background(view, width, height);
    page->view = view;
    lv_obj_set_hidden(view, true);

    create_back_button(view, page);

    lv_obj_t *title = create_label(view, page->title, &tab5_ui_zh_28,
                                   lv_color_hex(TAB5_UI_COLOR_TEXT));
    lv_obj_set_pos(title, 120, 47);

    const lv_coord_t body_width = width - 96;
    const lv_coord_t body_height = height - 144;
    lv_obj_t *body = create_card_panel(view, 48, 112, body_width, body_height,
                                       TAB5_UI_COLOR_SURFACE,
                                       TAB5_UI_COLOR_BORDER,
                                       TAB5_UI_CARD_RADIUS);

    if (page->module_id == TAB5_UI_MODULE_MUSIC ||
        page->module_id == TAB5_UI_MODULE_PICTURES) {
        create_media_page_content(page, body, body_width, body_height);
        return;
    }

    if (page->module_id == TAB5_UI_MODULE_SETTINGS) {
        create_wifi_settings_content(page, body, width, height);
        return;
    }

    if (page->module_id == TAB5_UI_MODULE_VOICE_ASSISTANT) {
        create_voice_page_content(page, body, body_width, body_height);
        return;
    }

    if (page->module_id == TAB5_UI_MODULE_DEVICE_CONTROL) {
        create_device_control_content(page, body, body_width, body_height);
        return;
    }

#if CONFIG_TAB5_HMI_LANG_ZH_CN
    page->status_label = create_label(body, "准备中", &tab5_ui_zh_28,
                                      lv_color_hex(TAB5_UI_COLOR_TEXT));
#else
    page->status_label = create_label(body, "COMING SOON", &tab5_ui_zh_28,
                                      lv_color_hex(TAB5_UI_COLOR_TEXT));
#endif
    lv_obj_center(page->status_label);
}

void tab5_ui_shell_create(lv_display_t *display)
{
    if (display == NULL) {
        return;
    }

    lv_font_glyph_dsc_t glyph_22;
    lv_font_glyph_dsc_t glyph_28;
    const bool has_glyph_22 = lv_font_get_glyph_dsc(
        &tab5_ui_zh_22, &glyph_22, 0x8F93U, 0);
    const bool has_glyph_28 = lv_font_get_glyph_dsc(
        &tab5_ui_zh_28, &glyph_28, 0x8F93U, 0);
    ESP_LOGI(TAG, "UI_FONT_GLYPH_PROBE codepoint=U+8F93 size22=%d size28=%d",
             has_glyph_22, has_glyph_28);

#if LV_USE_STDLIB_MALLOC == LV_STDLIB_BUILTIN
    add_lvgl_psram_heap();
#endif

    s_shell.root = lv_display_get_screen_active(display);
    if (s_shell.root == NULL) {
        return;
    }

    lv_obj_clean(s_shell.root);

    const lv_coord_t width = lv_display_get_horizontal_resolution(display);
    const lv_coord_t height = lv_display_get_vertical_resolution(display);
    apply_page_background(s_shell.root);
    lv_obj_set_scrollable(s_shell.root, false);

    create_home_view(width, height);
    for (size_t i = 0; i < TAB5_UI_MODULE_COUNT; ++i) {
        create_module_page(&s_shell.pages[i], width, height);
    }
    /* This top-right overlay stays visible over the home screen and every
     * module page. It is created last so it sits above the page views. */
    create_system_status_panel(width);
    set_system_status_position(true);
    /* Created after the status panel so the tapped picture covers the whole
     * screen, including the status overlay and all page chrome. */
    create_picture_fullscreen_overlay(width, height);
}

void tab5_ui_shell_set_module_selected_callback(
    tab5_ui_module_selected_cb_t callback, void *user_data)
{
    s_shell.module_selected_cb = callback;
    s_shell.module_selected_user_data = user_data;
}

void tab5_ui_shell_set_voice_action_callback(
    tab5_ui_voice_action_cb_t callback, void *user_data)
{
    s_shell.voice_action_cb = callback;
    s_shell.voice_action_user_data = user_data;
}

void tab5_ui_shell_set_robot_action_callback(
    tab5_ui_robot_action_cb_t callback, void *user_data)
{
    s_shell.robot_action_cb = callback;
    s_shell.robot_action_user_data = user_data;
}

void tab5_ui_shell_set_brightness_changed_callback(
    tab5_ui_brightness_changed_cb_t callback, void *user_data)
{
    s_shell.brightness_changed_cb = callback;
    s_shell.brightness_changed_user_data = user_data;
}

void tab5_ui_shell_set_media_event_callback(
    tab5_ui_media_event_cb_t callback, void *user_data)
{
    s_shell.media_event_cb = callback;
    s_shell.media_event_user_data = user_data;
}

void tab5_ui_shell_set_wifi_action_callback(
    tab5_ui_wifi_action_cb_t callback, void *user_data)
{
    s_shell.wifi_action_cb = callback;
    s_shell.wifi_action_user_data = user_data;
}

static bool wifi_hid_key_to_ascii(uint8_t key_code, uint8_t modifier,
                                  bool caps_lock, char *character)
{
    const bool shift = (modifier & 0x22U) != 0;
    if (key_code >= 0x04U && key_code <= 0x1DU) {
        char letter = (char)('a' + key_code - 0x04U);
        if (shift != caps_lock) {
            letter = (char)(letter - 'a' + 'A');
        }
        *character = letter;
        return true;
    }

    if (key_code >= 0x1EU && key_code <= 0x26U) {
        static const char shifted_digits[] = "!@#$%^&*(";
        *character = shift ? shifted_digits[key_code - 0x1EU]
                           : (char)('1' + key_code - 0x1EU);
        return true;
    }
    if (key_code == 0x27U) {
        *character = shift ? ')' : '0';
        return true;
    }
    if (key_code == 0x2CU) {
        *character = ' ';
        return true;
    }

    switch (key_code) {
    case 0x2DU: *character = shift ? '_' : '-'; return true;
    case 0x2EU: *character = shift ? '+' : '='; return true;
    case 0x2FU: *character = shift ? '{' : '['; return true;
    case 0x30U: *character = shift ? '}' : ']'; return true;
    case 0x31U: *character = shift ? '|' : '\\'; return true;
    case 0x32U: *character = shift ? '~' : '#'; return true;
    case 0x33U: *character = shift ? ':' : ';'; return true;
    case 0x34U: *character = shift ? '"' : '\''; return true;
    case 0x35U: *character = shift ? '~' : '`'; return true;
    case 0x36U: *character = shift ? '<' : ','; return true;
    case 0x37U: *character = shift ? '>' : '.'; return true;
    case 0x38U: *character = shift ? '?' : '/'; return true;
    default: return false;
    }
}

void tab5_ui_shell_wifi_keyboard_hid_key(uint8_t key_code,
                                         uint8_t modifier)
{
    tab5_ui_page_t *page = NULL;
    for (size_t i = 0; i < TAB5_UI_MODULE_COUNT; ++i) {
        if (s_shell.pages[i].module_id == TAB5_UI_MODULE_SETTINGS) {
            page = &s_shell.pages[i];
            break;
        }
    }
    if (page == NULL || !lv_obj_is_visible(page->view)) {
        return;
    }
    if (page->wifi_input_target == NULL) {
        ESP_LOGW(TAG, "WIFI_HARDWARE_KEYBOARD_ACTION action=ignored_no_target");
        return;
    }

    lv_obj_t *target = page->wifi_input_target;
    if (page->wifi_keyboard != NULL) {
        lv_obj_set_hidden(page->wifi_keyboard, true);
    }

    if (key_code == 0x39U) {  // Caps Lock
        page->wifi_caps_lock = !page->wifi_caps_lock;
        ESP_LOGI(TAG, "WIFI_HARDWARE_KEYBOARD_ACTION action=caps_lock");
        return;
    }

    const bool enter_key = key_code == 0x28U || key_code == 0x58U;
    const char *action = NULL;
    size_t characters_before_edit = 0;
    if (key_code == 0x2AU) {  // Backspace
        characters_before_edit = utf8_character_count(
            lv_textarea_get_text(target));
        lv_textarea_delete_char(target);
        action = "backspace";
    } else if (key_code == 0x4CU) {  // Delete
        const char *text = lv_textarea_get_text(target);
        characters_before_edit = utf8_character_count(text);
        const size_t character_count = characters_before_edit;
        if (lv_textarea_get_cursor_pos(target) >= character_count) {
            /* A Delete press at the end of a password should still remove
             * the character the user most recently entered. */
            lv_textarea_delete_char(target);
            action = "delete_at_end";
        } else {
            lv_textarea_delete_char_forward(target);
            action = "delete_forward";
        }
    } else if ((enter_key || key_code == 0x2BU) &&
               target == page->wifi_ssid_textarea &&
               page->wifi_password_textarea != NULL) {  // Enter or Tab
        target = page->wifi_password_textarea;
        page->wifi_input_target = target;
        lv_textarea_set_cursor_pos(target, LV_TEXTAREA_CURSOR_LAST);
        action = enter_key ? "enter_to_password" : "tab_to_password";
    } else if (enter_key &&
               target == page->wifi_password_textarea &&
               page->wifi_connect_button != NULL) {  // Enter submits password
        lv_obj_send_event(page->wifi_connect_button, LV_EVENT_CLICKED, NULL);
        ESP_LOGI(TAG, "WIFI_HARDWARE_KEYBOARD_ACTION action=submit");
        return;
    } else if (key_code == 0x2BU &&
               target == page->wifi_password_textarea &&
               page->wifi_ssid_textarea != NULL) {  // Tab back to SSID
        target = page->wifi_ssid_textarea;
        page->wifi_input_target = target;
        lv_textarea_set_cursor_pos(target, LV_TEXTAREA_CURSOR_LAST);
        action = "tab_to_ssid";
    } else if (key_code == 0x29U) {  // Escape: dismiss the touch keyboard
        ESP_LOGI(TAG, "WIFI_HARDWARE_KEYBOARD_ACTION action=dismiss");
        return;
    } else {
        char character = '\0';
        if (wifi_hid_key_to_ascii(key_code, modifier, page->wifi_caps_lock,
                                  &character)) {
            char text[2] = {character, '\0'};
            lv_textarea_add_text(target, text);
            action = "append";
        } else {
            ESP_LOGW(TAG,
                     "WIFI_HARDWARE_KEYBOARD_ACTION action=unmapped target=%s",
                     target == page->wifi_password_textarea ? "password" : "ssid");
            return;
        }
    }

    ESP_LOGI(TAG, "WIFI_HARDWARE_KEYBOARD_ACTION action=%s target=%s",
             action != NULL ? action : "unknown",
             target == page->wifi_password_textarea ? "password" : "ssid");

    if (page->status_label != NULL && action != NULL &&
        (strcmp(action, "enter_to_password") == 0 ||
         strcmp(action, "tab_to_password") == 0)) {
#if CONFIG_TAB5_HMI_LANG_ZH_CN
        set_label_text_with_glyph_fallback(page->status_label,
                                           "已切换到密码框");
#else
        set_label_text_with_glyph_fallback(page->status_label,
                                           "PASSWORD FIELD SELECTED");
#endif
    } else if (page->status_label != NULL && action != NULL &&
               (strcmp(action, "backspace") == 0 ||
                strcmp(action, "delete_at_end") == 0 ||
                strcmp(action, "delete_forward") == 0)) {
        const size_t characters_after_edit = utf8_character_count(
            lv_textarea_get_text(target));
        if (characters_after_edit < characters_before_edit) {
#if CONFIG_TAB5_HMI_LANG_ZH_CN
            char status[48];
            (void)snprintf(status, sizeof(status), "已删除，剩余 %u 位",
                           (unsigned)characters_after_edit);
#else
            char status[48];
            (void)snprintf(status, sizeof(status), "DELETED; %u REMAIN",
                           (unsigned)characters_after_edit);
#endif
            set_label_text_with_glyph_fallback(page->status_label, status);
        } else {
#if CONFIG_TAB5_HMI_LANG_ZH_CN
            set_label_text_with_glyph_fallback(page->status_label,
                                               "没有可删除字符");
#else
            set_label_text_with_glyph_fallback(page->status_label,
                                               "NOTHING TO DELETE");
#endif
        }
    }
}

void tab5_ui_shell_set_wifi_access_points(
    const tab5_ui_wifi_access_point_t *access_points, size_t count,
    bool truncated)
{
    (void)truncated;
    if (access_points == NULL) {
        count = 0;
    }
    if (count > TAB5_UI_WIFI_MAX_ACCESS_POINTS) {
        count = TAB5_UI_WIFI_MAX_ACCESS_POINTS;
    }

    for (size_t i = 0; i < TAB5_UI_MODULE_COUNT; ++i) {
        tab5_ui_page_t *page = &s_shell.pages[i];
        if (page->module_id != TAB5_UI_MODULE_SETTINGS ||
            page->wifi_ap_list == NULL) {
            continue;
        }

        lv_obj_clean(page->wifi_ap_list);
        for (size_t ap_index = 0; ap_index < count; ++ap_index) {
            size_t ssid_length = strnlen(access_points[ap_index].ssid,
                                         TAB5_UI_WIFI_SSID_MAX_LEN);
            memcpy(page->wifi_access_point_ssids[ap_index],
                   access_points[ap_index].ssid, ssid_length);
            page->wifi_access_point_ssids[ap_index][ssid_length] = '\0';
            page->wifi_access_points[ap_index] = access_points[ap_index];
            page->wifi_access_points[ap_index].ssid =
                page->wifi_access_point_ssids[ap_index];
            create_wifi_ap_row(page, ap_index);
        }

        if (count == 0) {
#if CONFIG_TAB5_HMI_LANG_ZH_CN
            const char *empty_text = "暂无网络，请点扫描";
#else
            const char *empty_text = "NO NETWORKS; TAP SCAN";
#endif
            lv_obj_t *empty_label = create_label(page->wifi_ap_list,
                                                  empty_text,
                                                  &tab5_ui_zh_28,
                                                  lv_color_hex(TAB5_UI_COLOR_TEXT_SECONDARY));
            lv_obj_center(empty_label);
        }
        return;
    }
}

void tab5_ui_shell_set_module_status(tab5_ui_module_id_t module,
                                     const char *text)
{
    for (size_t i = 0; i < TAB5_UI_MODULE_COUNT; ++i) {
        tab5_ui_page_t *page = &s_shell.pages[i];
        if (page->module_id == module && page->status_label != NULL) {
            set_label_text_with_glyph_fallback(page->status_label, text);
            return;
        }
    }
}

void tab5_ui_shell_clear_wifi_password(void)
{
    for (size_t i = 0; i < TAB5_UI_MODULE_COUNT; ++i) {
        tab5_ui_page_t *page = &s_shell.pages[i];
        if (page->module_id == TAB5_UI_MODULE_SETTINGS &&
            page->wifi_password_textarea != NULL) {
            lv_textarea_set_text(page->wifi_password_textarea, "");
            if (page->wifi_keyboard != NULL) {
                lv_obj_set_hidden(page->wifi_keyboard, true);
            }
            return;
        }
    }
}

void tab5_ui_shell_set_media_items(tab5_ui_module_id_t module,
                                   const tab5_ui_media_item_t *items,
                                   size_t count, bool truncated,
                                   bool has_previous, bool has_next,
                                   const char *status)
{
    const bool scan_results_available = items != NULL;
    if (!scan_results_available) {
        count = 0;
    }
    for (size_t i = 0; i < TAB5_UI_MODULE_COUNT; ++i) {
        tab5_ui_page_t *page = &s_shell.pages[i];
        if (page->module_id != module || page->media_list == NULL) {
            continue;
        }

        lv_obj_clean(page->media_list);
        const size_t display_count =
            count < TAB5_UI_MEDIA_PAGE_SIZE ? count : TAB5_UI_MEDIA_PAGE_SIZE;
        for (size_t item_index = 0; item_index < display_count; ++item_index) {
            create_media_item_row(page, item_index, &items[item_index]);
        }
        if (page->media_prev_button != NULL) {
            lv_obj_set_hidden(page->media_prev_button, !has_previous);
        }
        if (page->media_next_button != NULL) {
            lv_obj_set_hidden(page->media_next_button, !has_next);
        }

        if (display_count == 0 && scan_results_available) {
#if CONFIG_TAB5_HMI_LANG_ZH_CN
            const char *empty_text = module == TAB5_UI_MODULE_MUSIC
                                         ? "无音频文件"
                                         : "无 JPEG 图片";
#else
            const char *empty_text = module == TAB5_UI_MODULE_MUSIC
                                         ? "NO AUDIO FILES"
                                         : "NO JPEG IMAGES";
#endif
            lv_obj_t *empty_label = create_label(page->media_list, empty_text,
                                                  &tab5_ui_zh_28,
                                                  lv_color_hex(TAB5_UI_COLOR_TEXT_SECONDARY));
            lv_obj_center(empty_label);
        }

        if (page->status_label != NULL) {
            char status_text[96];
            if (status == NULL) {
                status_text[0] = '\0';
            } else if (truncated) {
                (void)snprintf(status_text, sizeof(status_text), "%s +",
                               status);
            } else {
                (void)snprintf(status_text, sizeof(status_text), "%s", status);
            }
            set_label_text_with_glyph_fallback(page->status_label, status_text);
        }
        return;
    }
}

void tab5_ui_shell_set_upload_address(const char *url)
{
    for (size_t i = 0; i < TAB5_UI_MODULE_COUNT; ++i) {
        tab5_ui_page_t *page = &s_shell.pages[i];
        if (page->module_id != TAB5_UI_MODULE_SETTINGS ||
            page->upload_label == NULL) {
            continue;
        }
        char text[TAB5_UI_UPLOAD_LABEL_MAX];
#if CONFIG_TAB5_HMI_LANG_ZH_CN
        const char *empty_text = "上传: 连接 Wi-Fi 后可用";
        const char *prefix = "上传: ";
#else
        const char *empty_text = "UPLOAD: CONNECT WI-FI";
        const char *prefix = "UPLOAD: ";
#endif
        if (url != NULL && url[0] != '\0') {
            (void)snprintf(text, sizeof(text), "%s%s", prefix, url);
        } else {
            (void)snprintf(text, sizeof(text), "%s", empty_text);
        }
        set_label_text_with_glyph_fallback(page->upload_label, text);
        return;
    }
}

bool tab5_ui_shell_show_picture(const lv_image_dsc_t *preview_image,
                                const char *absolute_path)
{
    tab5_ui_page_t *page = NULL;
    for (size_t i = 0; i < TAB5_UI_MODULE_COUNT; ++i) {
        if (s_shell.pages[i].module_id == TAB5_UI_MODULE_PICTURES) {
            page = &s_shell.pages[i];
            break;
        }
    }
    const bool path_is_sd = absolute_path != NULL &&
        strncmp(absolute_path, "/sdcard/", sizeof("/sdcard/") - 1) == 0;
    const bool path_is_usb = absolute_path != NULL &&
        strncmp(absolute_path, STORAGE_USB_MOUNT_POINT "/",
                sizeof(STORAGE_USB_MOUNT_POINT "/") - 1) == 0;
    if (page == NULL || page->picture_image == NULL || preview_image == NULL ||
        preview_image->header.magic != LV_IMAGE_HEADER_MAGIC ||
        preview_image->data == NULL ||
        (!path_is_sd && !path_is_usb)) {
        return false;
    }

    lv_obj_update_layout(page->view);
    if (lv_obj_get_width(page->picture_image) <= 0 ||
        lv_obj_get_height(page->picture_image) <= 0) {
        ESP_LOGW(TAG, "JPEG preview area has invalid size: %dx%d",
                 (int)lv_obj_get_width(page->picture_image),
                 (int)lv_obj_get_height(page->picture_image));
        return false;
    }

    const int path_length = snprintf(page->picture_path,
                                     sizeof(page->picture_path), "S:%s",
                                     absolute_path);
    if (path_length < 0 || (size_t)path_length >= sizeof(page->picture_path)) {
        page->picture_path[0] = '\0';
        return false;
    }

    close_picture_fullscreen(page);

    /* The decoder returns a complete RGB565 image, so LVGL can scale it. */
    lv_image_cache_drop(preview_image);
    page->picture_draw_trace_pending = true;
    lv_image_set_src(page->picture_image, preview_image);
    lv_obj_update_layout(page->picture_image);
    ESP_LOGI(TAG,
             "PICTURE_SOURCE_SET visible=%d object=%dx%d source=%dx%d scale=%ld path=%s",
             lv_obj_is_visible(page->picture_image),
             (int)lv_obj_get_width(page->picture_image),
             (int)lv_obj_get_height(page->picture_image),
             (int)lv_image_get_src_width(page->picture_image),
             (int)lv_image_get_src_height(page->picture_image),
             (long)lv_image_get_scale(page->picture_image), absolute_path);
#if CONFIG_TAB5_HMI_LANG_ZH_CN
    set_label_text_with_glyph_fallback(page->status_label, "图片浏览");
#else
    set_label_text_with_glyph_fallback(page->status_label,
                                       "PICTURE PREVIEW");
#endif
    return true;
}

void tab5_ui_shell_clear_picture(void)
{
    for (size_t i = 0; i < TAB5_UI_MODULE_COUNT; ++i) {
        tab5_ui_page_t *page = &s_shell.pages[i];
        if (page->module_id == TAB5_UI_MODULE_PICTURES &&
            page->picture_image != NULL) {
            close_picture_fullscreen(page);
            const void *old_source = lv_image_get_src(page->picture_image);
            if (old_source != NULL) {
                lv_image_cache_drop(old_source);
            }
            lv_image_set_src(page->picture_image, NULL);
            page->picture_path[0] = '\0';
            return;
        }
    }
}

void tab5_ui_shell_set_wifi_connected(bool connected)
{
    if (s_shell.system_wifi_label == NULL) {
        return;
    }
    lv_obj_set_style_text_color(s_shell.system_wifi_label,
                                lv_color_hex(connected
                                                 ? TAB5_UI_COLOR_TEXT_SECONDARY
                                                 : TAB5_UI_COLOR_TEXT_MUTED),
                                LV_PART_MAIN);
    if (s_shell.system_wifi_off_label != NULL) {
        lv_obj_set_hidden(s_shell.system_wifi_off_label, connected);
    }
}

void tab5_ui_shell_set_battery_status(int percent, bool present)
{
    if (s_shell.system_battery_label == NULL) {
        return;
    }

    char text[32];
    uint32_t color_hex = TAB5_UI_COLOR_TEXT_SECONDARY;
    if (present) {
        if (percent < 0) {
            percent = 0;
        } else if (percent > 100) {
            percent = 100;
        }
        (void)snprintf(text, sizeof(text), "%s %d%%",
                       battery_symbol_for_percent(percent), percent);
        if (percent <= 10) {
            color_hex = TAB5_UI_COLOR_DANGER;
        } else if (percent <= 20) {
            color_hex = TAB5_UI_COLOR_WARNING;
        }
    } else {
        (void)snprintf(text, sizeof(text), "%s --",
                       LV_SYMBOL_BATTERY_EMPTY);
        color_hex = TAB5_UI_COLOR_TEXT_MUTED;
    }
    lv_label_set_text(s_shell.system_battery_label, text);
    lv_obj_set_style_text_color(s_shell.system_battery_label,
                                lv_color_hex(color_hex), LV_PART_MAIN);
}

void tab5_ui_shell_set_display_brightness(int percent)
{
    if (percent < TAB5_DISPLAY_BRIGHTNESS_MIN) {
        percent = TAB5_DISPLAY_BRIGHTNESS_MIN;
    } else if (percent > TAB5_DISPLAY_BRIGHTNESS_MAX) {
        percent = TAB5_DISPLAY_BRIGHTNESS_MAX;
    }

    for (size_t i = 0; i < TAB5_UI_MODULE_COUNT; ++i) {
        tab5_ui_page_t *page = &s_shell.pages[i];
        if (page->module_id != TAB5_UI_MODULE_SETTINGS) {
            continue;
        }
        page->brightness_programmatic_update = true;
        if (page->brightness_slider != NULL) {
            lv_slider_set_value(page->brightness_slider, percent, LV_ANIM_OFF);
        }
        if (page->brightness_label != NULL) {
            char label[16];
            (void)snprintf(label, sizeof(label), "%d%%", percent);
            set_label_text_with_glyph_fallback(page->brightness_label, label);
        }
        page->brightness_programmatic_update = false;
        return;
    }
}

void tab5_ui_shell_set_audio_volume(int percent)
{
    if (percent < 0) {
        percent = 0;
    } else if (percent > 100) {
        percent = 100;
    }
    char text[16];
    (void)snprintf(text, sizeof(text), "%d%%", percent);
    for (size_t i = 0; i < TAB5_UI_MODULE_COUNT; ++i) {
        tab5_ui_page_t *page = &s_shell.pages[i];
        if (page->settings_volume_label != NULL) {
            set_label_text_with_glyph_fallback(page->settings_volume_label, text);
        }
        if (page->media_volume_label != NULL) {
            set_label_text_with_glyph_fallback(page->media_volume_label, text);
        }
    }
}

void tab5_ui_shell_set_media_loop_modes(bool single_loop, bool list_loop)
{
    if (single_loop && list_loop) {
        list_loop = false;
    }
    for (size_t i = 0; i < TAB5_UI_MODULE_COUNT; ++i) {
        tab5_ui_page_t *page = &s_shell.pages[i];
        if (page->module_id != TAB5_UI_MODULE_MUSIC) {
            continue;
        }
        style_media_toggle_button(page->media_loop_single_button, single_loop);
        style_media_toggle_button(page->media_loop_list_button, list_loop);
        return;
    }
}
