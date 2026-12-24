#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "driver/uart.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_sleep.h"
#include "aes/esp_aes.h"
#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "driver/ledc.h"
#include "esp_timer.h"
#include "esp_attr.h"

#include "esp_system.h"
#include "esp_mac.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "pgpemu.h"
#include "control.h"
#include "profile_types.h"
#include "pokecube_modules_internal.h"

/* The frozen profile APIs are BTC-task-only. The on-device menu runs in
 * main_task, so its per-slot writes are posted to the actual BTC workqueue
 * rather than calling the unlocked profile setters from the UI task. These
 * are IDF-internal OSI entry points (the public frozen API has no dispatcher);
 * keep them isolated in pgp_post_profile_setting() below. */
#ifdef ESP_PLATFORM
/* Exact IDF 5.3.2 OSI declarations, kept local because bt_common.h and the
 * BTC private headers are not exported to main's include path. No CMake or
 * IDF file is changed. */
typedef struct osi_thread osi_thread_t;
extern osi_thread_t *btc_get_current_thread(void);
extern bool osi_thread_post(osi_thread_t *thread, void (*func)(void *context),
                            void *context, int queue_idx, uint32_t timeout);
#endif

/* Serialize work with the Bluetooth callbacks. In particular, do not let the
 * UI task call the unlocked frozen profile APIs or refresh the radio gate
 * directly. Host builds execute inline so the PC harnesses stay deterministic. */
bool pgp_post_btc(void (*func)(void *context), void *context)
{
    if (func == NULL) {
        return false;
    }
#ifdef ESP_PLATFORM
    osi_thread_t *btc = btc_get_current_thread();
    return btc != NULL && osi_thread_post(btc, func, context, 0, 0);
#else
    func(context);
    return true;
#endif
}

static void set_backlight(uint8_t on);
static void set_backlight_level(uint8_t on, uint8_t level);
void backlight_init(void);
void ui_show_settings_overlay(void);
void ui_hide_settings_overlay(void);
void draw_settings_overlay(void);
void draw_battery_critical(void);
uint32_t calculate_battery(void);
static void render_home(void);
static void render_home_dynamic(uint8_t dirty, uint8_t battery_dirty);
static void draw_session_clock(void);
static void draw_battery_reading(uint32_t mv);
static uint16_t battery_view_signature(uint32_t mv);
static void ui_set_refresh(void);
static uint8_t ui_take_refresh(void);
static void ui_clear_refresh(void);
static void nvs_request_write(void);
static void nvs_worker_start(void);
#include "pgp-cert.h"
#include "secrets.h"
#include "touch.h"
#include "esp_gatt_common_api.h"

#include "tftspi.h"
#include "tft.h"
//#include "spiffs_vfs.h" //not needed
#include <time.h>
#include <unistd.h>
#include <string.h>
#include <stddef.h>

#include "nvs_flash.h"
#include "nvs.h"

int8_t font_color = 0;

uint8_t color_size = 9;
color_t colors[] = {
    { 255 - 66, 255 - 135, 255 - 245}, //blue 
    { 255 - 245, 255 - 245, 255 - 66}, //yellow
    { 255 - 245, 255 - 20, 255 - 20}, //red
    { 255 - 81, 255 - 245, 255 - 66}, //green
    { 255 - 65, 255 - 242, 255 - 222}, //aqua
    { 255 - 250, 255 - 160, 255 - 229}, //pink
    { 255 - 177, 255 - 44, 255 - 230}, //purple
    { 0, 0, 0}, //white
    { 255 - 64, 255 - 64, 255 - 64} //gray
};

// =============================================================================
// UI THEMES
// Selectable in Settings -> Theme (NVS key "theme"; a missing key defaults to
// Pokedex). IDs 0..3 are frozen for backward compatibility; new themes are
// appended only. These are original, era/device-inspired interpretations, not
// exact reproductions of game interfaces. No external image assets are used.
// Colors are literal RGB in the TFT stored-value convention (the ST7789 runs
// with INVON, so stored values display as-is).
//
// Classic preserves the pre-theme white/GUI-color palette. Every other theme
// enables chrome (header/footer bars + a subtle absolute-coordinate grid).
// The GUI color still drives stat values and the session clock; outside
// Classic it is mixed toward black/white only as much as needed for contrast.
// =============================================================================
enum {
    UI_THEME_CLASSIC = 0,
    UI_THEME_POKEDEX = 1,
    UI_THEME_GB_RB   = 2,   // Game Boy Red/Blue hybrid
    UI_THEME_GBC     = 3,   // Game Boy Color boot-screen interpretation
    UI_THEME_DMG     = 4,   // four-shade Game Boy green
    UI_THEME_RED     = 5,   // Gen I GBC Red
    UI_THEME_BLUE    = 6,   // Gen I GBC Blue
    UI_THEME_YELLOW  = 7,   // Gen I Yellow
    UI_THEME_GOLD    = 8,   // Gen II Gold
    UI_THEME_SILVER  = 9,   // Gen II Silver
    UI_THEME_CRYSTAL = 10,  // Gen II Crystal
    UI_THEME_RUBY    = 11,  // Gen III Ruby
    UI_THEME_SAPPHIRE = 12, // Gen III Sapphire
    UI_THEME_EMERALD = 13,  // Gen III Emerald
    UI_THEME_PLATINUM = 14, // Gen IV Platinum
    UI_THEME_COUNT
};
static uint8_t ui_theme = UI_THEME_POKEDEX; // NVS "theme" overrides at boot

// Chrome geometry of the layer currently on screen. Set by
// draw_theme_chrome() on every full render; regional redraws consult these so
// their fills land on the right zone (bar vs screen) and never leave stale
// pixels. 0 / -1 mean "no bar on this layer".
static int ui_chrome_header_h = 0;  // accent header bar occupies y in [0, h)
static int ui_chrome_footer_y = -1; // accent footer bar occupies y in [footer_y, _height)

typedef struct {
    const char *label;    // short enough for the 80 px menu value cell
    const char *log_name; // stable ASCII log token
    color_t bg, grid, fg, accent, accent2, on_accent;
    bool chrome;
    bool dark;            // stat accents mix toward white instead of black
} ui_theme_def_t;

static const ui_theme_def_t ui_theme_defs[UI_THEME_COUNT] = {
    [UI_THEME_CLASSIC] = {
        "Classic", "classic",
        {252,252,252}, {252,252,252}, {0,0,0}, {0,0,0}, {0,0,0}, {252,252,252},
        false, false
    },
    [UI_THEME_POKEDEX] = {
        "Pokedex", "pokedex",
        {220,238,242}, {197,221,227}, { 16, 38, 59}, {198, 40, 40}, { 11, 93,126}, {255,255,255},
        true, false
    },
    [UI_THEME_GB_RB] = {
        "GB R-B", "gb-rb",
        {155,188, 15}, {139,172, 15}, { 15, 56, 15}, {198, 40, 40}, { 13, 71,161}, {255,255,255},
        true, false
    },
    [UI_THEME_GBC] = {
        "GBC", "gbc",
        { 36, 28, 68}, { 50, 40, 86}, {244,241,222}, {123, 31,162}, {255,213, 74}, {255,255,255},
        true, true
    },
    [UI_THEME_DMG] = {
        "DMG", "dmg",
        {155,188, 15}, {139,172, 15}, { 15, 56, 15}, { 48, 98, 48}, { 15, 56, 15}, {197,222,140},
        true, false
    },
    [UI_THEME_RED] = {
        "Red", "red",
        {255,247,247}, {242,215,215}, { 24, 16, 16}, {148, 58, 58}, {  0,132,  0}, {255,255,255},
        true, false
    },
    [UI_THEME_BLUE] = {
        "Blue", "blue",
        {244,248,255}, {215,227,244}, { 16, 39, 90}, {  0,  0,255}, {183, 28, 28}, {255,255,255},
        true, false
    },
    [UI_THEME_YELLOW] = {
        "Yellow", "yellow",
        {255,253,231}, {240,230,140}, { 24, 24, 24}, {231,189, 74}, {  0, 90,141}, { 24, 24, 24},
        true, false
    },
    [UI_THEME_GOLD] = {
        "Gold", "gold",
        {234,242,255}, {203,217,242}, { 33, 66,173}, {132,107, 33}, {231, 33, 16}, {255,255,255},
        true, false
    },
    [UI_THEME_SILVER] = {
        "Silver", "silver",
        {238,240,247}, {212,213,226}, { 33, 66,173}, { 74, 78,105}, {  0, 99,123}, {255,255,255},
        true, false
    },
    [UI_THEME_CRYSTAL] = {
        "Crystal", "crystal",
        {255,255,132}, {230,230,107}, { 62, 42,  0}, {115, 74,  0}, { 57, 57, 99}, {255,255,240},
        true, false
    },
    [UI_THEME_RUBY] = {
        "Ruby", "ruby",
        {255,240,240}, {232,197,197}, { 90, 16, 24}, {183, 28, 28}, { 40, 53,109}, {255,255,255},
        true, false
    },
    [UI_THEME_SAPPHIRE] = {
        "Sapphire", "sapphire",
        {238,241,255}, {203,210,238}, { 40, 53,109}, { 61, 81,167}, { 40, 53,109}, {255,255,255},
        true, false
    },
    [UI_THEME_EMERALD] = {
        "Emerald", "emerald",
        {237,247,237}, {201,226,201}, { 23, 74, 44}, { 27, 94, 32}, {138, 75,  0}, {255,255,255},
        true, false
    },
    [UI_THEME_PLATINUM] = {
        "Platinum", "platinum",
        { 32, 36, 43}, { 48, 54, 64}, {244,244,244}, { 95,107,122}, {197,179,230}, {255,255,255},
        true, true
    },
};

static ui_theme_def_t ui_theme_def_for(int theme)
{
    if (theme == UI_THEME_CLASSIC) {
        ui_theme_def_t def = ui_theme_defs[UI_THEME_CLASSIC];
        def.fg = colors[font_color];
        def.accent = colors[font_color];
        def.accent2 = colors[font_color];
        return def;
    }
    if (theme < 0 || theme >= UI_THEME_COUNT) return ui_theme_defs[UI_THEME_POKEDEX];
    return ui_theme_defs[theme];
}

static ui_theme_def_t ui_theme_def(void) { return ui_theme_def_for(ui_theme); }
static bool ui_chrome(void) { return ui_theme_def().chrome; }
static bool ui_deck(void)   { return ui_theme == UI_THEME_POKEDEX; }

static color_t ui_bg(void)        { return ui_theme_def().bg; }
static color_t ui_fg(void)        { return ui_theme_def().fg; }
static color_t ui_accent(void)    { return ui_theme_def().accent; }
static color_t ui_accent2(void)   { return ui_theme_def().accent2; }
static color_t ui_on_accent(void) { return ui_theme_def().on_accent; }
static color_t ui_grid(void)      { return ui_theme_def().grid; }

// Gamma-2 approximate luminance, scaled to 0..65025. It is used only to
// decide how far a GUI accent must move toward black/white; a small margin
// over 4.5:1 leaves room for the approximation versus exact sRGB luminance.
static uint32_t ui_luma_approx(color_t c)
{
    return (54u * c.r * c.r + 182u * c.g * c.g + 19u * c.b * c.b) / 255u;
}

static bool ui_stat_contrast_ok(color_t c, color_t bg)
{
    uint32_t a = ui_luma_approx(c);
    uint32_t b = ui_luma_approx(bg);
    uint32_t hi = a > b ? a : b;
    uint32_t lo = a > b ? b : a;
    return 2u * (hi + 3250u) >= 10u * (lo + 3250u); // target 5:1
}

// Stat values / session clock keep the GUI hue as a secondary accent. Classic
// returns the exact legacy color. Other themes preserve the hue but mix toward
// black on light screens or white on dark screens until the accent is readable.
static color_t ui_stat_accent(void)
{
    color_t c = colors[font_color];
    if (ui_theme == UI_THEME_CLASSIC) return c;
    color_t bg = ui_bg();
    color_t target = ui_theme_def().dark ? (color_t){255,255,255} : (color_t){0,0,0};
    for (int i = 0; i < 8 && !ui_stat_contrast_ok(c, bg); i++) {
        c.r = (uint8_t)((3u * c.r + target.r + 2u) / 4u);
        c.g = (uint8_t)((3u * c.g + target.g + 2u) / 4u);
        c.b = (uint8_t)((3u * c.b + target.b + 2u) / 4u);
    }
    return c;
}

static const char *ui_theme_name(void) { return ui_theme_def().log_name; }

// Text color for elements sitting on a chrome bar (Classic has no bars, so
// this is simply the normal foreground there).
static color_t ui_bar_fg(void) { return ui_chrome() ? ui_on_accent() : ui_fg(); }

// Background color behind text at row y: the bar color inside a chrome bar,
// the screen background elsewhere. Used for _bg so glyph cells blend in.
static color_t ui_zone_bg(int y)
{
    if (ui_chrome() &&
        ((ui_chrome_header_h > 0 && y < ui_chrome_header_h) ||
         (ui_chrome_footer_y >= 0 && y >= ui_chrome_footer_y))) {
        return ui_accent();
    }
    return ui_bg();
}

// Separators crossing a chrome bar use the bar foreground; separators on the
// screen use the secondary accent. This keeps both zones readable instead of
// requiring one color to contrast simultaneously with light and dark surfaces.
static color_t ui_separator(int y)
{
    if (ui_chrome() &&
        ((ui_chrome_header_h > 0 && y < ui_chrome_header_h) ||
         (ui_chrome_footer_y >= 0 && y >= ui_chrome_footer_y))) {
        return ui_on_accent();
    }
    return ui_accent2();
}

// Subtle 16px grid/scanlines, drawn at absolute coordinates so a regional
// fill restores exactly the same pattern (no stale or missing grid lines).
#define UI_GRID_STEP 16
static void draw_grid_in(int x, int y, int w, int h)
{
    color_t g = ui_grid();
    int x0 = (x + UI_GRID_STEP - 1) / UI_GRID_STEP * UI_GRID_STEP;
    int y0 = (y + UI_GRID_STEP - 1) / UI_GRID_STEP * UI_GRID_STEP;
    for (int gx = x0; gx < x + w; gx += UI_GRID_STEP) TFT_drawFastVLine(gx, y, h, g);
    for (int gy = y0; gy < y + h; gy += UI_GRID_STEP) TFT_drawFastHLine(x, gy, w, g);
}

// Theme-aware regional fill. Every clear/repaint in the UI goes through this
// so regional dirty rendering can never flash white or leave stale pixels:
// the region gets the screen background plus its grid, then any chrome bar
// intersecting it is repainted in the accent color (bars span full width).
// In the Classic theme this is exactly the old plain white fill.
static void ui_fill_content(int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0) return;
    TFT_fillRect(x, y, w, h, ui_bg());
    draw_grid_in(x, y, w, h);
}

static void ui_fill_bg(int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0) return;
    if (!ui_chrome()) {
        TFT_fillRect(x, y, w, h, ui_bg());
        return;
    }

    /* Chrome bars are opaque. Paint them directly instead of drawing a
     * background and grid that would immediately be overwritten. Besides
     * saving SPI transactions, this keeps small footer/header updates cheap. */
    const int y_end = y + h;
    int content_y = y;
    if (ui_chrome_header_h > 0 && content_y < ui_chrome_header_h) {
        int header_end = y_end < ui_chrome_header_h ? y_end : ui_chrome_header_h;
        if (header_end > content_y) {
            TFT_fillRect(x, content_y, w, header_end - content_y, ui_accent());
            content_y = header_end;
        }
    }

    int content_end = y_end;
    if (ui_chrome_footer_y >= 0 && content_end > ui_chrome_footer_y) {
        int footer_start = content_y > ui_chrome_footer_y ? content_y : ui_chrome_footer_y;
        if (footer_start > content_y) {
            ui_fill_content(x, content_y, w, footer_start - content_y);
        }
        if (y_end > footer_start) {
            TFT_fillRect(x, footer_start, w, y_end - footer_start, ui_accent());
        }
    } else if (content_end > content_y) {
        ui_fill_content(x, content_y, w, content_end - content_y);
    }
}

// Full-layer background + chrome. header_h/footer_y describe the bars this
// layer wants (0 / -1 = none); Classic ignores them and just fills white.
// Call on every full render BEFORE drawing content, so the chrome globals are
// in sync for any later regional redraw of the same layer.
static void draw_theme_chrome(int header_h, int footer_y)
{
    ui_chrome_header_h = ui_chrome() ? header_h : 0;
    ui_chrome_footer_y = ui_chrome() ? footer_y : -1;
    ui_fill_bg(0, 0, _width, _height);
}

int8_t device = 0;

/* BTC-owned profile state is published to the UI as a snapshot. The UI task
 * must not call profiles_get_* directly: those APIs are deliberately unlocked
 * and BTC-task-only. Only this small snapshot crosses the task boundary. */
typedef struct {
    uint16_t conn_id;
    int slot;
    bool valid;
    uint8_t bda[PGP_BD_ADDR_LEN];
    uint32_t generation;
    pokecube_session_totals_t stats;
    uint8_t active_connections;
    bool settings_valid;
    bool autospin;
    uint8_t catch_mode;
    uint32_t stats_revision;
    uint32_t settings_revision;
} pgp_ui_state_snapshot_t;

static pgp_ui_state_snapshot_t pgp_ui_snapshot;
static portMUX_TYPE pgp_ui_snapshot_mux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t pgp_ui_stats_last_sum = UINT32_MAX;

// =============================================================================
// PGP profile slots (P0..P5): empty-slot detection and safe selection.
//
// secrets.h exposes only the compile-time MAC/DEVICE_KEY/BLOB globals plus
// set_device(slot), which copies one slot's material into those globals. A
// slot counts as CONFIGURED only when all three buffers hold non-zero bytes
// (MAC for advertising, DEVICE_KEY/BLOB for the cert/auth path); an all-zero
// field means the slot was never provisioned. Values are only ever compared
// against zero - no key material or MAC is ever logged or displayed.
//
// Authoritative per-field validation would need an interface provided by
// secrets.c itself (e.g. `bool secrets_slot_configured(uint8_t slot)`); until
// that exists, this probe is the safe local equivalent and can never select
// an all-zero MAC.
// =============================================================================
#define PGP_SLOT_COUNT 6
static volatile uint8_t pgp_slots_mask = 0;   // bit i = slot i configured (boot-time scan)
static volatile bool    pgp_keys_valid = false; // active slot configured (gates advertising)
static pgp_device_model_t pgp_slot_models[PGP_SLOT_COUNT];
static pgp_device_model_t pgp_active_model = PGP_MODEL_UNKNOWN;

static bool pgp_buf_nonzero(const uint8_t *p, int n)
{
    for (int i = 0; i < n; i++) if (p[i] != 0) return true;
    return false;
}

pgp_device_model_t secrets_detect_active_model(void)
{
    if (!pgp_buf_nonzero(MAC, sizeof(MAC))) {
        return PGP_MODEL_UNKNOWN;
    }
    if (DEVICE_MODEL == PGP_MODEL_PLUS_PLUS ||
        pgp_pp_credentials_configured(MAC)) {
        return pgp_pp_credentials_configured(MAC) ? PGP_MODEL_PLUS_PLUS : PGP_MODEL_UNKNOWN;
    }
    if (pgp_buf_nonzero(DEVICE_KEY, sizeof(DEVICE_KEY)) &&
        pgp_buf_nonzero(BLOB, sizeof(BLOB))) {
        return PGP_MODEL_CLASSIC;
    }
    return PGP_MODEL_UNKNOWN;
}

static void pgp_load_slot(uint8_t slot)
{
    memset(MAC, 0, sizeof(MAC));
    memset(DEVICE_KEY, 0, sizeof(DEVICE_KEY));
    memset(BLOB, 0, sizeof(BLOB));
    pgp_pp_clear_credentials();
    set_device(slot);
    pgp_active_model = secrets_detect_active_model();
    DEVICE_MODEL = pgp_active_model;
}

// Probe one slot. set_device() only copies bytes into the globals; the active
// slot's material is restored by the caller (pgp_slots_scan / pgp_load_slot).
static pgp_device_model_t pgp_slot_probe_model(uint8_t slot)
{
    pgp_load_slot(slot);
    return pgp_active_model;
}

// One-time boot scan of every slot; leaves the active slot's material loaded.
static void pgp_slots_scan(void)
{
    uint8_t mask = 0;
    for (uint8_t s = 0; s < PGP_SLOT_COUNT; s++) {
        pgp_device_model_t model = pgp_slot_probe_model(s);
        pgp_slot_models[s] = model;
        if (model != PGP_MODEL_UNKNOWN) mask |= (uint8_t)(1u << s);
    }
    pgp_load_slot((uint8_t)device); // restore the active slot
    pgp_slots_mask = mask;
}

static pgp_device_model_t pgp_slot_model(uint8_t slot)
{
    return slot < PGP_SLOT_COUNT ? pgp_slot_models[slot] : PGP_MODEL_UNKNOWN;
}

static bool pgp_slot_configured(uint8_t slot)
{
    return slot < PGP_SLOT_COUNT && (pgp_slots_mask & (uint8_t)(1u << slot)) != 0;
}

// Next configured slot after `from` in direction `dir` (wraps, skips empty
// slots). Returns `from` unchanged when no other slot is configured.
static int pgp_next_configured_slot(int from, int dir)
{
    for (int i = 1; i <= PGP_SLOT_COUNT; i++) {
        int cand = (from + dir * i) % PGP_SLOT_COUNT;
        if (cand < 0) cand += PGP_SLOT_COUNT;
        if (pgp_slot_configured((uint8_t)cand)) return cand;
    }
    return from;
}

uint8_t screensaver = 0;
uint8_t screensaver_time = 30;
uint8_t auto_lock_enabled = 0;
uint8_t menu_timeout_time = 30;
static uint8_t menu_idle = 30;

// The embedded fonts are ASCII-only, so French UI strings intentionally avoid
// accents. Logs remain in English to keep diagnostics unambiguous.
enum { UI_LANG_EN = 0, UI_LANG_FR = 1 };
static uint8_t ui_language = UI_LANG_EN;
static const char *ui_tr(const char *english, const char *french)
{
    return ui_language == UI_LANG_FR ? french : english;
}

uint8_t waiting_time = 60;
uint8_t current_time = 60;

// Power management keeps the legacy high-voltage USB heuristic and additionally
// honors the real charger STAT signal, so charging at 3.8 V also inhibits sleep.
// The CHG/bolt indicator uses charge_stat_active alone (not the voltage heuristic).
uint8_t charging = 0;
static uint8_t charge_stat_active = 0;
uint8_t screen_on = 1;
#define UI_BACKLIGHT_DEFAULT 1 // factory/wake fallback; valid NVS choices still win
uint8_t backlight_level = UI_BACKLIGHT_DEFAULT; // 0=off, 1..3 = PWM duty levels

// Manual screen lock. RTC_NOINIT keeps the lock across Ready deep sleep; the
// magic distinguishes retained state from random memory after a power cycle.
#define UI_LOCK_HOLD_US   2000000LL // 2 s continuous touch; wake taps never start this hold
#define UI_LOCK_RTC_MAGIC 0x4C4F434BUL
static volatile uint8_t screen_locked = 0;
static RTC_NOINIT_ATTR uint32_t ui_lock_rtc_magic;
static RTC_NOINIT_ATTR uint8_t ui_lock_rtc_value;
static uint8_t lock_touch_active = 0;
static int64_t lock_touch_started_us = 0;
static uint8_t lock_progress = 0;
static uint8_t lock_refresh = 1;
static uint8_t lock_progress_dirty = 0;

static uint8_t settings_overlay_on = 0;
static int64_t settings_overlay_until = 0; // esp_timer_get_time() deadline, microseconds
static volatile uint8_t settings_overlay_request = 0;
static volatile uint8_t settings_overlay_hide_request = 0;
static uint8_t overlay_refresh = 1;
static uint8_t ui_screen_dirty = 1;
#define UI_DIRTY_STATS     0x01
#define UI_DIRTY_CLOCK     0x02
#define UI_DIRTY_COUNTDOWN 0x04
#define UI_DIRTY_STATE     0x08 // center state + bottom connection/countdown regions
static uint8_t ui_dynamic_dirty = 0; // bitmask; a clock tick never dirties stats
static uint8_t ui_battery_dirty = 0;
static uint32_t ui_battery_mv = 0; // latest sample; dynamic draws do not sample twice
static uint16_t battery_drawn_signature = 0xFFFF;

// All menu state is owned by main_task. Input tasks only post events.
static uint8_t menu_on = 0;
static int8_t  menu_index = 0;
static uint8_t menu_edit = 0;
static int     menu_edit_value = 0;
static uint8_t menu_backlight_preview = 3; // live duty only; saved level stays unchanged until OK
static uint8_t menu_refresh = 1;
static uint8_t menu_values_dirty = 0; // list values only; title/chrome stay static
// What is actually painted on screen. render_menu_dynamic() diffs the current
// state against this snapshot and repaints only the changed regions, so
// navigation never repaints the full 240x240 frame (no scintillation).
static int     menu_drawn_index = -1;
static int     menu_drawn_first = -1;
static int     menu_drawn_edit_value = -1;
static uint8_t menu_drawn_edit = 0xFF;
static uint8_t menu_drawn_confirm = 0xFF;
enum { MENU_CONFIRM_NONE, MENU_CONFIRM_POWEROFF, MENU_CONFIRM_RESTART };
static uint8_t menu_confirm = MENU_CONFIRM_NONE;

// touch panel (CST816S on the Waveshare ESP32-S3-Touch-LCD-1.54); probed at
// boot - when absent (plain LCD-1.54 board) everything keeps working with
// the physical buttons only.
static uint8_t touch_available = 0;
static uint8_t touch_prev_down = 0;
static volatile uint8_t touch_down_state = 0;
// Armed at every boot/deep-sleep wake and while the screen is off. Input is
// then swallowed until the panel reports a real finger release, so a finger
// held across a wake generates neither a down nor an up event and a fresh
// press is required (no phantom TOUCH_UP from the forced touch_prev_down=1).
static uint8_t touch_wait_release = 0;
static int64_t touch_last_us = 0;
static int     menu_first_row = 0;

// Shared menu geometry. The list ends at y=208; the hint bar starts at 212.
#define MENU_Y0       28
#define MENU_ROWH     30
#define MENU_VISIBLE  6
#define MENU_LIST_END (MENU_Y0 + MENU_ROWH * MENU_VISIBLE)
#define UI_BTN_Y      156
#define UI_BTN_H      48
#define UI_BTN_W      72
#define UI_CONFIRM_Y  156
#define UI_CONFIRM_H  48
#define UI_CONFIRM_W  90

// Regional menu redraw regions (dirty rendering). The page indicator lives in
// the top-right of the title bar; the title is limited to 112 px from x=8, so
// x >= MENU_PAGE_X is always indicator-only space, and the strip ends above
// the separator at y=24.
#define MENU_PAGE_X   128
#define MENU_PAGE_Y   2
#define MENU_PAGE_H   20
// Editor: the value cell is MAIN_FONT (25 px) at y=78 and the hint cell is
// DETAIL_FONT (13 px) at y=112. These strips cover both with margin; the row
// label at y=44, the separator at y=32 and the buttons at y=156 stay outside.
#define MENU_EDIT_VALUE_Y  72
#define MENU_EDIT_VALUE_H  34
#define MENU_EDIT_HINT_Y   108
#define MENU_EDIT_HINT_H   20

// Battery protection thresholds (LiPo): warn below 3.50V, cut the load below
// 3.25V sustained — deep discharge is what damages/swells the cell.
// (CC/CV charging + trickle pre-charge for very low cells is handled by the
// onboard charger chip in hardware.)
#define BATTERY_WARN_MV   3500
#define BATTERY_CUTOFF_MV 3250
#define BATTERY_EMPTY_MV  3000
// Official Waveshare BSP stepped voltage estimate (not a coulomb counter).
// The ETA6098 still handles the actual 4.2 V charge termination in hardware.
#define BATTERY_LEVEL_20_MV 3520
#define BATTERY_LEVEL_40_MV 3640
#define BATTERY_LEVEL_60_MV 3760
#define BATTERY_LEVEL_80_MV 3880
#define BATTERY_FULL_MV   4000
#define BATTERY_LEVEL_UPDATE_MV 100 // BSP-style hysteresis against step flapping
#define BATTERY_LEGACY_CHG_MV 4150 // fallback only when CHG_STAT is unavailable
#define UI_BATTERY_GAUGE_W 24
static uint8_t low_batt_count = 0;
uint8_t display_state = 0;
uint8_t display_state_old = 0;
uint8_t display_state_ready = 0;

volatile uint8_t refresh_screen = 1;

int8_t minute = 60;
int8_t second = 0;
int8_t charging_prev = 0;
static int8_t charge_stat_prev = 0;
int16_t battery_number = 0;

static QueueHandle_t button_queue;
static QueueHandle_t uart0_queue;

static QueueHandle_t gpio_evt_queue = NULL;

typedef enum {
    UI_EVT_TOUCH,
    UI_EVT_TOUCH_UP,
    UI_EVT_TOUCH_WAKE,   // two-tap-to-wake gesture completed while the LCD was off
    UI_EVT_PLUS_SHORT,
    UI_EVT_PLUS_LONG,
    UI_EVT_PWR_SHORT,
    UI_EVT_PWR_LONG,
    UI_EVT_PWR_OFF,
    UI_EVT_OK_SHORT,       // BOOT short: validate only while the editor shows OK
    UI_EVT_CONNECTING,
    UI_EVT_CONNECTED,
    UI_EVT_DISCONNECTED,
    UI_EVT_REFRESH,
    UI_EVT_STATS_CHANGED,   // BTC published a new per-slot stats snapshot
    UI_EVT_SETTINGS_CHANGED // BTC published per-slot autospin/catch settings
} ui_event_type_t;

typedef struct {
    ui_event_type_t type;
    int x;
    int y;
} ui_event_t;

static QueueHandle_t ui_event_queue = NULL;

static portMUX_TYPE ui_refresh_mux = portMUX_INITIALIZER_UNLOCKED;

static void ui_set_refresh(void) {
    portENTER_CRITICAL(&ui_refresh_mux);
    refresh_screen = 1;
    portEXIT_CRITICAL(&ui_refresh_mux);
}

static uint8_t ui_take_refresh(void) {
    portENTER_CRITICAL(&ui_refresh_mux);
    uint8_t value = refresh_screen;
    refresh_screen = 0;
    portEXIT_CRITICAL(&ui_refresh_mux);
    return value;
}

static void ui_clear_refresh(void) {
    portENTER_CRITICAL(&ui_refresh_mux);
    refresh_screen = 0;
    portEXIT_CRITICAL(&ui_refresh_mux);
}

static void ui_post_event(ui_event_type_t type, int x, int y);

TaskHandle_t xHandleMainTask = NULL;

static const char *TAG = "uart_events";

static uint8_t adv_config_done = 0;

uint16_t battery_handle_table[BATTERY_LAST_IDX];
uint16_t led_button_handle_table[LED_BUTTON_LAST_IDX];
uint16_t certificate_handle_table[CERT_LAST_IDX];

/* ---------------------------------------------------------------------------
 * Phase-C per-connection handshake and transport state.
 *
 * profiles.c owns the public slot (conn_id/BDA/cert state/settings/counters).
 * This private array owns the cryptographic material and GATT transport that
 * do not fit in the frozen public struct. An entry is valid only while its
 * profiles slot exists; cache entries are separate, per-BDA and RAM-only.
 * ------------------------------------------------------------------------- */
#define PGP_CERT_BUFFER_LEN 378
#define PGP_RECONNECT_CHALLENGE_LEN 32

typedef struct {
    uint8_t cert_buffer[PGP_CERT_BUFFER_LEN];
    uint16_t cert_len;
    bool has_reconnect_key;
    bool used_cached_session;
    uint8_t state_0_nonce[16];
    uint8_t the_challenge[16];
    uint8_t main_nonce[16];
    uint8_t outer_nonce[16];
    uint8_t session_key[16];
    uint8_t reconnect_challenge[PGP_RECONNECT_CHALLENGE_LEN];
} pgp_crypto_state_t;

typedef struct {
    bool in_use;
    uint16_t conn_id;
    esp_gatt_if_t gatts_if;
    uint8_t bda[PGP_BD_ADDR_LEN];
    uint32_t generation;
    prepare_type_env_t prepare;
    uint16_t mtu;
    bool notify;
    pgp_device_model_t model;
    pgp_crypto_state_t crypto;
    pgp_pp_conn_state_t pp;
} pgp_handshake_slot_t;

static pgp_handshake_slot_t pgp_handshake_slots[PGP_MAX_SLOTS];
static portMUX_TYPE pgp_handshake_mux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t pgp_handshake_generation;

typedef struct {
    bool valid;
    uint8_t bda[PGP_BD_ADDR_LEN];
    uint8_t session_key[16];
    uint8_t reconnect_challenge[PGP_RECONNECT_CHALLENGE_LEN];
    uint32_t last_used;
} pgp_session_cache_entry_t;

/* Reconnect caching is deliberately RAM-only: no new secret-bearing NVS
 * format is invented in phase C. A reboot therefore falls back to the full
 * authenticated handshake. Each BDA has independent key material. */
static pgp_session_cache_entry_t pgp_session_cache[PGP_KNOWN_DEVICES_MAX];
static uint32_t pgp_session_cache_clock;

static uint16_t pgp_ui_selected_conn_id = PGP_CONN_ID_EMPTY;
static bool pgp_adv_active;
static bool pgp_adv_start_pending;

typedef struct {
    uint16_t conn_id;
    uint32_t generation;
    bool broadcast;
    uint8_t value[2];
} pgp_button_request_t;

typedef struct {
    int slot;
    uint16_t conn_id;
    uint32_t generation;
    uint8_t bda[PGP_BD_ADDR_LEN];
    bool set_autospin;
    bool autospin;
    uint8_t catch_mode;
} pgp_profile_setting_request_t;

//in ESP32, bt_mac is base_mac + 2
uint8_t mac[6];
uint8_t bt_mac[6];

//uint8_t mac[] = {0x98, 0xB6, 0xE9, 0x13, 0xB5, 0x91};
//uint8_t bt_mac[] = {0x98, 0xB6, 0xE9, 0x13, 0xB5, 0x93};

static uint8_t raw_adv_data[] = {
    /* flags */
    0x02, 0x01, 0x06,
    /* device name */
    0x10, 0x09, 'P', 'o', 'k', 'e', 'm', 'o', 'n', ' ', 'G', 'O', ' ', 'P', 'l', 'u', 's',
    //0x0c, 0x09, 'P', 'o', 'k', 'e', 'm', 'o', 'n', ' ', 'P', 'B', 'P',
    0x06, 0x20, 0x62, 0x04, 0xC5, 0x21, 0x00
};
static uint8_t raw_scan_rsp_data[] = {
    /* flags */
    0x02, 0x01, 0x06,
    /* tx power */
    0x02, 0x0a, 0xeb,
    /* service uuid */
    0x03, 0x03, 0xFF, 0x00,
    /* complete list of 128-bit service UUIDs: companion control service
       bbe87709-5b89-4433-ab7f-8b8eef0d8e40 (little-endian) */
    0x11, 0x07, 0x40, 0x8e, 0x0d, 0xef, 0x8e, 0x8b, 0x7f, 0xab, 0x33, 0x44, 0x89, 0x5b, 0x09, 0x77, 0xe8, 0xbb
};


esp_ble_adv_params_t adv_params = {
    .adv_int_min = 0x20,
    .adv_int_max = 0x40,
    .adv_type = ADV_TYPE_IND,
    .own_addr_type = BLE_ADDR_TYPE_PUBLIC,
    .channel_map = ADV_CHNL_ALL,
    .adv_filter_policy = ADV_FILTER_ALLOW_SCAN_ANY_CON_ANY,
};

struct gatts_profile_inst {
    esp_gatts_cb_t gatts_cb;
    uint16_t gatts_if;
    uint16_t app_id;
    uint16_t conn_id;
    uint16_t service_handle;
    esp_gatt_srvc_id_t service_id;
    uint16_t char_handle;
    esp_bt_uuid_t char_uuid;
    esp_gatt_perm_t perm;
    esp_gatt_char_prop_t property;
    uint16_t descr_handle;
    esp_bt_uuid_t descr_uuid;
};

static void gatts_profile_event_handler(esp_gatts_cb_event_t event,
        esp_gatt_if_t gatts_if, esp_ble_gatts_cb_param_t *param);

/* One gatt-based profile one app_id and one gatts_if, this array will store the gatts_if returned by ESP_GATTS_REG_EVT */
static struct gatts_profile_inst pgp_profile_tab[PROFILE_NUM] = {
    [PROFILE_APP_IDX] =
    {
        .gatts_cb = gatts_profile_event_handler,
        .gatts_if = ESP_GATT_IF_NONE, /* Not get the gatt_if, so initial is ESP_GATT_IF_NONE */
    },
};

/* Service */
static const uint16_t primary_service_uuid = ESP_GATT_UUID_PRI_SERVICE;
static const uint16_t character_declaration_uuid = ESP_GATT_UUID_CHAR_DECLARE;
static const uint16_t character_client_config_uuid = ESP_GATT_UUID_CHAR_CLIENT_CONFIG;
static const uint8_t char_prop_read = ESP_GATT_CHAR_PROP_BIT_READ;
static const uint8_t char_prop_write = ESP_GATT_CHAR_PROP_BIT_WRITE;

static const uint8_t char_prop_read_notify = ESP_GATT_CHAR_PROP_BIT_READ | ESP_GATT_CHAR_PROP_BIT_NOTIFY;
static const uint8_t char_prop_notify = ESP_GATT_CHAR_PROP_BIT_NOTIFY;
static const uint8_t dummy_value[2] = {0x00, 0x00};


static const uint16_t GATTS_SERVICE_UUID_BATTERY = 0x180f;
static const uint16_t GATTS_CHAR_UUID_BATTERY_LEVEL = 0x2a19;
uint8_t battery_char_value[1] = {0x60};


static const esp_gatts_attr_db_t gatt_db_battery[BATTERY_LAST_IDX] = {

    // Service Declaration
    [IDX_BATTERY_SVC] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *) & primary_service_uuid, ESP_GATT_PERM_READ,
            sizeof (uint16_t), sizeof (GATTS_SERVICE_UUID_BATTERY), (uint8_t *) & GATTS_SERVICE_UUID_BATTERY}
    },

    /* Characteristic Declaration */
    [IDX_CHAR_BATTERY_LEVEL] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *) & character_declaration_uuid, ESP_GATT_PERM_READ,
            CHAR_DECLARATION_SIZE, CHAR_DECLARATION_SIZE, (uint8_t *) & char_prop_read_notify}
    },
    /* Characteristic Value */
    [IDX_CHAR_BATTERY_LEVEL_VAL] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *) & GATTS_CHAR_UUID_BATTERY_LEVEL, ESP_GATT_PERM_READ,
            MAX_VALUE_LENGTH, sizeof (battery_char_value), (uint8_t *) battery_char_value}
    },

    /* Client Characteristic Configuration Descriptor */
    [IDX_CHAR_BATTERY_LEVEL_CFG] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *) & character_client_config_uuid, ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE,
            sizeof (uint16_t), sizeof (dummy_value), (uint8_t *) dummy_value}
    },
};



//uuid in reversed order
uint8_t GATTS_SERVICE_UUID_LED_BUTTON[ESP_UUID_LEN_128] = {0xeb, 0x9a, 0x93, 0xb9, 0xb5, 0x82, 0x4c, 0x5c, 0xa3, 0x63, 0xcb, 0x67, 0x62, 0x4, 0xc5, 0x21};
uint8_t GATTS_CHAR_UUID_LED[ESP_UUID_LEN_128] = {0xec, 0x9a, 0x93, 0xb9, 0xb5, 0x82, 0x4c, 0x5c, 0xa3, 0x63, 0xcb, 0x67, 0x62, 0x4, 0xc5, 0x21};
uint8_t GATTS_CHAR_UUID_BUTTON[ESP_UUID_LEN_128] = {0xed, 0x9a, 0x93, 0xb9, 0xb5, 0x82, 0x4c, 0x5c, 0xa3, 0x63, 0xcb, 0x67, 0x62, 0x4, 0xc5, 0x21};
uint8_t GATTS_CHAR_UUID_UNKNOWN[ESP_UUID_LEN_128] = {0xee, 0x9a, 0x93, 0xb9, 0xb5, 0x82, 0x4c, 0x5c, 0xa3, 0x63, 0xcb, 0x67, 0x62, 0x4, 0xc5, 0x21};
uint8_t GATTS_CHAR_UUID_UPDATE_REQUEST[ESP_UUID_LEN_128] = {0xef, 0x9a, 0x93, 0xb9, 0xb5, 0x82, 0x4c, 0x5c, 0xa3, 0x63, 0xcb, 0x67, 0x62, 0x4, 0xc5, 0x21};
uint8_t GATTS_CHAR_UUID_FW_VERSION[ESP_UUID_LEN_128] = {0xf0, 0x9a, 0x93, 0xb9, 0xb5, 0x82, 0x4c, 0x5c, 0xa3, 0x63, 0xcb, 0x67, 0x62, 0x4, 0xc5, 0x21};

static const uint8_t led_char_value[100];

static const uint8_t button_value[2];

uint8_t GATTS_SERVICE_UUID_CERTIFICATE[ESP_UUID_LEN_128] = {0x37, 0x8e, 0xd, 0xef, 0x8e, 0x8b, 0x7f, 0xab, 0x33, 0x44, 0x89, 0x5b, 0x9, 0x77, 0xe8, 0xbb};
uint8_t GATTS_CHAR_UUID_CENTRAL_TO_SFIDA[ESP_UUID_LEN_128] = {0x38, 0x8e, 0xd, 0xef, 0x8e, 0x8b, 0x7f, 0xab, 0x33, 0x44, 0x89, 0x5b, 0x9, 0x77, 0xe8, 0xbb};
uint8_t GATTS_CHAR_UUID_SFIDA_COMMANDS[ESP_UUID_LEN_128] = {0x39, 0x8e, 0xd, 0xef, 0x8e, 0x8b, 0x7f, 0xab, 0x33, 0x44, 0x89, 0x5b, 0x9, 0x77, 0xe8, 0xbb};
uint8_t GATTS_CHAR_UUID_SFIDA_TO_CENTRAL[ESP_UUID_LEN_128] = {0x3a, 0x8e, 0xd, 0xef, 0x8e, 0x8b, 0x7f, 0xab, 0x33, 0x44, 0x89, 0x5b, 0x9, 0x77, 0xe8, 0xbb};
/*
  {ESP_GATT_AUTO_RSP/ESP_GATT_RSP_BY_APP},
  {uuid_length, uuid_val, attribute permission, max length of element, current length of element, element value array}
 */

static const esp_gatts_attr_db_t gatt_db_led_button[LED_BUTTON_LAST_IDX] = {
    // Service Declaration
    [IDX_LED_BUTTON_SVC] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *) & primary_service_uuid, ESP_GATT_PERM_READ,
            ESP_UUID_LEN_128, ESP_UUID_LEN_128, (uint8_t *) & GATTS_SERVICE_UUID_LED_BUTTON}
    },

    /* Characteristic Declaration */
    [IDX_CHAR_LED] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *) & character_declaration_uuid, ESP_GATT_PERM_READ,
            CHAR_DECLARATION_SIZE, CHAR_DECLARATION_SIZE, (uint8_t *) & char_prop_write}
    },
    [IDX_CHAR_LED_VAL] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_128, (uint8_t *) & GATTS_CHAR_UUID_LED, ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE,
            MAX_VALUE_LENGTH, sizeof (led_char_value), (uint8_t *) led_char_value}
    },


    [IDX_CHAR_BUTTON] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *) & character_declaration_uuid, ESP_GATT_PERM_READ,
            CHAR_DECLARATION_SIZE, CHAR_DECLARATION_SIZE, (uint8_t *) & char_prop_notify}
    },
    [IDX_CHAR_BUTTON_VAL] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_128, (uint8_t *) & GATTS_CHAR_UUID_BUTTON, ESP_GATT_PERM_READ,
            MAX_VALUE_LENGTH, sizeof (button_value), (uint8_t *) button_value}
    },

    /* Client Characteristic Configuration Descriptor */
    [IDX_CHAR_BUTTON_CFG] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *) & character_client_config_uuid, ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE,
            sizeof (uint16_t), sizeof (dummy_value), (uint8_t *) dummy_value}
    },

    /* Characteristic Declaration */
    [IDX_CHAR_UNKNOWN] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *) & character_declaration_uuid, ESP_GATT_PERM_READ,
            CHAR_DECLARATION_SIZE, CHAR_DECLARATION_SIZE, (uint8_t *) & char_prop_write}
    },
    [IDX_CHAR_UNKNOWN_VAL] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_128, (uint8_t *) & GATTS_CHAR_UUID_UNKNOWN, ESP_GATT_PERM_READ,
            MAX_VALUE_LENGTH, sizeof (led_char_value), (uint8_t *) led_char_value}
    },

    /* Characteristic Declaration */
    [IDX_CHAR_UPDATE_REQUEST] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *) & character_declaration_uuid, ESP_GATT_PERM_READ,
            CHAR_DECLARATION_SIZE, CHAR_DECLARATION_SIZE, (uint8_t *) & char_prop_write}
    },
    [IDX_CHAR_UPDATE_REQUEST_VAL] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_128, (uint8_t *) & GATTS_CHAR_UUID_UPDATE_REQUEST, ESP_GATT_PERM_READ,
            MAX_VALUE_LENGTH, sizeof (led_char_value), (uint8_t *) led_char_value}
    },

    /* Characteristic Declaration */
    [IDX_CHAR_FW_VERSION] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *) & character_declaration_uuid, ESP_GATT_PERM_READ,
            CHAR_DECLARATION_SIZE, CHAR_DECLARATION_SIZE, (uint8_t *) & char_prop_read}
    },
    [IDX_CHAR_FW_VERSION_VAL] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_128, (uint8_t *) & GATTS_CHAR_UUID_FW_VERSION, ESP_GATT_PERM_READ,
            MAX_VALUE_LENGTH, sizeof (led_char_value), (uint8_t *) led_char_value}
    },

};


static const esp_gatts_attr_db_t gatt_db_certificate[CERT_LAST_IDX] = {
    // Service Declaration
    [IDX_CERT_SVC] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *) & primary_service_uuid, ESP_GATT_PERM_READ,
            ESP_UUID_LEN_128, ESP_UUID_LEN_128, (uint8_t *) & GATTS_SERVICE_UUID_CERTIFICATE}
    },

    /* Characteristic Declaration */
    [IDX_CHAR_CENTRAL_TO_SFIDA] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *) & character_declaration_uuid, ESP_GATT_PERM_READ,
            CHAR_DECLARATION_SIZE, CHAR_DECLARATION_SIZE, (uint8_t *) & char_prop_write}
    },
    [IDX_CHAR_CENTRAL_TO_SFIDA_VAL] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_128, (uint8_t *) & GATTS_CHAR_UUID_CENTRAL_TO_SFIDA, ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE,
            MAX_VALUE_LENGTH, sizeof (led_char_value), (uint8_t *) led_char_value}
    },


    [IDX_CHAR_SFIDA_COMMANDS] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *) & character_declaration_uuid, ESP_GATT_PERM_READ,
            CHAR_DECLARATION_SIZE, CHAR_DECLARATION_SIZE, (uint8_t *) & char_prop_notify}
    },
    [IDX_CHAR_SFIDA_COMMANDS_VAL] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_128, (uint8_t *) & GATTS_CHAR_UUID_SFIDA_COMMANDS, ESP_GATT_PERM_READ,
            MAX_VALUE_LENGTH, sizeof (led_char_value), (uint8_t *) led_char_value}
    },

    /* Client Characteristic Configuration Descriptor */
    [IDX_CHAR_SFIDA_COMMANDS_CFG] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *) & character_client_config_uuid, ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE,
            sizeof (uint16_t), sizeof (dummy_value), (uint8_t *) dummy_value}
    },

    /* Characteristic Declaration */
    [IDX_CHAR_SFIDA_TO_CENTRAL] =
    {
        {ESP_GATT_AUTO_RSP},
        {ESP_UUID_LEN_16, (uint8_t *) & character_declaration_uuid, ESP_GATT_PERM_READ,
            CHAR_DECLARATION_SIZE, CHAR_DECLARATION_SIZE, (uint8_t *) & char_prop_read}
    },
    [IDX_CHAR_SFIDA_TO_CENTRAL_VAL] =
    {
        /* Each connection has its own certificate bytes. Respond from the
         * slot-owned buffer in ESP_GATTS_READ_EVT instead of sharing one
         * stack-backed attribute value between phones. */
        {ESP_GATT_RSP_BY_APP},
        {ESP_UUID_LEN_128, (uint8_t *) & GATTS_CHAR_UUID_SFIDA_TO_CENTRAL, ESP_GATT_PERM_READ,
            PGP_CERT_BUFFER_LEN, 0, NULL}
    },
};

const char *battery_char_names[] = {
    "BATTERY_SVC",
    "CHAR_BATTERY_LEVEL",
    "CHAR_BATTERY_LEVEL_VAL",
    "CHAR_BATTERY_LEVEL_CFG",
};

const char *led_button_char_names[] = {
    "LED_BUTTON_SVC",
    "CHAR_LED",
    "CHAR_LED_VAL",
    "CHAR_BUTTON",
    "CHAR_BUTTON_VAL",
    "CHAR_BUTTON_CFG,   "
    "CHAR_UNKNOWN",
    "CHAR_UNKNOWN_VAL",
    "CHAR_UPDATE_REQUEST",
    "CHAR_UPDATE_REQUEST_VAL",
    "CHAR_FW_VERSION",
    "CHAR_FW_VERSION_VAL"
};

const char *cert_char_names[] = {
    "CERT_SVC",
    "CHAR_CENTRAL_TO_SFIDA",
    "CHAR_CENTRAL_TO_SFIDA_VAL",
    "CHAR_SFIDA_COMMANDS",
    "CHAR_SFIDA_COMMANDS_VAL",
    "CHAR_SFIDA_COMMANDS_CFG",
    "CHAR_SFIDA_TO_CENTRAL",
    "CHAR_SFIDA_TO_CENTRAL_VAL"
};

const char *UNKNOWN_HANDLE_NAME = "<UNKNOWN HANDLE NAME>";

static int find_handle_index(uint16_t handle, uint16_t *handle_table, int count) {
    for (int i = 0; i < count; i++) {
        if (handle_table[i] == handle)
            return i;
    }
    return -1;
}

//for debugging

static const char *char_name_from_handle(uint16_t handle) {
    int idx;
    idx = find_handle_index(handle, battery_handle_table, BATTERY_LAST_IDX);
    if (idx >= 0)
        return battery_char_names[idx];
    idx = find_handle_index(handle, led_button_handle_table, LED_BUTTON_LAST_IDX);
    if (idx >= 0)
        return led_button_char_names[idx];

    idx = find_handle_index(handle, certificate_handle_table, CERT_LAST_IDX);
    if (idx >= 0)
        return cert_char_names[idx];

    if (pgp_pp_owns_handle(handle))
        return pgp_pp_char_name_from_handle(handle);

    return UNKNOWN_HANDLE_NAME;
}

static void pgp_secure_zero(void *ptr, size_t len)
{
    volatile uint8_t *p = (volatile uint8_t *)ptr;
    while (len-- > 0) {
        *p++ = 0;
    }
}

static int pgp_slot_index(uint16_t conn_id)
{
    for (int i = 0; i < PGP_MAX_SLOTS; i++) {
        pgp_slot_state_t *slot = profiles_get_by_idx(i);
        if (slot != NULL && slot->conn_id == conn_id) {
            return i;
        }
    }
    return -1;
}

static int pgp_active_slot_count(void)
{
    int count = 0;
    for (int i = 0; i < PGP_MAX_SLOTS; i++) {
        if (profiles_get_by_idx(i) != NULL) {
            count++;
        }
    }
    return count;
}

// Unique physical links across game and Companion GATT profiles. The Control
// helper excludes conn_ids already present in a game slot, preventing doubles.
static int pgp_total_connection_count(void)
{
    return pgp_active_slot_count() + control_active_link_count();
}

static bool pgp_any_game_link_done(void)
{
    for (int i = 0; i < PGP_MAX_SLOTS; i++) {
        pgp_slot_state_t *slot = profiles_get_by_idx(i);
        if (slot != NULL && slot->cert_state == PGP_CERT_DONE) {
            return true;
        }
    }
    return false;
}

/* Run on BTC only. Publish a coherent snapshot; the UI never dereferences a
 * profile slot or calls the unlocked frozen APIs from main_task. */
static void pgp_ui_publish(uint16_t conn_id)
{
    pgp_ui_state_snapshot_t next = { 0 };
    next.conn_id = PGP_CONN_ID_EMPTY;
    next.slot = -1;
    next.active_connections = (uint8_t)pgp_total_connection_count();

    int idx = pgp_slot_index(conn_id);
    if (idx < 0) {
        for (int i = 0; i < PGP_MAX_SLOTS; i++) {
            if (profiles_get_by_idx(i) != NULL) {
                idx = i;
                break;
            }
        }
    }

    pgp_slot_state_t *slot = idx >= 0 ? profiles_get_by_idx(idx) : NULL;
    if (slot != NULL) {
        next.conn_id = slot->conn_id;
        next.slot = idx;
        next.valid = true;
        next.settings_valid = slot->has_settings;
        next.autospin = slot->autospin;
        next.catch_mode = slot->catch_mode;
        portENTER_CRITICAL(&pgp_handshake_mux);
        for (int i = 0; i < PGP_MAX_SLOTS; i++) {
            if (pgp_handshake_slots[i].in_use &&
                pgp_handshake_slots[i].conn_id == slot->conn_id) {
                next.generation = pgp_handshake_slots[i].generation;
                memcpy(next.bda, pgp_handshake_slots[i].bda, PGP_BD_ADDR_LEN);
                break;
            }
        }
        portEXIT_CRITICAL(&pgp_handshake_mux);
    }

    /* Home and Lock show the sum of every current phone session, using the
     * same stats entries as Companion rather than the last event's slot. */
    stats_sum_active_sessions(&next.stats);

    bool stats_changed;
    bool settings_changed;
    portENTER_CRITICAL(&pgp_ui_snapshot_mux);
    stats_changed = pgp_ui_snapshot.valid != next.valid ||
                    pgp_ui_snapshot.conn_id != next.conn_id ||
                    pgp_ui_snapshot.slot != next.slot ||
                    pgp_ui_snapshot.generation != next.generation ||
                    memcmp(pgp_ui_snapshot.bda, next.bda, PGP_BD_ADDR_LEN) != 0 ||
                    pgp_ui_snapshot.stats.caught != next.stats.caught ||
                    pgp_ui_snapshot.stats.fled != next.stats.fled ||
                    pgp_ui_snapshot.stats.spin != next.stats.spin;
    settings_changed = pgp_ui_snapshot.valid != next.valid ||
                       pgp_ui_snapshot.conn_id != next.conn_id ||
                       pgp_ui_snapshot.slot != next.slot ||
                       pgp_ui_snapshot.generation != next.generation ||
                       memcmp(pgp_ui_snapshot.bda, next.bda, PGP_BD_ADDR_LEN) != 0 ||
                       pgp_ui_snapshot.active_connections != next.active_connections ||
                       pgp_ui_snapshot.settings_valid != next.settings_valid ||
                       pgp_ui_snapshot.autospin != next.autospin ||
                       pgp_ui_snapshot.catch_mode != next.catch_mode;
    next.stats_revision = pgp_ui_snapshot.stats_revision + (stats_changed ? 1u : 0u);
    next.settings_revision = pgp_ui_snapshot.settings_revision + (settings_changed ? 1u : 0u);
    pgp_ui_snapshot = next;
    pgp_ui_selected_conn_id = next.valid ? next.conn_id : PGP_CONN_ID_EMPTY;
    portEXIT_CRITICAL(&pgp_ui_snapshot_mux);

    if (stats_changed) {
        ui_post_event(UI_EVT_STATS_CHANGED, 0, 0);
    }
    if (settings_changed) {
        ui_post_event(UI_EVT_SETTINGS_CHANGED, 0, 0);
    }
}

static void pgp_ui_connection_state_publish(void)
{
    if (pgp_active_slot_count() == 0) {
        ui_post_event(UI_EVT_DISCONNECTED, 0, 0);
    } else if (pgp_any_game_link_done()) {
        ui_post_event(UI_EVT_CONNECTED, 0, 0);
    } else {
        ui_post_event(UI_EVT_CONNECTING, 0, 0);
    }
}

static void pgp_session_cache_erase(const uint8_t bda[PGP_BD_ADDR_LEN])
{
    for (int i = 0; i < PGP_KNOWN_DEVICES_MAX; i++) {
        pgp_session_cache_entry_t *entry = &pgp_session_cache[i];
        if (entry->valid && memcmp(entry->bda, bda, PGP_BD_ADDR_LEN) == 0) {
            pgp_secure_zero(entry, sizeof(*entry));
        }
    }
}

static pgp_session_cache_entry_t *pgp_session_cache_find(const uint8_t bda[PGP_BD_ADDR_LEN])
{
    for (int i = 0; i < PGP_KNOWN_DEVICES_MAX; i++) {
        pgp_session_cache_entry_t *entry = &pgp_session_cache[i];
        if (!entry->valid || memcmp(entry->bda, bda, PGP_BD_ADDR_LEN) != 0) {
            continue;
        }
        if (!pgp_buf_nonzero(entry->session_key, sizeof(entry->session_key)) ||
            !pgp_buf_nonzero(entry->reconnect_challenge, sizeof(entry->reconnect_challenge))) {
            pgp_secure_zero(entry, sizeof(*entry));
            return NULL;
        }
        entry->last_used = ++pgp_session_cache_clock;
        return entry;
    }
    return NULL;
}

static void pgp_session_cache_store(const uint8_t bda[PGP_BD_ADDR_LEN],
                                    const uint8_t session_key[16],
                                    const uint8_t reconnect_challenge[PGP_RECONNECT_CHALLENGE_LEN])
{
    static const uint8_t zero_bda[PGP_BD_ADDR_LEN] = { 0 };
    if (memcmp(bda, zero_bda, PGP_BD_ADDR_LEN) == 0) {
        return;
    }

    pgp_session_cache_entry_t *entry = NULL;
    for (int i = 0; i < PGP_KNOWN_DEVICES_MAX; i++) {
        if (pgp_session_cache[i].valid &&
            memcmp(pgp_session_cache[i].bda, bda, PGP_BD_ADDR_LEN) == 0) {
            entry = &pgp_session_cache[i];
            break;
        }
        if (entry == NULL && !pgp_session_cache[i].valid) {
            entry = &pgp_session_cache[i];
        }
    }
    if (entry == NULL) {
        entry = &pgp_session_cache[0];
        for (int i = 1; i < PGP_KNOWN_DEVICES_MAX; i++) {
            if (pgp_session_cache[i].last_used < entry->last_used) {
                entry = &pgp_session_cache[i];
            }
        }
    }

    pgp_secure_zero(entry, sizeof(*entry));
    entry->valid = true;
    memcpy(entry->bda, bda, PGP_BD_ADDR_LEN);
    memcpy(entry->session_key, session_key, sizeof(entry->session_key));
    memcpy(entry->reconnect_challenge, reconnect_challenge, sizeof(entry->reconnect_challenge));
    entry->last_used = ++pgp_session_cache_clock;
}

static void pgp_handshake_clear(int idx)
{
    if (idx < 0 || idx >= PGP_MAX_SLOTS) {
        return;
    }
    pgp_handshake_slot_t *state = &pgp_handshake_slots[idx];
    uint8_t *prepare_buf;

    /* Mark the transport invalid before releasing any memory so the button
     * task cannot acquire a new target from this generation. */
    portENTER_CRITICAL(&pgp_handshake_mux);
    state->in_use = false;
    prepare_buf = state->prepare.prepare_buf;
    state->prepare.prepare_buf = NULL;
    pgp_secure_zero(state, sizeof(*state));
    state->conn_id = PGP_CONN_ID_EMPTY;
    state->gatts_if = ESP_GATT_IF_NONE;
    portEXIT_CRITICAL(&pgp_handshake_mux);

    if (prepare_buf != NULL) {
        pgp_secure_zero(prepare_buf, PREPARE_BUF_MAX_SIZE);
        free(prepare_buf);
    }
}

static void pgp_handshake_clear_conn(uint16_t conn_id);

static void pgp_handshake_start(uint16_t conn_id, esp_gatt_if_t gatts_if,
                                const uint8_t bda[PGP_BD_ADDR_LEN])
{
    int idx = pgp_slot_index(conn_id);
    if (idx < 0) {
        return;
    }

    /* Defensive conn_id reclaim can never leave a second live context for
     * the same stack-global id, even after an external profile reset. */
    pgp_handshake_clear_conn(conn_id);
    pgp_handshake_clear(idx);
    pgp_handshake_slot_t *state = &pgp_handshake_slots[idx];
    uint32_t generation = ++pgp_handshake_generation;
    if (generation == 0) {
        generation = ++pgp_handshake_generation;
    }

    portENTER_CRITICAL(&pgp_handshake_mux);
    pgp_secure_zero(state, sizeof(*state));
    state->conn_id = conn_id;
    state->gatts_if = gatts_if;
    memcpy(state->bda, bda, PGP_BD_ADDR_LEN);
    state->generation = generation;
    state->model = pgp_active_model;
    pgp_pp_conn_reset(&state->pp);
    state->in_use = true;
    portEXIT_CRITICAL(&pgp_handshake_mux);

    pgp_session_cache_entry_t *cached = pgp_session_cache_find(bda);
    if (cached != NULL) {
        memcpy(state->crypto.session_key, cached->session_key, sizeof(state->crypto.session_key));
        memcpy(state->crypto.reconnect_challenge, cached->reconnect_challenge,
               sizeof(state->crypto.reconnect_challenge));
        state->crypto.has_reconnect_key = true;
        state->crypto.used_cached_session = true;
    }
}

/* BTC only: all callers are GATTS/GAP callbacks or the BTC workitem below. */
static pgp_handshake_slot_t *pgp_handshake_get(uint16_t conn_id)
{
    int idx = pgp_slot_index(conn_id);
    if (idx < 0) {
        return NULL;
    }
    pgp_handshake_slot_t *state = &pgp_handshake_slots[idx];
    bool valid;
    portENTER_CRITICAL(&pgp_handshake_mux);
    valid = state->in_use && state->conn_id == conn_id;
    portEXIT_CRITICAL(&pgp_handshake_mux);
    return valid ? state : NULL;
}

static void pgp_handshake_clear_conn(uint16_t conn_id)
{
    for (int i = 0; i < PGP_MAX_SLOTS; i++) {
        uint16_t current;
        bool in_use;
        portENTER_CRITICAL(&pgp_handshake_mux);
        current = pgp_handshake_slots[i].conn_id;
        in_use = pgp_handshake_slots[i].in_use;
        portEXIT_CRITICAL(&pgp_handshake_mux);
        if (in_use && current == conn_id) {
            pgp_handshake_clear(i);
        }
    }
}

/* CONTROL_OP_RESET_CLIENT_STATES/FORGET_PAIRINGS can clear profile slots from
 * control.c. Reconcile our private transport/crypto state after every handled
 * control event so no key or prepare buffer outlives its public slot. */
static void pgp_handshake_reconcile(void)
{
    for (int i = 0; i < PGP_MAX_SLOTS; i++) {
        uint16_t conn_id;
        bool in_use;
        portENTER_CRITICAL(&pgp_handshake_mux);
        conn_id = pgp_handshake_slots[i].conn_id;
        in_use = pgp_handshake_slots[i].in_use;
        portEXIT_CRITICAL(&pgp_handshake_mux);
        if (in_use && pgp_slot_index(conn_id) < 0) {
            pgp_handshake_clear(i);
        }
    }
}

/* Strong phase-B hook. Live links are never erased underneath their profile:
 * refusing the operation makes known_devices_forget/eviction fail safely.
 * Offline cache entries and stale slot state are zeroed before reuse. */
bool pokecube_erase_session_keys(const uint8_t bda[PGP_BD_ADDR_LEN])
{
    if (bda == NULL) {
        return false;
    }

    for (int i = 0; i < PGP_MAX_SLOTS; i++) {
        bool matches;
        uint16_t conn_id;
        portENTER_CRITICAL(&pgp_handshake_mux);
        matches = pgp_handshake_slots[i].in_use &&
                  memcmp(pgp_handshake_slots[i].bda, bda, PGP_BD_ADDR_LEN) == 0;
        conn_id = pgp_handshake_slots[i].conn_id;
        portEXIT_CRITICAL(&pgp_handshake_mux);
        if (matches && pgp_slot_index(conn_id) >= 0) {
            return false;
        }
    }

    for (int i = 0; i < PGP_MAX_SLOTS; i++) {
        bool matches;
        portENTER_CRITICAL(&pgp_handshake_mux);
        matches = pgp_handshake_slots[i].in_use &&
                  memcmp(pgp_handshake_slots[i].bda, bda, PGP_BD_ADDR_LEN) == 0;
        portEXIT_CRITICAL(&pgp_handshake_mux);
        if (matches) {
            pgp_handshake_clear(i);
        }
    }
    pgp_session_cache_erase(bda);
    return true;
}

/* Used by auto_button_task, which is not a BTC caller and therefore must not
 * call profiles_get_slot. Copy only validated transport targets under the
 * transport lock; targeted requests also carry a generation to reject stale
 * conn_id reuse after disconnect. */
static size_t pgp_button_targets(const pgp_button_request_t *request,
                                 esp_gatt_if_t *gatts_ifs,
                                 uint16_t *conn_ids, size_t capacity)
{
    size_t count = 0;
    portENTER_CRITICAL(&pgp_handshake_mux);
    for (int i = 0; i < PGP_MAX_SLOTS && count < capacity; i++) {
        pgp_handshake_slot_t *state = &pgp_handshake_slots[i];
        if (!state->in_use) {
            continue;
        }
        if (request->broadcast ||
            (state->conn_id == request->conn_id && state->generation == request->generation)) {
            gatts_ifs[count] = state->gatts_if;
            conn_ids[count] = state->conn_id;
            count++;
        }
    }
    portEXIT_CRITICAL(&pgp_handshake_mux);
    return count;
}

static void pgp_queue_button(uint16_t conn_id, uint32_t generation, bool broadcast,
                             uint8_t value0, uint8_t value1)
{
    if (button_queue == NULL) {
        return;
    }
    pgp_button_request_t request = {
        .conn_id = conn_id,
        .generation = generation,
        .broadcast = broadcast,
        .value = { value0, value1 },
    };
    if (xQueueSend(button_queue, &request, 0) != pdTRUE) {
        ESP_LOGW(GATTS_TABLE_TAG, "button request dropped (queue full)");
    }
}

static void pgp_profile_setting_btc_handler(void *context)
{
    pgp_profile_setting_request_t *request = context;
    bool transport_valid = false;
    portENTER_CRITICAL(&pgp_handshake_mux);
    for (int i = 0; i < PGP_MAX_SLOTS; i++) {
        if (pgp_handshake_slots[i].in_use &&
            pgp_handshake_slots[i].conn_id == request->conn_id &&
            pgp_handshake_slots[i].generation == request->generation &&
            memcmp(pgp_handshake_slots[i].bda, request->bda, PGP_BD_ADDR_LEN) == 0) {
            transport_valid = true;
            break;
        }
    }
    portEXIT_CRITICAL(&pgp_handshake_mux);

    pgp_slot_state_t *slot = profiles_get_by_idx(request->slot);
    if (transport_valid && slot != NULL && slot->conn_id == request->conn_id &&
        memcmp(slot->bda, request->bda, PGP_BD_ADDR_LEN) == 0) {
        bool ok = request->set_autospin
                      ? profiles_set_autospin(request->slot, request->autospin)
                      : profiles_set_catch_mode(request->slot, request->catch_mode);
        if (!ok) {
            /* Frozen setters leave the RAM value applied on persist failure. */
            ESP_LOGW(GATTS_TABLE_TAG, "per-slot setting rejected or not persisted");
        }
    } else {
        ESP_LOGW(GATTS_TABLE_TAG, "stale per-slot setting request ignored");
    }
    pgp_ui_publish(request->conn_id);
    free(request);
}

static bool pgp_post_profile_setting(int slot, uint16_t conn_id, uint32_t generation,
                                     const uint8_t bda[PGP_BD_ADDR_LEN], bool set_autospin,
                                     bool autospin, uint8_t catch_mode)
{
    pgp_profile_setting_request_t *request = calloc(1, sizeof(*request));
    if (request == NULL) {
        return false;
    }
    request->slot = slot;
    request->conn_id = conn_id;
    request->generation = generation;
    memcpy(request->bda, bda, PGP_BD_ADDR_LEN);
    request->set_autospin = set_autospin;
    request->autospin = autospin;
    request->catch_mode = catch_mode;

    if (!pgp_post_btc(pgp_profile_setting_btc_handler, request)) {
        free(request);
        return false;
    }
    return true;
}

/* UI-directed restarts also need the phase-B lifetime flush, but must not
 * call that BTC-only API from main_task. A serial number makes completion
 * unambiguous even when an older request times out and finishes later. */
static volatile bool pgp_lifetime_flush_pending;
static volatile uint32_t pgp_lifetime_flush_request_serial;
static volatile uint32_t pgp_lifetime_flush_done_serial;
static volatile bool pgp_lifetime_flush_done_ok;

static void pgp_lifetime_flush_btc_handler(void *context)
{
    uint32_t serial = (uint32_t)(uintptr_t)context;
    bool ok = lifetime_stats_flush_all_checked();
    /* Publish the result before the completion serial: a waiter that observes
     * its serial can therefore also trust the accompanying Boolean result. */
    pgp_lifetime_flush_done_ok = ok;
    pgp_lifetime_flush_done_serial = serial;
    pgp_lifetime_flush_pending = false;
}

static bool pgp_flush_lifetime_from_ui(int64_t timeout_us)
{
    /* All current callers are serialized through main_task. */
    if (pgp_lifetime_flush_pending) {
        return false;
    }
    uint32_t serial = ++pgp_lifetime_flush_request_serial;
    if (serial == 0) {
        serial = ++pgp_lifetime_flush_request_serial;
    }
    pgp_lifetime_flush_pending = true;
    pgp_lifetime_flush_done_ok = false;

    bool posted = pgp_post_btc(pgp_lifetime_flush_btc_handler,
                               (void *)(uintptr_t)serial);
    if (!posted) {
        pgp_lifetime_flush_pending = false;
        return false;
    }

    int64_t deadline = esp_timer_get_time() + timeout_us;
    while (pgp_lifetime_flush_done_serial != serial && esp_timer_get_time() < deadline) {
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    if (pgp_lifetime_flush_done_serial != serial) {
        return false; // no matching completion observed before the deadline
    }
    return pgp_lifetime_flush_done_ok;
}

static bool pgp_restart_from_ui(void)
{
    /* Gate the restart on the checked lifetime result before the final UI
     * flush. On failure the caller keeps running and no new profile slot has
     * been synchronously persisted by this helper. */
    if (!pgp_flush_lifetime_from_ui(1000000LL)) {
        ESP_LOGW(GATTS_TABLE_TAG,
                 "checked lifetime flush failed, busy, or timed out; restart aborted to avoid possible lifetime-data loss");
        fflush(stdout);
        return false;
    }
    nvs_write();
    ESP_LOGI(GATTS_TABLE_TAG, "checked lifetime flush succeeded; restarting");
    fflush(stdout);
    esp_restart();
    return true; // host mocks may return from esp_restart()
}

static void pgp_flush_lifetime_before_sleep(void)
{
    /* Power-off and battery protection still proceed on failure; 100 ms keeps
     * the sleep path responsive while allowing the normal BTC/NVS flush. */
    if (!pgp_flush_lifetime_from_ui(100000LL)) {
        ESP_LOGW(GATTS_TABLE_TAG,
                 "checked lifetime flush failed, busy, or timed out before sleep; safety power action continues; possible data loss of pending lifetime stats");
        fflush(stdout); // the battery rail may be removed immediately after return
    }
}

_Static_assert(sizeof(struct challenge_data) == PGP_CERT_BUFFER_LEN,
               "certificate buffer size drift");

static void pgp_generate_first_challenge(pgp_handshake_slot_t *state)
{
    pgp_secure_zero(&state->crypto, sizeof(state->crypto));
    generate_nonce(state->crypto.the_challenge);
    generate_nonce(state->crypto.main_nonce);
    generate_nonce(state->crypto.session_key);
    generate_nonce(state->crypto.outer_nonce);
    generate_chal_0(bt_mac,
                    state->crypto.the_challenge,
                    state->crypto.main_nonce,
                    state->crypto.session_key,
                    state->crypto.outer_nonce,
                    (struct challenge_data *)state->crypto.cert_buffer);
    state->crypto.cert_len = PGP_CERT_BUFFER_LEN;
}

/* Same decrypt/hash construction as decrypt_next(), but without that legacy
 * function's hex dumps and with the authentication result returned to the
 * caller. No session key, challenge, decrypted block or hash is logged. */
static bool pgp_decrypt_next_verified(const uint8_t *data, const uint8_t key[16],
                                      uint8_t output[16])
{
    struct next_challenge challenge;
    AES_Context ctx;
    uint8_t encrypted_nonce[16] = { 0 };
    uint8_t hash[16] = { 0 };
    bool valid;

    memcpy(&challenge, data, sizeof(challenge));
    aes_setkey(&ctx, key);
    aes_ctr(&ctx, challenge.nonce, challenge.encrypted_challenge, 16, output);
    encrypt_block(&ctx, challenge.encrypted_hash, challenge.nonce, encrypted_nonce);
    aes_hash(&ctx, challenge.nonce, output, 16, hash);
    valid = memcmp(hash, encrypted_nonce, sizeof(hash)) == 0;

    pgp_secure_zero(&challenge, sizeof(challenge));
    pgp_secure_zero(&ctx, sizeof(ctx));
    pgp_secure_zero(encrypted_nonce, sizeof(encrypted_nonce));
    pgp_secure_zero(hash, sizeof(hash));
    return valid;
}

static void pgp_emit_counter_event(uint16_t conn_id, lifetime_stat_t kind, pgp_event_t type)
{
    switch (kind) {
        case LIFETIME_CAUGHT:
            profiles_increment_caught(conn_id);
            break;
        case LIFETIME_FLED:
            profiles_increment_fled(conn_id);
            break;
        case LIFETIME_SPIN:
            profiles_increment_spin(conn_id);
            break;
        case LIFETIME_BAG_FULL:
            profiles_increment_bag_full(conn_id);
            break;
        case LIFETIME_BOX_FULL:
            profiles_increment_box_full(conn_id);
            break;
        case LIFETIME_BALLS_EMPTY:
            profiles_increment_balls_empty(conn_id);
            break;
        default:
            return;
    }
    control_emit_game_event(type, conn_id);
}

/* BTC only: static response storage keeps the large ATT response off the
 * small BTC stack. IDF deep-copies the response before send_response returns;
 * wipe our copy immediately so certificate bytes do not linger here. */
static esp_gatt_status_t pgp_send_cert_read(esp_gatt_if_t gatts_if,
                                             pgp_handshake_slot_t *state,
                                             esp_ble_gatts_cb_param_t *param)
{
    static esp_gatt_rsp_t response;
    uint16_t offset = param->read.offset;
    uint16_t len = 0;
    esp_gatt_status_t status = ESP_GATT_OK;

    memset(&response, 0, sizeof(response));
    if (offset > state->crypto.cert_len) {
        status = ESP_GATT_INVALID_OFFSET;
    } else {
        len = state->crypto.cert_len - offset;
        uint16_t mtu = state->mtu != 0 ? state->mtu : 23;
        uint16_t max_len = mtu > 1 ? (uint16_t)(mtu - 1) : 0;
        if (len > max_len) {
            len = max_len;
        }
        if (len > sizeof(response.attr_value.value)) {
            len = sizeof(response.attr_value.value);
        }
        if (len > 0) {
            memcpy(response.attr_value.value, state->crypto.cert_buffer + offset, len);
        }
    }

    response.attr_value.handle = param->read.handle;
    response.attr_value.offset = offset;
    response.attr_value.len = len;
    response.attr_value.auth_req = ESP_GATT_AUTH_REQ_NONE;
    if (param->read.need_rsp) {
        esp_ble_gatts_send_response(gatts_if, param->read.conn_id,
                                    param->read.trans_id, status, &response);
    }
    pgp_secure_zero(&response, sizeof(response));
    return status;
}

static bool ble_is_bonded(const esp_bd_addr_t bda) {
    int dev_num = esp_ble_get_bond_device_num();
    if (dev_num <= 0) return false;
    if (dev_num > CONFIG_BT_SMP_MAX_BONDS) dev_num = CONFIG_BT_SMP_MAX_BONDS;
    static esp_ble_bond_dev_t dev_list[CONFIG_BT_SMP_MAX_BONDS];
    if (esp_ble_get_bond_device_list(&dev_num, dev_list) != ESP_OK) return false;
    for (int i = 0; i < dev_num; i++) {
        if (memcmp(dev_list[i].bd_addr, bda, ESP_BD_ADDR_LEN) == 0) return true;
    }
    return false;
}

/* BTC only. This is the single PGP advertising gate: no empty MAC, honor
 * adv_enabled, and stop at the configured unique physical-connection target
 * (game + Companion). Forget pairings also closes the gate during erase. */
static bool pgp_advertising_should_start(void)
{
    const control_settings_t *settings = control_get_settings();
    uint8_t max_connections = settings->max_connections;
    if (max_connections < PGP_MAX_CONNECTIONS_MIN) max_connections = PGP_MAX_CONNECTIONS_MIN;
    if (max_connections > PGP_MAX_CONNECTIONS_MAX) max_connections = PGP_MAX_CONNECTIONS_MAX;
    return !control_forget_pairings_pending() && pgp_keys_valid && settings->adv_enabled &&
           pgp_total_connection_count() < max_connections;
}

/* Request a stop through the same BTC-owned state machine as the gate. The
 * completed state is changed only by the GAP completion callback. */
void pgp_stop_advertising(void)
{
    if (!pgp_adv_active && !pgp_adv_start_pending) {
        return;
    }
    esp_err_t err = esp_ble_gap_stop_advertising();
    if (err != ESP_OK) {
        ESP_LOGE(GATTS_TABLE_TAG, "advertising stop failed: %s", esp_err_to_name(err));
    } else {
        /* A start completion can still arrive; the start callback re-evaluates
         * the gate and contains it if the stop was requested by that gate. */
        pgp_adv_start_pending = false;
    }
}

bool pgp_advertising_active(void)
{
    return pgp_adv_active;
}

void pgp_start_advertising(void)
{
    static bool no_keys_warned;
    bool should_start = pgp_advertising_should_start();

    if (!pgp_keys_valid && !no_keys_warned) {
        ESP_LOGW(GATTS_TABLE_TAG, "advertising blocked: no configured PGP profile");
        no_keys_warned = true;
    } else if (pgp_keys_valid) {
        no_keys_warned = false;
    }

    if (should_start) {
        if (!pgp_adv_active && !pgp_adv_start_pending) {
            pgp_adv_start_pending = true;
            esp_err_t err = esp_ble_gap_start_advertising(&adv_params);
            if (err != ESP_OK) {
                pgp_adv_start_pending = false;
                ESP_LOGE(GATTS_TABLE_TAG, "advertising start failed: %s", esp_err_to_name(err));
            }
        }
    } else {
        pgp_stop_advertising();
    }
}

static void pgp_stop_advertising_btc_handler(void *context)
{
    (void)context;
    pgp_stop_advertising();
}

static void pgp_start_advertising_btc_handler(void *context)
{
    (void)context;
    pgp_start_advertising();
}

static void gap_event_handler(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *param) {
    switch (event) {
        case ESP_GAP_BLE_ADV_DATA_RAW_SET_COMPLETE_EVT:
            adv_config_done &= (~ADV_CONFIG_FLAG);
            if (adv_config_done == 0) {
                pgp_start_advertising();
            }
            break;
        case ESP_GAP_BLE_SCAN_RSP_DATA_RAW_SET_COMPLETE_EVT:
            adv_config_done &= (~SCAN_RSP_CONFIG_FLAG);
            if (adv_config_done == 0) {
                pgp_start_advertising();
            }
            break;
        case ESP_GAP_BLE_ADV_START_COMPLETE_EVT:
            pgp_adv_start_pending = false;
            if (param->adv_start_cmpl.status != ESP_BT_STATUS_SUCCESS) {
                pgp_adv_active = false;
                ESP_LOGE(GATTS_TABLE_TAG, "advertising start failed");
            } else {
                pgp_adv_active = true;
                ESP_LOGI(GATTS_TABLE_TAG, "advertising start successfully");
                // UI rendering is owned by main_task.
                ui_post_event(UI_EVT_REFRESH, 0, 0);
                /* Re-evaluate after every completed start. This also contains
                 * a start that became invalid while the stack request was in
                 * flight, without bypassing the common gate. */
                pgp_start_advertising();
            }
            break;
        case ESP_GAP_BLE_ADV_STOP_COMPLETE_EVT:
            pgp_adv_start_pending = false;
            if (param->adv_stop_cmpl.status != ESP_BT_STATUS_SUCCESS) {
                ESP_LOGE(GATTS_TABLE_TAG, "Advertising stop failed");
            } else {
                pgp_adv_active = false;
                ESP_LOGI(GATTS_TABLE_TAG, "Stop adv successfully\n");
            }
            break;
        case ESP_GAP_BLE_SEC_REQ_EVT:
            // Le telephone initie le pairing : accepter la demande de securite (Just Works).
            ESP_LOGI(GATTS_TABLE_TAG, "security request received, accepting");
            esp_ble_gap_security_rsp(param->ble_security.ble_req.bd_addr, true);
            break;
        case ESP_GAP_BLE_AUTH_CMPL_EVT:
            ESP_LOGI(GATTS_TABLE_TAG, "auth completed: success=%d", param->ble_security.auth_cmpl.success);
            if (!param->ble_security.auth_cmpl.success) {
                // Bond probablement desynchronise (ex: NVS effacee) : on le supprime pour
                // que le prochain appairage reparte a zero des deux cotes.
                esp_ble_remove_bond_device(param->ble_security.auth_cmpl.bd_addr);
            }
            break;
        case ESP_GAP_BLE_UPDATE_CONN_PARAMS_EVT:
            ESP_LOGI(GATTS_TABLE_TAG, "update connection params status = %d, min_int = %d, max_int = %d,conn_int = %d,latency = %d, timeout = %d",
                    param->update_conn_params.status,
                    param->update_conn_params.min_int,
                    param->update_conn_params.max_int,
                    param->update_conn_params.conn_int,
                    param->update_conn_params.latency,
                    param->update_conn_params.timeout);
            break;
        default:
            break;
    }
}

void pgp_prepare_write_event_env(esp_gatt_if_t gatts_if, prepare_type_env_t *prepare_write_env, esp_ble_gatts_cb_param_t *param) {
    if (prepare_write_env == NULL || param == NULL) {
        return;
    }
    ESP_LOGI(GATTS_TABLE_TAG, "prepare write, handle = %d, value len = %d", param->write.handle, param->write.len);
    esp_gatt_status_t status = ESP_GATT_OK;

    if (prepare_write_env->prepare_buf == NULL) {
        prepare_write_env->handle = param->write.handle;
        prepare_write_env->prepare_buf = (uint8_t *)calloc(PREPARE_BUF_MAX_SIZE, sizeof(uint8_t));
        prepare_write_env->prepare_len = 0;
        if (prepare_write_env->prepare_buf == NULL) {
            ESP_LOGE(GATTS_TABLE_TAG, "%s, Gatt_server prep no mem", __func__);
            status = ESP_GATT_NO_RESOURCES;
        }
    } else if (prepare_write_env->handle != param->write.handle) {
        /* One prepare transaction belongs to one attribute and one conn_id. */
        status = ESP_GATT_INVALID_OFFSET;
    }

    if (status == ESP_GATT_OK && param->write.offset > PREPARE_BUF_MAX_SIZE) {
        status = ESP_GATT_INVALID_OFFSET;
    } else if (status == ESP_GATT_OK &&
               param->write.len > PREPARE_BUF_MAX_SIZE - param->write.offset) {
        status = ESP_GATT_INVALID_ATTR_LEN;
    }

    /* Keep the legacy prepare-response behavior (including SUOTA/update
     * handles) unchanged. The per-connection buffer and bounds checks above
     * are the phase-C migration, not a SUOTA protocol change. */
    if (status != ESP_GATT_OK || prepare_write_env->prepare_buf == NULL) {
        return;
    }
    if (param->write.len > 0) {
        if (param->write.value == NULL) {
            return;
        }
        memcpy(prepare_write_env->prepare_buf + param->write.offset,
               param->write.value, param->write.len);
    }
    uint16_t end = (uint16_t)(param->write.offset + param->write.len);
    if (end > prepare_write_env->prepare_len) {
        prepare_write_env->prepare_len = end;
    }
}

//prepare_write_env->prepare_buf
//param->write.len
//param->write.conn_id

static esp_gatt_status_t pgp_send_handshake_notify(esp_gatt_if_t gatts_if,
                                                    uint16_t conn_id,
                                                    uint8_t notify_data[4])
{
    esp_err_t err = esp_ble_gatts_send_indicate(
        gatts_if, conn_id, certificate_handle_table[IDX_CHAR_SFIDA_COMMANDS_VAL],
        4, notify_data, false);
    return err == ESP_OK ? ESP_GATT_OK : ESP_GATT_NO_RESOURCES;
}

static esp_gatt_status_t pgp_handshake_auth_fail(pgp_slot_state_t *slot,
                                                  pgp_handshake_slot_t *state)
{
    /* A failed cached reconnect must not be retried forever with the same
     * key. Keep the transport/prepare transaction alive, but destroy all
     * cryptographic material and return to a full-handshake state. */
    pgp_session_cache_erase(state->bda);
    pgp_secure_zero(&state->crypto, sizeof(state->crypto));
    state->notify = false;
    slot->cert_state = PGP_CERT_FRESH;
    return ESP_GATT_AUTH_FAIL;
}

static void pgp_handshake_done(pgp_slot_state_t *slot, pgp_handshake_slot_t *state)
{
    slot->cert_state = PGP_CERT_DONE;
    pgp_session_cache_store(state->bda,
                            state->crypto.session_key,
                            state->crypto.reconnect_challenge);
    pgp_ui_publish(state->conn_id);
    pgp_ui_connection_state_publish();
    pgp_start_advertising();
    /* GAME_CONNECTED is emitted by the migrated ESP_GATTS_CONNECT_EVT path
     * required by phase A; do not emit a duplicate here. */
}

esp_gatt_status_t handle_protocol(esp_gatt_if_t gatts_if, const uint8_t *prepare_buf,
                                  int datalen, uint16_t conn_id)
{
    pgp_slot_state_t *slot = profiles_get_slot(conn_id);
    pgp_handshake_slot_t *state = pgp_handshake_get(conn_id);
    if (slot == NULL || state == NULL || datalen < 0 ||
        (datalen > 0 && prepare_buf == NULL)) {
        return ESP_GATT_AUTH_FAIL;
    }

    switch (slot->cert_state) {
        case PGP_CERT_FRESH: {
            if (datalen != 20) {
                return ESP_GATT_INVALID_ATTR_LEN;
            }
            struct next_challenge challenge = { 0 };
            uint8_t notify_data[4] = { 0x01, 0x00, 0x00, 0x00 };
            generate_nonce(state->crypto.state_0_nonce);
            generate_next_chal(NULL, state->crypto.session_key,
                               state->crypto.state_0_nonce, &challenge);
            challenge.state[0] = 0x01;
            memcpy(state->crypto.cert_buffer, &challenge, sizeof(challenge));
            state->crypto.cert_len = sizeof(challenge);
            pgp_secure_zero(&challenge, sizeof(challenge));

            esp_gatt_status_t status = pgp_send_handshake_notify(gatts_if, conn_id, notify_data);
            if (status == ESP_GATT_OK) {
                slot->cert_state = PGP_CERT_FULL_CHALLENGE_SENT;
            }
            return status;
        }

        case PGP_CERT_FULL_CHALLENGE_SENT: {
            if (datalen < (int)sizeof(struct next_challenge)) {
                return ESP_GATT_INVALID_ATTR_LEN;
            }
            uint8_t temp[20] = { 0 };
            if (!pgp_decrypt_next_verified(prepare_buf, state->crypto.session_key, temp + 4)) {
                pgp_secure_zero(temp, sizeof(temp));
                return pgp_handshake_auth_fail(slot, state);
            }
            temp[0] = 0x02;
            uint8_t notify_data[4] = { 0x02, 0x00, 0x00, 0x00 };
            memcpy(state->crypto.cert_buffer, temp, sizeof(temp));
            state->crypto.cert_len = sizeof(temp);
            pgp_secure_zero(temp, sizeof(temp));

            esp_gatt_status_t status = pgp_send_handshake_notify(gatts_if, conn_id, notify_data);
            if (status == ESP_GATT_OK) {
                slot->cert_state = PGP_CERT_FULL_RESPONSE_PENDING;
            }
            return status;
        }

        case PGP_CERT_FULL_RESPONSE_PENDING: {
            if (datalen < (int)sizeof(struct next_challenge)) {
                return ESP_GATT_INVALID_ATTR_LEN;
            }
            uint8_t temp[20] = { 0 };
            if (!pgp_decrypt_next_verified(prepare_buf, state->crypto.session_key, temp + 4)) {
                pgp_secure_zero(temp, sizeof(temp));
                return pgp_handshake_auth_fail(slot, state);
            }
            pgp_secure_zero(temp, sizeof(temp));

            generate_nonce(state->crypto.reconnect_challenge);
            generate_nonce(state->crypto.reconnect_challenge + 16);
            state->crypto.has_reconnect_key = true;
            state->crypto.used_cached_session = false;
            uint8_t notify_data[4] = { 0x04, 0x00, 0x23, 0x00 };
            esp_gatt_status_t status = pgp_send_handshake_notify(gatts_if, conn_id, notify_data);
            if (status == ESP_GATT_OK) {
                pgp_handshake_done(slot, state);
            }
            return status;
        }

        case PGP_CERT_RECON_CHALLENGE_SENT: {
            if (datalen != 20) {
                return ESP_GATT_INVALID_ATTR_LEN;
            }
            uint8_t notify_data[4] = { 0x04, 0x00, 0x01, 0x00 };
            esp_gatt_status_t status = pgp_send_handshake_notify(gatts_if, conn_id, notify_data);
            if (status == ESP_GATT_OK) {
                slot->cert_state = PGP_CERT_RECON_RESPONSE_PENDING;
            }
            return status;
        }

        case PGP_CERT_RECON_RESPONSE_PENDING: {
            if (datalen < 4 + PGP_RECONNECT_CHALLENGE_LEN) {
                return ESP_GATT_INVALID_ATTR_LEN;
            }
            memset(state->crypto.cert_buffer, 0, 4);
            generate_reconnect_response(state->crypto.session_key, prepare_buf + 4,
                                        state->crypto.cert_buffer + 4);
            state->crypto.cert_buffer[0] = 0x05;
            state->crypto.cert_len = 20;
            uint8_t notify_data[4] = { 0x05, 0x00, 0x00, 0x00 };
            esp_gatt_status_t status = pgp_send_handshake_notify(gatts_if, conn_id, notify_data);
            if (status == ESP_GATT_OK) {
                slot->cert_state = PGP_CERT_RECON_ESTABLISHED_PENDING;
            }
            return status;
        }

        case PGP_CERT_RECON_ESTABLISHED_PENDING: {
            if (datalen != 5) {
                return ESP_GATT_INVALID_ATTR_LEN;
            }
            uint8_t notify_data[4] = { 0x04, 0x00, 0x02, 0x00 };
            esp_gatt_status_t status = pgp_send_handshake_notify(gatts_if, conn_id, notify_data);
            if (status == ESP_GATT_OK) {
                pgp_handshake_done(slot, state);
            }
            return status;
        }

        case PGP_CERT_DONE:
            /* Already authenticated; ignore duplicate application writes. */
            return ESP_GATT_OK;

        default:
            ESP_LOGE(GATTS_TABLE_TAG, "[%u] unhandled cert state %u",
                     (unsigned)conn_id, (unsigned)slot->cert_state);
            return ESP_GATT_AUTH_FAIL;
    }
}

esp_gatt_status_t handle_led_notify_from_app(esp_gatt_if_t gatts_if, uint16_t conn_id,
                                              const uint8_t *buffer, uint16_t len)
{
    if (buffer == NULL || len < 4) {
        return ESP_GATT_INVALID_ATTR_LEN;
    }
    pgp_slot_state_t *slot = profiles_get_slot(conn_id);
    pgp_handshake_slot_t *state = pgp_handshake_get(conn_id);
    if (slot == NULL || state == NULL) {
        return ESP_GATT_AUTH_FAIL;
    }

    int number_of_patterns = buffer[3] & 0x1f;
    if (len < 4 + 3 * number_of_patterns) {
        ESP_LOGW(GATTS_TABLE_TAG, "[%u] truncated LED pattern", (unsigned)conn_id);
        return ESP_GATT_INVALID_ATTR_LEN;
    }
    int priority = (buffer[3] >> 5) & 0x7;
    ESP_LOGD(GATTS_TABLE_TAG, "[%u] LED patterns=%d priority=%d",
             (unsigned)conn_id, number_of_patterns, priority);

    int pattern_duration = 0;
    int count_ballshake = 0;
    int count_red = 0;
    int count_green = 0;
    int count_blue = 0;
    int count_yellow = 0;
    int count_white = 0;
    int count_off = 0;
    int count_notoff = 0;

    for (int i = 0; i < number_of_patterns; i++) {
        int p = 4 + 3 * i;
        const uint8_t *pat = &buffer[p];
        uint8_t duration = pat[0];
        uint8_t red = pat[1] & 0x0f;
        uint8_t green = (pat[1] >> 4) & 0x0f;
        uint8_t blue = pat[2] & 0x0f;
        pattern_duration += duration;

        if (!red && !green && !blue) {
            count_off++;
        } else {
            count_notoff++;
            /* Preserve the reference catch-animation detection window. */
            if (i <= 3 * 3 && red && green && blue) {
                count_ballshake++;
            }
            if (red && !green && !blue) {
                count_red++;
            } else if (!red && green && !blue) {
                count_green++;
            } else if (!red && !green && blue) {
                count_blue++;
            } else if (red && green && !blue) {
                count_yellow++;
            } else if (red && green && blue) {
                count_white++;
            }
        }
    }
    ESP_LOGD(GATTS_TABLE_TAG, "[%u] LED duration=%d ms",
             (unsigned)conn_id, pattern_duration * 50);

    bool press_button = false;
    uint8_t warning = slot->warning;
    bool has_settings = slot->has_settings;

    if (count_off && !count_notoff) {
        /* Off and unrecognised patterns retain the last warning. */
    } else if (count_white && count_white == count_notoff) {
        warning = PGP_WARNING_BAG_FULL;
        pgp_emit_counter_event(conn_id, LIFETIME_BAG_FULL, PGP_EVENT_BAG_FULL);
        ESP_LOGW(GATTS_TABLE_TAG, "[%u] bag full", (unsigned)conn_id);
    } else if (count_red && count_off && count_red == count_notoff) {
        warning = PGP_WARNING_BALLS_EMPTY;
        pgp_emit_counter_event(conn_id, LIFETIME_BALLS_EMPTY, PGP_EVENT_BALLS_EMPTY);
        ESP_LOGW(GATTS_TABLE_TAG, "[%u] balls empty or stop out of range", (unsigned)conn_id);
    } else if (count_red && !count_off && count_red == count_notoff) {
        warning = PGP_WARNING_BOX_FULL;
        pgp_emit_counter_event(conn_id, LIFETIME_BOX_FULL, PGP_EVENT_BOX_FULL);
        ESP_LOGW(GATTS_TABLE_TAG, "[%u] box full", (unsigned)conn_id);
    } else if (count_green && count_green == count_notoff) {
        warning = PGP_WARNING_NONE;
        control_emit_game_event(PGP_EVENT_POKEMON_IN_RANGE, conn_id);
        if (has_settings && slot->catch_mode == PGP_CATCH_ALL) {
            press_button = true;
        }
    } else if (count_yellow && count_yellow == count_notoff) {
        warning = PGP_WARNING_NONE;
        control_emit_game_event(PGP_EVENT_NEW_POKEMON_IN_RANGE, conn_id);
        if (has_settings && slot->catch_mode != PGP_CATCH_OFF) {
            press_button = true;
        }
    } else if (count_blue && count_blue == count_notoff) {
        warning = PGP_WARNING_NONE;
        control_emit_game_event(PGP_EVENT_POKESTOP_IN_RANGE, conn_id);
        if (has_settings && slot->autospin) {
            press_button = true;
        }
    } else if (count_ballshake) {
        warning = PGP_WARNING_NONE;
        if (count_blue && count_green) {
            pgp_emit_counter_event(conn_id, LIFETIME_CAUGHT, PGP_EVENT_CAUGHT);
            ESP_LOGI(GATTS_TABLE_TAG, "[%u] caught after %d shakes",
                     (unsigned)conn_id, count_ballshake);
        } else if (count_red) {
            pgp_emit_counter_event(conn_id, LIFETIME_FLED, PGP_EVENT_FLED);
            ESP_LOGW(GATTS_TABLE_TAG, "[%u] fled after %d shakes",
                     (unsigned)conn_id, count_ballshake);
        } else {
            ESP_LOGE(GATTS_TABLE_TAG, "[%u] unknown catch result", (unsigned)conn_id);
        }
    } else if (count_red && count_green && count_blue && !count_off) {
        warning = PGP_WARNING_NONE;
        pgp_emit_counter_event(conn_id, LIFETIME_SPIN, PGP_EVENT_ITEMS_RECEIVED);
        ESP_LOGI(GATTS_TABLE_TAG, "[%u] items received", (unsigned)conn_id);
    } else if (has_settings && (slot->autospin || slot->catch_mode != PGP_CATCH_OFF)) {
        /* Legacy fallback: an unrecognised pattern still presses when the
         * corresponding per-slot automation is enabled. */
        press_button = true;
        ESP_LOGE(GATTS_TABLE_TAG, "[%u] unhandled LED pattern", (unsigned)conn_id);
    } else {
        ESP_LOGE(GATTS_TABLE_TAG, "[%u] unhandled LED pattern", (unsigned)conn_id);
    }

    slot->warning = warning;
    pgp_ui_publish(conn_id);
    if (press_button) {
        /* Retain the existing immediate button transport, but target the
         * originating connection/generation instead of a global last link. */
        pgp_queue_button(conn_id, state->generation, false, 0x03, 0xff);
    }
    return ESP_GATT_OK;
}

void pgp_exec_write_event_env(esp_gatt_if_t gatts_if, prepare_type_env_t *prepare_write_env, esp_ble_gatts_cb_param_t *param) {
    if (prepare_write_env == NULL || param == NULL) {
        return;
    }
    uint16_t conn_id = param->exec_write.conn_id;
    if (param->exec_write.exec_write_flag == ESP_GATT_PREP_WRITE_EXEC &&
        prepare_write_env->prepare_buf != NULL) {
        ESP_LOGI(GATTS_TABLE_TAG, "[%u] execute prepared write", (unsigned)conn_id);
        if (certificate_handle_table[IDX_CHAR_CENTRAL_TO_SFIDA_VAL] == prepare_write_env->handle) {
            (void)handle_protocol(gatts_if, prepare_write_env->prepare_buf,
                                  prepare_write_env->prepare_len, conn_id);
        } else if (led_button_handle_table[IDX_CHAR_LED_VAL] == prepare_write_env->handle) {
            (void)handle_led_notify_from_app(gatts_if, conn_id,
                                              prepare_write_env->prepare_buf,
                                              prepare_write_env->prepare_len);
        } else if (pgp_pp_owns_handle(prepare_write_env->handle)) {
            pgp_slot_state_t *slot = profiles_get_slot(conn_id);
            pgp_handshake_slot_t *state = pgp_handshake_get(conn_id);
            if (slot != NULL && state != NULL && state->model == PGP_MODEL_PLUS_PLUS) {
                if (prepare_write_env->handle == plus_plus_handle_table[IDX_CHAR_PP_LED_VAL]) {
                    (void)handle_led_notify_from_app(gatts_if, conn_id,
                                                      prepare_write_env->prepare_buf,
                                                      prepare_write_env->prepare_len);
                } else {
                    bool pp_done = false;
                    esp_gatt_status_t st = pgp_pp_handle_write(
                        gatts_if, conn_id, prepare_write_env->handle,
                        prepare_write_env->prepare_buf,
                        (uint16_t)prepare_write_env->prepare_len,
                        &state->pp, &pp_done);
                    if (st == ESP_GATT_OK && pp_done) {
                        pgp_handshake_done(slot, state);
                    }
                }
            }
        }
    } else {
        ESP_LOGI(GATTS_TABLE_TAG, "ESP_GATT_PREP_WRITE_CANCEL");
    }
    if (prepare_write_env->prepare_buf != NULL) {
        pgp_secure_zero(prepare_write_env->prepare_buf, PREPARE_BUF_MAX_SIZE);
        free(prepare_write_env->prepare_buf);
        prepare_write_env->prepare_buf = NULL;
    }
    prepare_write_env->prepare_len = 0;
    prepare_write_env->handle = 0;
}

static void gatts_profile_event_handler(esp_gatts_cb_event_t event, esp_gatt_if_t gatts_if, esp_ble_gatts_cb_param_t *param) {
    switch (event) {
        case ESP_GATTS_REG_EVT:
        {
            const char *dev_name = pgp_model_ble_name(pgp_active_model);
            const uint8_t *adv_ptr = raw_adv_data;
            size_t adv_len = sizeof(raw_adv_data);
            const uint8_t *scan_ptr = raw_scan_rsp_data;
            size_t scan_len = sizeof(raw_scan_rsp_data);
            if (pgp_active_model == PGP_MODEL_PLUS_PLUS) {
                adv_ptr = pgp_pp_get_raw_adv_data(&adv_len);
                scan_ptr = pgp_pp_get_raw_scan_rsp_data(&scan_len);
            }
            ESP_LOGI(GATTS_TABLE_TAG, "BLE identity matched model=%s (%s)",
                     pgp_model_short_name(pgp_active_model), dev_name);

            esp_err_t set_dev_name_ret = esp_ble_gap_set_device_name(dev_name);
            if (set_dev_name_ret) {
                ESP_LOGE(GATTS_TABLE_TAG, "set device name failed, error code = %x", set_dev_name_ret);
            }
            esp_err_t raw_adv_ret = esp_ble_gap_config_adv_data_raw((uint8_t *)adv_ptr, adv_len);
            if (raw_adv_ret) {
                ESP_LOGE(GATTS_TABLE_TAG, "config raw adv data failed, error code = %x ", raw_adv_ret);
            }
            adv_config_done |= ADV_CONFIG_FLAG;

            esp_err_t raw_scan_ret = esp_ble_gap_config_scan_rsp_data_raw((uint8_t *)scan_ptr, scan_len);
            if (raw_scan_ret) {
                ESP_LOGE(GATTS_TABLE_TAG, "config raw scan rsp data failed, error code = %x", raw_scan_ret);
            }
            adv_config_done |= SCAN_RSP_CONFIG_FLAG;
            esp_err_t create_attr_ret = esp_ble_gatts_create_attr_tab(gatt_db_battery, gatts_if, BATTERY_LAST_IDX, BATTERY_INST_ID);
            if (create_attr_ret) {
                ESP_LOGE(GATTS_TABLE_TAG, "create attr table for battery failed, error code = %x", create_attr_ret);
            }

            create_attr_ret = esp_ble_gatts_create_attr_tab(gatt_db_led_button, gatts_if, LED_BUTTON_LAST_IDX, LED_BUTTON_INST_ID);
            if (create_attr_ret) {
                ESP_LOGE(GATTS_TABLE_TAG, "create attr table for led button failed, error code = %x", create_attr_ret);
            }

            create_attr_ret = esp_ble_gatts_create_attr_tab(gatt_db_certificate, gatts_if, CERT_LAST_IDX, CERT_INST_ID);
            if (create_attr_ret) {
                ESP_LOGE(GATTS_TABLE_TAG, "create attr table for cert  failed, error code = %x", create_attr_ret);
            }

            create_attr_ret = esp_ble_gatts_create_attr_tab(gatt_db_plus_plus, gatts_if, PLUS_PLUS_LAST_IDX, PLUS_PLUS_INST_ID);
            if (create_attr_ret) {
                ESP_LOGE(GATTS_TABLE_TAG, "create attr table for plus+ failed, error code = %x", create_attr_ret);
            }
        }
            break;

        case ESP_GATTS_READ_EVT: {
            pgp_slot_state_t *slot = profiles_get_slot(param->read.conn_id);
            ESP_LOGI(GATTS_TABLE_TAG, "[%u] READ state=%d %s",
                     (unsigned)param->read.conn_id,
                     slot != NULL ? (int)slot->cert_state : -1,
                     char_name_from_handle(param->read.handle));
            if (certificate_handle_table[IDX_CHAR_SFIDA_TO_CENTRAL_VAL] == param->read.handle) {
                pgp_handshake_slot_t *state = pgp_handshake_get(param->read.conn_id);
                if (state == NULL || state->model != PGP_MODEL_CLASSIC) {
                    if (param->read.need_rsp) {
                        esp_ble_gatts_send_response(gatts_if, param->read.conn_id,
                                                    param->read.trans_id, ESP_GATT_AUTH_FAIL, NULL);
                    }
                } else {
                    (void)pgp_send_cert_read(gatts_if, state, param);
                }
            } else if (plus_plus_handle_table[IDX_CHAR_PP_SFIDA_TO_CENTRAL_VAL] == param->read.handle) {
                pgp_handshake_slot_t *state = pgp_handshake_get(param->read.conn_id);
                if (state == NULL || state->model != PGP_MODEL_PLUS_PLUS) {
                    if (param->read.need_rsp) {
                        esp_ble_gatts_send_response(gatts_if, param->read.conn_id,
                                                    param->read.trans_id, ESP_GATT_AUTH_FAIL, NULL);
                    }
                } else {
                    (void)pgp_pp_send_cert_read(gatts_if, &state->pp, param);
                }
            }
            break;
        }

        case ESP_GATTS_WRITE_EVT: {
            uint16_t conn_id = param->write.conn_id;
            pgp_slot_state_t *slot = profiles_get_slot(conn_id);
            pgp_handshake_slot_t *state = pgp_handshake_get(conn_id);
            esp_gatt_status_t status = ESP_GATT_OK;
            ESP_LOGI(GATTS_TABLE_TAG, "[%u] WRITE %s",
                     (unsigned)conn_id, char_name_from_handle(param->write.handle));

            if (!param->write.is_prep) {
                bool pp_write = pgp_pp_owns_handle(param->write.handle);
                bool game_write =
                    pp_write ||
                    certificate_handle_table[IDX_CHAR_SFIDA_COMMANDS_CFG] == param->write.handle ||
                    certificate_handle_table[IDX_CHAR_CENTRAL_TO_SFIDA_VAL] == param->write.handle ||
                    led_button_handle_table[IDX_CHAR_LED_VAL] == param->write.handle;
                if (game_write && (slot == NULL || state == NULL)) {
                    status = ESP_GATT_AUTH_FAIL;
                } else if (pp_write) {
                    /* Match against the pairing model (GO Plus +). */
                    if (state->model != PGP_MODEL_PLUS_PLUS) {
                        ESP_LOGW(GATTS_TABLE_TAG, "[%u] PGP+ write rejected: active model is %s",
                                 (unsigned)conn_id, pgp_model_short_name(state->model));
                        status = ESP_GATT_AUTH_FAIL;
                    } else if (param->write.handle == plus_plus_handle_table[IDX_CHAR_PP_LED_VAL]) {
                        status = handle_led_notify_from_app(gatts_if, conn_id,
                                                            param->write.value, param->write.len);
                    } else {
                        bool pp_done = false;
                        status = pgp_pp_handle_write(gatts_if, conn_id, param->write.handle,
                                                     param->write.value, param->write.len,
                                                     &state->pp, &pp_done);
                        if (status == ESP_GATT_OK && pp_done) {
                            pgp_handshake_done(slot, state);
                        }
                    }
                } else if (certificate_handle_table[IDX_CHAR_SFIDA_COMMANDS_CFG] == param->write.handle ||
                           certificate_handle_table[IDX_CHAR_CENTRAL_TO_SFIDA_VAL] == param->write.handle ||
                           led_button_handle_table[IDX_CHAR_LED_VAL] == param->write.handle) {
                    if (state->model != PGP_MODEL_CLASSIC) {
                        ESP_LOGW(GATTS_TABLE_TAG, "[%u] Classic PGP write rejected: active model is %s",
                                 (unsigned)conn_id, pgp_model_short_name(state->model));
                        status = ESP_GATT_AUTH_FAIL;
                    } else if (certificate_handle_table[IDX_CHAR_SFIDA_COMMANDS_CFG] == param->write.handle) {
                    if (param->write.len < 2 || param->write.value == NULL) {
                        status = ESP_GATT_INVALID_ATTR_LEN;
                    } else {
                        uint16_t descr_value = (uint16_t)param->write.value[1] << 8 | param->write.value[0];
                        if (descr_value == 0x0001) {
                            uint8_t notify_data[4] = { 0 };
                            state->notify = true;
                            if (state->crypto.has_reconnect_key) {
                                notify_data[0] = 0x03;
                                memset(state->crypto.cert_buffer, 0, 36);
                                state->crypto.cert_buffer[0] = 0x03;
                                memcpy(state->crypto.cert_buffer + 4,
                                       state->crypto.reconnect_challenge,
                                       PGP_RECONNECT_CHALLENGE_LEN);
                                state->crypto.cert_len = 36;
                                slot->cert_state = PGP_CERT_RECON_CHALLENGE_SENT;
                            } else {
                                pgp_generate_first_challenge(state);
                                slot->cert_state = PGP_CERT_FRESH;
                            }
                            ESP_LOGI(GATTS_TABLE_TAG, "[%u] certificate notifications enabled",
                                     (unsigned)conn_id);
                            status = pgp_send_handshake_notify(gatts_if, conn_id, notify_data);
                        } else if (descr_value == 0x0000) {
                            state->notify = false;
                            ESP_LOGI(GATTS_TABLE_TAG, "[%u] certificate notifications disabled",
                                     (unsigned)conn_id);
                        } else {
                            status = ESP_GATT_INVALID_ATTR_LEN;
                        }
                    }
                } else if (certificate_handle_table[IDX_CHAR_CENTRAL_TO_SFIDA_VAL] == param->write.handle) {
                    status = handle_protocol(gatts_if, param->write.value,
                                             param->write.len, conn_id);
                } else if (led_button_handle_table[IDX_CHAR_LED_VAL] == param->write.handle) {
                    status = handle_led_notify_from_app(gatts_if, conn_id,
                                                        param->write.value, param->write.len);
                } else {
                    /* Unknown/update-request behavior stays as before: log the
                     * handle names, never the payload, and do not add a SUOTA
                     * path here. */
                    ESP_LOGE(GATTS_TABLE_TAG, "unhandled data: handle: %d", param->write.handle);
                    for (int i = 0; i < CERT_LAST_IDX; i++) {
                        ESP_LOGE(GATTS_TABLE_TAG, "handle: %d=%s",
                                 certificate_handle_table[i],
                                 char_name_from_handle(certificate_handle_table[i]));
                    }
                }

                if (param->write.need_rsp) {
                    esp_ble_gatts_send_response(gatts_if, conn_id,
                                                param->write.trans_id, status, NULL);
                }
            } else if (state == NULL) {
                if (param->write.need_rsp) {
                    esp_ble_gatts_send_response(gatts_if, conn_id,
                                                param->write.trans_id, ESP_GATT_AUTH_FAIL, NULL);
                }
            } else {
                pgp_prepare_write_event_env(gatts_if, &state->prepare, param);
            }
            break;
        }

        case ESP_GATTS_EXEC_WRITE_EVT: {
            pgp_handshake_slot_t *state = pgp_handshake_get(param->exec_write.conn_id);
            ESP_LOGI(GATTS_TABLE_TAG, "[%u] EXEC WRITE",
                     (unsigned)param->exec_write.conn_id);
            if (state != NULL) {
                pgp_exec_write_event_env(gatts_if, &state->prepare, param);
            }
            break;
        }

        case ESP_GATTS_MTU_EVT: {
            pgp_handshake_slot_t *state = pgp_handshake_get(param->mtu.conn_id);
            if (state != NULL) {
                state->mtu = param->mtu.mtu;
            }
            ESP_LOGI(GATTS_TABLE_TAG, "[%u] MTU %u",
                     (unsigned)param->mtu.conn_id, (unsigned)param->mtu.mtu);
            break;
        }

        case ESP_GATTS_CONF_EVT:
            ESP_LOGI(GATTS_TABLE_TAG, "ESP_GATTS_CONF_EVT, status = %d", param->conf.status);
            break;
        case ESP_GATTS_START_EVT:
            ESP_LOGI(GATTS_TABLE_TAG, "SERVICE_START_EVT, status %d, service_handle %d", param->start.status, param->start.service_handle);
            break;

        case ESP_GATTS_CONNECT_EVT: {
            uint16_t conn_id = param->connect.conn_id;
            ESP_LOGI(GATTS_TABLE_TAG, "ESP_GATTS_CONNECT_EVT, conn_id = %u", (unsigned)conn_id);
            if (!pgp_keys_valid) {
                ESP_LOGW(GATTS_TABLE_TAG, "connection refused: no configured PGP profile");
                esp_ble_gap_disconnect(param->connect.remote_bda);
                break;
            }
            if (!profiles_start(conn_id, param->connect.remote_bda)) {
                ESP_LOGW(GATTS_TABLE_TAG, "[%u] connection refused: all profile slots busy",
                         (unsigned)conn_id);
                esp_ble_gap_disconnect(param->connect.remote_bda);
                break;
            }
            pgp_handshake_start(conn_id, gatts_if, param->connect.remote_bda);
            if (pgp_handshake_get(conn_id) == NULL) {
                profiles_stop(conn_id);
                esp_ble_gap_disconnect(param->connect.remote_bda);
                break;
            }

            /* Required phase-A migration: use the actual stack-global
             * connection id, while the new profile slot still exists. */
            control_emit_game_event(PGP_EVENT_GAME_CONNECTED, conn_id);

            esp_ble_conn_update_params_t conn_params = {0};
            memcpy(conn_params.bda, param->connect.remote_bda, sizeof (esp_bd_addr_t));
            conn_params.latency = 0;
            conn_params.max_int = 0x20; // 40 ms
            conn_params.min_int = 0x10; // 20 ms
            conn_params.timeout = 400;  // 4000 ms
            esp_ble_gap_update_conn_params(&conn_params);

            /* Request encryption only when no bond LTK exists; otherwise
             * Android can race Start Encryption and bluedroid returns busy. */
            if (!ble_is_bonded(param->connect.remote_bda)) {
                esp_ble_set_encryption(param->connect.remote_bda, ESP_BLE_SEC_ENCRYPT_MITM);
            }
            pgp_ui_publish(conn_id);
            pgp_ui_connection_state_publish();
            pgp_start_advertising();
            break;
        }

        case ESP_GATTS_DISCONNECT_EVT: {
            uint16_t conn_id = param->disconnect.conn_id;
            pgp_slot_state_t *slot = profiles_get_slot(conn_id);
            pgp_handshake_slot_t *state = pgp_handshake_get(conn_id);
            bool erase_cached = false;
            uint8_t cached_bda[PGP_BD_ADDR_LEN] = { 0 };
            if (state != NULL && slot != NULL && state->crypto.used_cached_session &&
                slot->cert_state >= PGP_CERT_RECON_CHALLENGE_SENT &&
                slot->cert_state <= PGP_CERT_RECON_ESTABLISHED_PENDING &&
                param->disconnect.reason == ESP_GATT_CONN_TERMINATE_PEER_USER) {
                erase_cached = true;
                memcpy(cached_bda, state->bda, PGP_BD_ADDR_LEN);
            }

            ESP_LOGI(GATTS_TABLE_TAG, "[%u] DISCONNECT reason=%d",
                     (unsigned)conn_id, param->disconnect.reason);
            /* Emit before profiles_stop so control.c can resolve the slot. */
            control_emit_game_event(PGP_EVENT_GAME_DISCONNECTED, conn_id);
            profiles_stop(conn_id);
            pgp_handshake_clear_conn(conn_id);
            if (erase_cached) {
                pgp_session_cache_erase(cached_bda);
            }
            pgp_secure_zero(cached_bda, sizeof(cached_bda));
            pgp_handshake_reconcile();
            /* The outer gatts_event_handler publishes and re-evaluates the
             * radio only after control_disconnect_finalize(). Publishing here
             * would briefly count this dead shared link as Control-only. */
            break;
        }

        case ESP_GATTS_CREAT_ATTR_TAB_EVT:
        {
            if (param->add_attr_tab.status != ESP_GATT_OK) {
                ESP_LOGE(GATTS_TABLE_TAG, "create attribute table failed, error code=0x%x", param->add_attr_tab.status);
            }
            int found = 0;
            if (param->add_attr_tab.svc_uuid.len == ESP_UUID_LEN_16) {
                if (param->add_attr_tab.svc_uuid.uuid.uuid16 == GATTS_SERVICE_UUID_BATTERY) {
                    memcpy(battery_handle_table, param->add_attr_tab.handles, sizeof (battery_handle_table));
                    esp_ble_gatts_start_service(battery_handle_table[IDX_BATTERY_SVC]);
                    ESP_LOGI(GATTS_TABLE_TAG, "create  battery attribute table successfully, the number handle = %d\n", param->add_attr_tab.num_handle);
                    found = 1;
                }
            }

            if (param->add_attr_tab.svc_uuid.len == ESP_UUID_LEN_128) {
                if (memcmp(param->add_attr_tab.svc_uuid.uuid.uuid128, GATTS_SERVICE_UUID_LED_BUTTON, ESP_UUID_LEN_128) == 0) {
                    memcpy(led_button_handle_table, param->add_attr_tab.handles, sizeof (led_button_handle_table));
                    esp_err_t response_err = esp_ble_gatts_start_service(led_button_handle_table[IDX_LED_BUTTON_SVC]);
                    if (response_err != ESP_OK) {
                        ESP_LOGE(GATTS_TABLE_TAG, "failed starting service: %d", response_err);
                    }
                    ESP_LOGI(GATTS_TABLE_TAG, "create  led button attribute table successfully, the number handle = %d\n", param->add_attr_tab.num_handle);
                    found = 1;
                }
                if (memcmp(param->add_attr_tab.svc_uuid.uuid.uuid128, GATTS_SERVICE_UUID_CERTIFICATE, ESP_UUID_LEN_128) == 0) {
                    memcpy(certificate_handle_table, param->add_attr_tab.handles, sizeof (certificate_handle_table));
                    esp_err_t response_err = esp_ble_gatts_start_service(certificate_handle_table[IDX_CERT_SVC]);
                    if (response_err != ESP_OK) {
                        ESP_LOGE(GATTS_TABLE_TAG, "failed starting service: %d", response_err);
                    }
                    ESP_LOGI(GATTS_TABLE_TAG, "create  cert attribute table successfully, the number handle = %d\n", param->add_attr_tab.num_handle);
                    found = 1;
                }
                if (memcmp(param->add_attr_tab.svc_uuid.uuid.uuid128, GATTS_SERVICE_UUID_PLUS_PLUS, ESP_UUID_LEN_128) == 0) {
                    memcpy(plus_plus_handle_table, param->add_attr_tab.handles, sizeof (plus_plus_handle_table));
                    esp_err_t response_err = esp_ble_gatts_start_service(plus_plus_handle_table[IDX_PP_SVC]);
                    if (response_err != ESP_OK) {
                        ESP_LOGE(GATTS_TABLE_TAG, "failed starting plus+ service: %d", response_err);
                    }
                    ESP_LOGI(GATTS_TABLE_TAG, "create plus+ attribute table successfully, the number handle = %d\n", param->add_attr_tab.num_handle);
                    found = 1;
                }
            }

            if (!found) {
                ESP_LOGE(GATTS_TABLE_TAG, "service not found");
            }
            break;
        }
        case ESP_GATTS_STOP_EVT:
        case ESP_GATTS_OPEN_EVT:
        case ESP_GATTS_CANCEL_OPEN_EVT:
        case ESP_GATTS_CLOSE_EVT:
        case ESP_GATTS_LISTEN_EVT:
        case ESP_GATTS_CONGEST_EVT:
        case ESP_GATTS_UNREG_EVT:
        case ESP_GATTS_DELETE_EVT:
        default:
            ESP_LOGE(GATTS_TABLE_TAG, "unhandled event");
            break;
    }
}

static void gatts_event_handler(esp_gatts_cb_event_t event, esp_gatt_if_t gatts_if, esp_ble_gatts_cb_param_t *param) {
    /* A connectable link stops advertising, but Bluedroid does not guarantee
     * an ADV_STOP_COMPLETE event for that transition. Re-evaluate only after
     * the link state update below. Keep start-pending set so duplicate GATT
     * app copies of one physical event cannot queue duplicate starts. */
    if (event == ESP_GATTS_CONNECT_EVT || event == ESP_GATTS_DISCONNECT_EVT) {
        pgp_adv_active = false;
    }

    bool control_handled = control_route_event(event, gatts_if, param);
    if (control_handled) {
        /* Control commands can change or clear profile slots on BTC. Keep the
         * private handshake state and the UI snapshot coherent afterwards. */
        pgp_handshake_reconcile();
        pgp_ui_publish(pgp_ui_selected_conn_id);
        if (event == ESP_GATTS_WRITE_EVT && param->write.value != NULL && param->write.len > 0 &&
            param->write.value[0] == CONTROL_OP_RESET_CLIENT_STATES) {
            /* RESET_CLIENT_STATES changes the slot count; advertising commands
             * and SET_MAX_CONNECTIONS already refresh the gate in control.c. */
            pgp_start_advertising();
        }
        /* A game disconnect must still reach the game profile before Control
         * link state is finalized. Control-only disconnects can finish here. */
        if (event != ESP_GATTS_DISCONNECT_EVT ||
            profiles_get_slot(param->disconnect.conn_id) == NULL) {
            control_forget_pairings_idle();
            if (event == ESP_GATTS_CONNECT_EVT || event == ESP_GATTS_DISCONNECT_EVT) {
                pgp_start_advertising();
            }
            return;
        }
    }

    /* If event is register event, store the gatts_if for each profile */
    if (event == ESP_GATTS_REG_EVT) {
        if (param->reg.status == ESP_GATT_OK) {
            pgp_profile_tab[PROFILE_APP_IDX].gatts_if = gatts_if;
        } else {
            ESP_LOGE(GATTS_TABLE_TAG, "reg app failed, app_id %04x, status %d",
                    param->reg.app_id,
                    param->reg.status);
            return;
        }
    }
    do {
        int idx;
        for (idx = 0; idx < PROFILE_NUM; idx++) {
            /* ESP_GATT_IF_NONE, not specify a certain gatt_if, need to call every profile cb function */
            if (gatts_if == ESP_GATT_IF_NONE || gatts_if == pgp_profile_tab[idx].gatts_if) {
                if (pgp_profile_tab[idx].gatts_cb) {
                    pgp_profile_tab[idx].gatts_cb(event, gatts_if, param);
                }
            }
        }
    } while (0);
    if (event == ESP_GATTS_DISCONNECT_EVT) {
        /* Emit GAME_DISCONNECTED and profiles_stop() have run before this
         * point. Duplicate app copies are harmless and idempotent. Publish
         * only after Control teardown: a shared game+Companion link must never
         * produce an intermediate snapshot with a stale connection total after
         * its game slot was freed but its dead Control entry still remained. */
        control_disconnect_finalize(param->disconnect.conn_id);
        pgp_ui_publish(pgp_ui_selected_conn_id);
        /* The Control app copy can arrive before the game callback. Do not
         * republish CONNECTED/CONNECTING while that dying game slot is still
         * allocated; the game-copy tail publishes the final state instead. */
        if (profiles_get_slot(param->disconnect.conn_id) == NULL) {
            pgp_ui_connection_state_publish();
        }
    } else {
        control_forget_pairings_idle();
    }
    if (event == ESP_GATTS_CONNECT_EVT || event == ESP_GATTS_DISCONNECT_EVT) {
        pgp_start_advertising();
    }
}

// =============================================================================
//                                TASKS
// =============================================================================

static void uart_event_task(void *pvParameters) {
    uart_event_t event;

    uint8_t* dtmp = (uint8_t*) malloc(RD_BUF_SIZE);
    for (;;) {
        //Waiting for UART event.
        if (xQueueReceive(uart0_queue, (void *) &event, (TickType_t) portMAX_DELAY)) {
            bzero(dtmp, RD_BUF_SIZE);
            ESP_LOGI(TAG, "uart[%d] event:", EX_UART_NUM);
            switch (event.type) {
                    //Event of UART receving data
                    /*We'd better handler data event fast, there would be much more data events than
                    other types of events. If we take too much time on data event, the queue might
                    be full.*/
                case UART_DATA:
                    ESP_LOGI(TAG, "[UART DATA]: %d", event.size);
                    uart_read_bytes(EX_UART_NUM, dtmp, event.size, portMAX_DELAY);
                    ESP_LOGI(TAG, "[DATA EVT]:");
                    uart_write_bytes(EX_UART_NUM, (const char*) dtmp, event.size);
                    if (dtmp[0] == 'q') {
                        ESP_LOGI(TAG, "[push button]");
                        /* UART has no per-phone selection. Broadcast the
                         * manual debug press to current validated links. */
                        pgp_queue_button(PGP_CONN_ID_EMPTY, 0, true, 0x03, 0xff);
                    }

                    if (dtmp[0] == 'w') {
                        ESP_LOGI(TAG, "[unpush button]");
                        pgp_queue_button(PGP_CONN_ID_EMPTY, 0, true, 0x00, 0x00);
                    }

                    break;
                    //Event of HW FIFO overflow detected
                case UART_FIFO_OVF:
                    ESP_LOGI(TAG, "hw fifo overflow");
                    // If fifo overflow happened, you should consider adding flow control for your application.
                    // The ISR has already reset the rx FIFO,
                    // As an example, we directly flush the rx buffer here in order to read more data.
                    uart_flush_input(EX_UART_NUM);
                    xQueueReset(uart0_queue);
                    break;
                    //Event of UART ring buffer full
                case UART_BUFFER_FULL:
                    ESP_LOGI(TAG, "ring buffer full");
                    // If buffer full happened, you should consider encreasing your buffer size
                    // As an example, we directly flush the rx buffer here in order to read more data.
                    uart_flush_input(EX_UART_NUM);
                    xQueueReset(uart0_queue);
                    break;
                    //Event of UART RX break detected
                case UART_BREAK:
                    ESP_LOGI(TAG, "uart rx break");
                    break;
                    //Event of UART parity check error
                case UART_PARITY_ERR:
                    ESP_LOGI(TAG, "uart parity error");
                    break;
                    //Event of UART frame error
                case UART_FRAME_ERR:
                    ESP_LOGI(TAG, "uart frame error");
                    break;
                    //Others
                default:
                    ESP_LOGI(TAG, "uart event type: %d", event.type);
                    break;
            }
        }
    }
    free(dtmp);
    dtmp = NULL;
    vTaskDelete(NULL);
}


static void ui_post_event(ui_event_type_t type, int x, int y)
{
    ui_event_t event = { .type = type, .x = x, .y = y };
    if (ui_event_queue == NULL) return;
    // Ordinary input is never blocked. A power-off request gets a short grace
    // period because silently dropping it would leave the board on unexpectedly;
    // the two-tap wake gets the same grace because a dropped wake is lost input.
    TickType_t wait = (type == UI_EVT_PWR_OFF || type == UI_EVT_TOUCH_UP ||
                       type == UI_EVT_TOUCH_WAKE) ? pdMS_TO_TICKS(100) : 0;
    if (xQueueSend(ui_event_queue, &event, wait) != pdTRUE) {
        ESP_LOGW("UI", "input queue full, event=%d dropped", (int)type);
        ui_set_refresh();
    }
}

static void ui_note_activity(void)
{
    screensaver = screensaver_time;
    if (display_state != 3) current_time = waiting_time;
    if (menu_on) menu_idle = menu_timeout_time;
    // Activity only resets timers. Visual changes request their own full or
    // regional redraw at the point that changes state; navigation and lock-hold
    // activity therefore never create a redundant full-screen refresh.
}

static void ui_store_lock_state(uint8_t locked)
{
    screen_locked = locked ? 1 : 0;
    ui_lock_rtc_magic = UI_LOCK_RTC_MAGIC;
    ui_lock_rtc_value = screen_locked;
}

static void ui_restore_lock_state(void)
{
    if (ui_lock_rtc_magic == UI_LOCK_RTC_MAGIC) {
        screen_locked = ui_lock_rtc_value ? 1 : 0;
    } else {
        ui_store_lock_state(0);
    }
    ESP_LOGI("UI", "lock state at boot=%u", screen_locked);
}

static void ui_cancel_lock_hold(void)
{
    lock_touch_active = 0;
    lock_progress = 0;
    lock_progress_dirty = 1;
}

static void ui_auto_lock_before_sleep(const char *reason)
{
    if (!auto_lock_enabled || !touch_available || screen_locked) return;
    ui_store_lock_state(1);
    ui_cancel_lock_hold();
    ESP_LOGI("UI", "auto lock before sleep: %s", reason);
}

static void ui_lock_screen(void)
{
    if (!touch_available) {
        ESP_LOGW("UI", "screen lock requires the touch panel; request ignored");
        return;
    }
    ui_store_lock_state(1);
    ui_cancel_lock_hold();
    menu_on = 0;
    menu_edit = 0;
    menu_confirm = MENU_CONFIRM_NONE;
    menu_refresh = 1;
    settings_overlay_on = 0;
    settings_overlay_request = 0;
    settings_overlay_hide_request = 0;
    screen_on = 1;
    bool restore_visible_backlight = (backlight_level == 0);
    if (restore_visible_backlight) backlight_level = UI_BACKLIGHT_DEFAULT;
    set_backlight(1);
    if (restore_visible_backlight) nvs_request_write();
    lock_refresh = 1;
    ui_screen_dirty = 1;
    ui_note_activity();
    ESP_LOGI("UI", "screen locked; continuous touch for %u ms unlocks",
             (unsigned)(UI_LOCK_HOLD_US / 1000LL));
}

static void ui_unlock_screen(void)
{
    if (!screen_locked) return;
    ui_store_lock_state(0);
    ui_cancel_lock_hold();
    settings_overlay_on = 0;
    settings_overlay_request = 0;
    settings_overlay_hide_request = 0;
    lock_refresh = 1;
    ui_screen_dirty = 1;
    ui_note_activity();
    ESP_LOGI("UI", "screen unlocked");
}

static void ui_screen_off(void)
{
    ui_cancel_lock_hold(); // a fresh touch is required after every wake
    screen_on = 0;
    screensaver = 0;
    menu_on = 0;
    menu_edit = 0;
    menu_confirm = MENU_CONFIRM_NONE;
    menu_refresh = 1;
    settings_overlay_on = 0;
    settings_overlay_request = 0;
    settings_overlay_hide_request = 0;
    set_backlight(0);
#if GPIO_OUTPUT_IO >= 0
    gpio_set_level(GPIO_OUTPUT_IO, 0);
#endif
    ui_screen_dirty = 1;
    ui_set_refresh();
}

static esp_err_t ui_enable_pwr_wake(void)
{
#if CONFIG_IDF_TARGET_ESP32S3 && GPIO_INPUT_IO_1 >= 0
    // PWR is an active-low RTC input on the Waveshare S3 board. Without a
    // wake source, Ready deep sleep would require a full power cycle to recover.
    // IDF requires the RTC-domain pulls to be configured by the application.
    esp_err_t err = rtc_gpio_pulldown_dis(GPIO_INPUT_IO_1);
    if (err == ESP_OK) err = rtc_gpio_pullup_en(GPIO_INPUT_IO_1);
    if (err == ESP_OK) err = esp_sleep_enable_ext0_wakeup(GPIO_INPUT_IO_1, 0);
    if (err == ESP_OK) {
        ESP_LOGI("CLOCK", "PWR wake enabled on GPIO%d (low)", GPIO_INPUT_IO_1);
    }
    return err;
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

static void ui_screen_on(void)
{
    ui_cancel_lock_hold();
    lock_refresh = 1;
    screen_on = 1;
    // Manual power-off stores level 0 and therefore wakes at the visible
    // default. Screensaver/lock wake preserves a nonzero saved level. The
    // exceptional 0 -> UI_BACKLIGHT_DEFAULT wake is saved on every wake path.
    bool restore_visible_backlight = (backlight_level == 0);
    if (restore_visible_backlight) backlight_level = UI_BACKLIGHT_DEFAULT;
    if (restore_visible_backlight) nvs_request_write();
    screensaver = screensaver_time;
    current_time = waiting_time;
    set_backlight(1);
#if GPIO_OUTPUT_IO >= 0
    gpio_set_level(GPIO_OUTPUT_IO, 1);
#endif
    ui_screen_dirty = 1;
    menu_refresh = 1;
    ui_set_refresh();
}

// =============================================================================
//                          ON-SCREEN SETTINGS MENU
//  PLUS short  = open menu / next row / value+
//  PLUS long   = activate row (enter edit / execute) / confirm edit
//  PWR  short  = previous row / value-
//  PWR  long   = back (cancel edit) / exit menu   (>=4s = power off, always)
//  BOOT short  = OK in the value editor only; inert on every other screen
// =============================================================================
enum {
    M_BACKLIGHT, M_MAXCONN, M_LED, M_AUTOSPIN, M_AUTOCATCH, M_LOGLVL, M_ADV,
    M_PROFILE, M_COLOR, M_THEME, M_LANGUAGE, M_SCREENSAVER, M_MENU_TIMEOUT, M_AUTOLOCK,
    M_LOCK, M_POWEROFF, M_RESTART, M_EXIT, M_COUNT
};
static const char *const menu_labels_en[M_COUNT] = {
    "Backlight", "Max conn", "LED", "Autospin", "Autocatch", "Log level", "Advertise",
    "PGP profile", "GUI color", "Theme", "Language", "Screensaver", "Menu timeout", "Auto lock",
    "Lock screen", "Power off", "Restart", "Exit"
};
static const char *const menu_labels_fr[M_COUNT] = {
    "Luminosite", "Conn. max", "LED", "Spin auto", "Capture auto", "Niveau log", "Diffusion",
    "Profil PGP", "Couleur GUI", "Theme", "Langue", "Veille", "Delai menu", "Verrou auto",
    "Verrouillage", "Eteindre", "Redemarrer", "Quitter"
};
static const char *menu_label(int row) {
    if (row < 0 || row >= M_COUNT) return "";
    return ui_language == UI_LANG_FR ? menu_labels_fr[row] : menu_labels_en[row];
}
static const uint8_t ss_opts[5] = {0, 10, 30, 60, 120}; // seconds

static int menu_seconds_index(uint8_t seconds) {
    for (int i = 0; i < 5; i++) if (ss_opts[i] == seconds) return i;
    return 2;
}

static void menu_seconds_str(int v, char *buf, size_t n) {
    if (v < 0 || v > 4) snprintf(buf, n, "?");
    else if (v == 0) snprintf(buf, n, "%s", ui_tr("off", "non"));
    else if (v == 4) snprintf(buf, n, "2min");
    else snprintf(buf, n, "%ds", ss_opts[v]);
}

static int menu_minval(int row) {
    if (row == M_MAXCONN) return PGP_MAX_CONNECTIONS_MIN;
    if (row == M_LOGLVL) return PGP_LOG_LEVEL_MIN;
    return 0;
}

static int menu_maxval(int row) {
    switch (row) {
        case M_BACKLIGHT: return 3;
        case M_MAXCONN:   return PGP_MAX_CONNECTIONS_MAX;
        case M_AUTOCATCH: return PGP_CATCH_NEW_ONLY;
        case M_LED: case M_AUTOSPIN: case M_ADV:
        case M_LANGUAGE: case M_AUTOLOCK: return 1;
        case M_THEME:    return UI_THEME_COUNT - 1;
        case M_LOGLVL:    return PGP_LOG_LEVEL_MAX;
        case M_PROFILE:   return PGP_SLOT_COUNT - 1;
        case M_COLOR:     return color_size - 1;
        case M_SCREENSAVER: case M_MENU_TIMEOUT: return 4;
    }
    return 0;
}

static void ui_profile_settings(bool *autospin, uint8_t *catch_mode)
{
    pgp_ui_state_snapshot_t snapshot;
    portENTER_CRITICAL(&pgp_ui_snapshot_mux);
    snapshot = pgp_ui_snapshot;
    portEXIT_CRITICAL(&pgp_ui_snapshot_mux);
    if (snapshot.valid && snapshot.settings_valid) {
        *autospin = snapshot.autospin;
        *catch_mode = snapshot.catch_mode;
    } else {
        *autospin = PGP_DEFAULT_AUTOSPIN;
        *catch_mode = PGP_DEFAULT_CATCH_MODE;
    }
}

static uint32_t ui_stats_revision_seen;
static uint32_t ui_settings_revision_seen;
static control_settings_t ui_control_settings_seen;
static uint8_t ui_control_settings_valid = 0;

static void ui_poll_snapshot_revisions(void)
{
    uint32_t stats_revision;
    uint32_t settings_revision;
    portENTER_CRITICAL(&pgp_ui_snapshot_mux);
    stats_revision = pgp_ui_snapshot.stats_revision;
    settings_revision = pgp_ui_snapshot.settings_revision;
    portEXIT_CRITICAL(&pgp_ui_snapshot_mux);

    if (stats_revision != ui_stats_revision_seen) {
        ui_stats_revision_seen = stats_revision;
        ui_dynamic_dirty |= UI_DIRTY_STATS;
    }
    if (settings_revision != ui_settings_revision_seen) {
        ui_settings_revision_seen = settings_revision;
        ui_dynamic_dirty |= UI_DIRTY_COUNTDOWN; // active/max connection count
        if (menu_on) menu_values_dirty = 1;
        if (settings_overlay_on) overlay_refresh = 1;
    }
}

static void ui_poll_control_settings(void)
{
    control_settings_t current;
    control_get_settings_snapshot(&current);
    if (!ui_control_settings_valid) {
        ui_control_settings_seen = current;
        ui_control_settings_valid = 1;
        return;
    }
    if (current.max_connections == ui_control_settings_seen.max_connections &&
        current.led_enabled == ui_control_settings_seen.led_enabled &&
        current.log_level == ui_control_settings_seen.log_level &&
        current.adv_enabled == ui_control_settings_seen.adv_enabled) {
        return;
    }
    bool connection_limit_changed =
        current.max_connections != ui_control_settings_seen.max_connections;
    ui_control_settings_seen = current;
    if (connection_limit_changed) ui_dynamic_dirty |= UI_DIRTY_COUNTDOWN;
    // Only value cells can change. In particular, do not repaint menu title,
    // separators, buttons or chrome for a companion/BTC settings update.
    if (menu_on) menu_values_dirty = 1;
    if (settings_overlay_on) overlay_refresh = 1;
}

static int menu_value(int row) {
    control_settings_t cs;
    control_get_settings_snapshot(&cs); /* main_task: never use the live BTC pointer */
    bool autospin;
    uint8_t catch_mode;
    ui_profile_settings(&autospin, &catch_mode);
    switch (row) {
        case M_BACKLIGHT: return backlight_level;
        case M_MAXCONN:   return cs.max_connections;
        case M_LED:       return cs.led_enabled;
        case M_AUTOSPIN:  return autospin ? 1 : 0;
        case M_AUTOCATCH: return catch_mode;
        case M_LOGLVL:    return cs.log_level;
        case M_ADV:       return cs.adv_enabled;
        case M_PROFILE:   return device;
        case M_COLOR:     return font_color;
        case M_THEME:     return ui_theme;
        case M_LANGUAGE:  return ui_language;
        case M_SCREENSAVER: return menu_seconds_index(screensaver_time);
        case M_MENU_TIMEOUT: return menu_seconds_index(menu_timeout_time);
        case M_AUTOLOCK:  return auto_lock_enabled;
    }
    return 0;
}

static void menu_value_str(int row, int v, char *buf, size_t n) {
    switch (row) {
        case M_BACKLIGHT:
            if (v == 0) snprintf(buf, n, "%s", ui_tr("off", "eteint"));
            else snprintf(buf, n, "%d", v);
            break;
        case M_LED: case M_AUTOSPIN: case M_ADV: case M_AUTOLOCK:
            snprintf(buf, n, "%s", ui_tr(v ? "on" : "off", v ? "oui" : "non"));
            break;
        case M_AUTOCATCH:
            if (v == PGP_CATCH_OFF) snprintf(buf, n, "%s", ui_tr("off", "non"));
            else if (v == PGP_CATCH_ALL) snprintf(buf, n, "%s", ui_tr("all", "tous"));
            else if (v == PGP_CATCH_NEW_ONLY) snprintf(buf, n, "%s", ui_tr("new only", "nouveaux"));
            else snprintf(buf, n, "?");
            break;
        case M_LANGUAGE:
            snprintf(buf, n, "%s", v == UI_LANG_FR ? "Francais" : "English");
            break;
        case M_THEME:
            snprintf(buf, n, "%s", ui_theme_def_for(v).label);
            break;
        case M_PROFILE:
            // Empty slots are labelled instead of offered as a number.
            if (pgp_slot_configured((uint8_t)v)) snprintf(buf, n, "%d", v);
            else snprintf(buf, n, "%s", ui_tr("Empty", "Vide"));
            break;
        case M_SCREENSAVER: case M_MENU_TIMEOUT:
            menu_seconds_str(v, buf, n);
            break;
        default: snprintf(buf, n, "%d", v); break;
    }
}

static void menu_apply_profile_setting(int row, int v)
{
    pgp_ui_state_snapshot_t snapshot;
    portENTER_CRITICAL(&pgp_ui_snapshot_mux);
    snapshot = pgp_ui_snapshot;
    portEXIT_CRITICAL(&pgp_ui_snapshot_mux);
    if (!snapshot.valid || !snapshot.settings_valid) {
        ESP_LOGW("UI", "no active profile slot for this setting");
        return;
    }

    bool set_autospin = row == M_AUTOSPIN;
    if (set_autospin) {
        v = v ? 1 : 0;
    } else {
        if (v < PGP_CATCH_OFF) v = PGP_CATCH_OFF;
        if (v > PGP_CATCH_NEW_ONLY) v = PGP_CATCH_NEW_ONLY;
    }
    if (!pgp_post_profile_setting(snapshot.slot, snapshot.conn_id, snapshot.generation,
                                  snapshot.bda, set_autospin, v != 0, (uint8_t)v)) {
        ESP_LOGW("UI", "could not queue per-slot setting on BTC");
    }
}

static void menu_queue_control_setting(int row, control_setting_field_t field, uint8_t value)
{
    if (control_set_setting_field(field, value)) {
        ESP_LOGI("UI", "control row=%d field=%d value=%u queued on BTC; NVS commit not confirmed",
                 row, (int)field, (unsigned)value);
    } else {
        ESP_LOGW("UI", "control row=%d field=%d value=%u queue failed; setting not applied or committed",
                 row, (int)field, (unsigned)value);
    }
}

static void menu_apply(int row, int v) {
    ESP_LOGI("UI", "apply row=%d value=%d", row, v);
    switch (row) {
        case M_BACKLIGHT:
            if (v <= 0) {
                backlight_level = 0;
                ui_screen_off();
            } else {
                backlight_level = v;
                menu_backlight_preview = (uint8_t)v;
                set_backlight(screen_on);
            }
            nvs_request_write();
            ESP_LOGI("UI", "backlight level=%u NVS write requested; commit not confirmed", backlight_level);
            break;
        case M_MAXCONN:
            if (v < PGP_MAX_CONNECTIONS_MIN) v = PGP_MAX_CONNECTIONS_MIN;
            if (v > PGP_MAX_CONNECTIONS_MAX) v = PGP_MAX_CONNECTIONS_MAX;
            menu_queue_control_setting(row, CONTROL_SETTING_MAX_CONNECTIONS, (uint8_t)v);
            break;
        case M_LED:
            menu_queue_control_setting(row, CONTROL_SETTING_LED_ENABLED, v ? 1 : 0);
            break;
        case M_AUTOSPIN:
        case M_AUTOCATCH:
            menu_apply_profile_setting(row, v);
            break;
        case M_LOGLVL:
            if (v < PGP_LOG_LEVEL_MIN) v = PGP_LOG_LEVEL_MIN;
            if (v > PGP_LOG_LEVEL_MAX) v = PGP_LOG_LEVEL_MAX;
            menu_queue_control_setting(row, CONTROL_SETTING_LOG_LEVEL, (uint8_t)v);
            break;
        case M_ADV:
            if (v && !pgp_keys_valid) {
                ESP_LOGW("UI", "advertising stays off while PGP keys are missing");
                break;
            }
            menu_queue_control_setting(row, CONTROL_SETTING_ADV_ENABLED, v ? 1 : 0);
            break;
        case M_PROFILE:
            if (!pgp_slot_configured((uint8_t)v)) {
                // Never load or reboot into an empty slot.
                ESP_LOGW("UI", "profile P%d is empty; not applied", v);
                menu_edit_value = device; // resync the editor to the active slot
                break;
            }
            if (v != device) {
                int8_t previous_device = device;
                device = (int8_t)v;
                set_device((uint8_t)device);
                /* The restart flush can wait for BTC. Do not leave the old
                 * advertising gate valid after the MAC/key globals change.
                 * Even this radio-only stop is serialized with GAP/BTC state. */
                pgp_keys_valid = false;
                if (!pgp_post_btc(pgp_stop_advertising_btc_handler, NULL)) {
                    ESP_LOGW("UI", "could not queue advertising stop before restart");
                }
                fflush(stdout);
                menu_on = 0;
                if (!pgp_restart_from_ui()) {
                    /* The checked flush runs before the helper's final UI
                     * write, so the new slot was not synchronously persisted.
                     * Restore the old RAM profile and queue a coherent snapshot
                     * plus advertising restart; neither is claimed committed or
                     * active without its own completion path. */
                    device = previous_device;
                    set_device((uint8_t)device);
                    pgp_keys_valid = pgp_slot_configured((uint8_t)device);
                    nvs_request_write();
                    menu_on = 1;
                    if (!pgp_post_btc(pgp_start_advertising_btc_handler, NULL)) {
                        ESP_LOGW("UI", "profile restart aborted; RAM profile P%d restored; advertising restart queue failed (radio state not confirmed)",
                                 device);
                    } else {
                        ESP_LOGI("UI", "profile restart aborted; RAM profile P%d restored; advertising restart queued",
                                 device);
                    }
                }
            }
            break;
        case M_COLOR:
            if (v < 0) v = 0;
            if (v >= color_size) v = color_size - 1;
            font_color = (int8_t)v;
            nvs_request_write();
            break;
        case M_LANGUAGE:
            ui_language = v == UI_LANG_FR ? UI_LANG_FR : UI_LANG_EN;
            nvs_request_write();
            ESP_LOGI("UI", "language=%s", ui_language == UI_LANG_FR ? "fr" : "en");
            break;
        case M_THEME:
            // A theme change recolors every layer. OK queues the per-key save;
            // the edit->list transition requests exactly one full repaint, and
            // a later menu->Home transition repaints the underlying Home layer.
            if (v < UI_THEME_CLASSIC || v >= UI_THEME_COUNT) v = UI_THEME_POKEDEX;
            ui_theme = (uint8_t)v;
            nvs_request_write();
            ESP_LOGI("UI", "theme=%s", ui_theme_name());
            break;
        case M_SCREENSAVER:
            if (v < 0 || v > 4) v = 2;
            screensaver_time = ss_opts[v];
            screensaver = screensaver_time;
            nvs_request_write();
            break;
        case M_MENU_TIMEOUT:
            if (v < 0 || v > 4) v = 2;
            menu_timeout_time = ss_opts[v];
            menu_idle = menu_timeout_time;
            nvs_request_write();
            break;
        case M_AUTOLOCK:
            auto_lock_enabled = v ? 1 : 0;
            nvs_request_write();
            ESP_LOGI("UI", "auto lock=%u (queued)", auto_lock_enabled);
            break;
    }
}

static void menu_power_off(void) {
    ESP_LOGI("GPIO", "menu: power off");
    ui_store_lock_state(0); // intentional power off also clears a retained lock
    ui_screen_off();
    // Commit before cutting the battery rail; on battery the rail can collapse
    // immediately after the latch is released.
    nvs_write();
    fflush(stdout);
    pgp_flush_lifetime_before_sleep();
#if CONFIG_EXAMPLE_DISPLAY_TYPE == 4
    gpio_hold_dis(POWER_LATCH_GPIO);
    gpio_set_level(POWER_LATCH_GPIO, 0);
#endif
    vTaskDelay(1500 / portTICK_PERIOD_MS);
    // Fallback when still powered (USB; on battery the rail has already
    // collapsed by now). Never enter a wake-source-less sleep: arm the PWR
    // wake source first, and if it cannot be armed stay awake on a usable
    // screen instead of sleeping unrecoverably.
    esp_err_t wake_err = ui_enable_pwr_wake();
    if (wake_err != ESP_OK) {
        ESP_LOGE("GPIO", "power-off fallback: PWR wake unavailable (%s); staying awake",
                 esp_err_to_name(wake_err));
        ui_screen_on();
        return;
    }
    esp_deep_sleep_start();
}

static int menu_compute_first(void) {
    int first = menu_index - MENU_VISIBLE / 2;
    if (first < 0) first = 0;
    if (first > M_COUNT - MENU_VISIBLE) first = M_COUNT - MENU_VISIBLE;
    return first;
}

static void menu_open(void) {
    ui_note_activity();
    menu_on = 1;
    menu_idle = menu_timeout_time;
    menu_index = 0;
    menu_edit = 0;
    menu_confirm = MENU_CONFIRM_NONE;
    menu_first_row = menu_compute_first();
    menu_refresh = 1;
    settings_overlay_on = 0;
    settings_overlay_request = 0;
    settings_overlay_hide_request = 0;
    // menu_refresh plus the Home -> menu mode change produce one full frame.
    ESP_LOGI("UI", "menu open");
}

// Shared menu teardown. note_activity is false for the inactivity-timeout
// path: a timeout is not user activity, so it must not reset the screensaver
// or the Ready countdown. Explicit closes (Back / Exit / button) pass true.
static void menu_close_common(uint8_t note_activity) {
    if (menu_edit && menu_index == M_BACKLIGHT) {
        // Timeout/close cancels a live preview just like explicit Back.
        set_backlight(screen_on);
        ESP_LOGI("UI", "backlight preview cancelled on menu close, restored=%u", backlight_level);
    }
    menu_on = 0;
    menu_idle = 0;
    menu_edit = 0;
    menu_confirm = MENU_CONFIRM_NONE;
    menu_refresh = 1;
    settings_overlay_on = 0;
    settings_overlay_request = 0;
    settings_overlay_hide_request = 0;
    if (note_activity) ui_note_activity();
    // The menu -> Home mode change performs the single full home repaint.
}

static void menu_close(void) {
    menu_close_common(1);
    ESP_LOGI("UI", "menu close");
}

static void menu_close_timeout(void) {
    menu_close_common(0); // no ui_note_activity(): timeout is not activity
    ESP_LOGI("UI", "menu close (inactivity timeout)");
}

static void menu_preview_edit(void)
{
    // Backlight is previewed immediately, but the persisted backlight_level is
    // deliberately left untouched until OK. Level 0 keeps the last visible
    // preview so the user can still see the editor and cancel; OK applies off.
    if (menu_edit && menu_index == M_BACKLIGHT && menu_edit_value > 0) {
        menu_backlight_preview = (uint8_t)menu_edit_value;
        set_backlight_level(1, menu_backlight_preview);
    }
    if (menu_edit) {
        ESP_LOGI("UI", "edit row=%d value=%d preview=%u saved=%u",
                 menu_index, menu_edit_value, menu_backlight_preview, backlight_level);
    }
}

static void menu_next(void) {
    if (menu_confirm != MENU_CONFIRM_NONE) return;
    if (menu_edit) {
        int v;
        if (menu_index == M_PROFILE) {
            // PGP profile: only configured slots are selectable (empty skipped).
            v = pgp_next_configured_slot(menu_edit_value, +1);
        } else {
            int minv = menu_minval(menu_index);
            int maxv = menu_maxval(menu_index);
            v = menu_edit_value + 1;
            if (v > maxv) v = minv;
        }
        menu_edit_value = v;
        menu_preview_edit();
        // No menu_refresh: render_menu_dynamic() repaints only the value and
        // hint regions, so stepping values never flashes the whole editor.
        return;
    }
    menu_index = (menu_index + 1) % M_COUNT;
    menu_first_row = menu_compute_first();
    // No menu_refresh: render_menu_dynamic() repaints only the old/new row
    // strips, or just the list region + page indicator on a page change.
}

static void menu_prev(void) {
    if (menu_confirm != MENU_CONFIRM_NONE) return;
    if (menu_edit) {
        int v;
        if (menu_index == M_PROFILE) {
            // PGP profile: only configured slots are selectable (empty skipped).
            v = pgp_next_configured_slot(menu_edit_value, -1);
        } else {
            int minv = menu_minval(menu_index);
            int maxv = menu_maxval(menu_index);
            v = menu_edit_value - 1;
            if (v < minv) v = maxv;
        }
        menu_edit_value = v;
        menu_preview_edit();
        // Regional value/hint redraw only (see menu_next).
        return;
    }
    menu_index = (menu_index - 1 + M_COUNT) % M_COUNT;
    menu_first_row = menu_compute_first();
    // Regional row/list redraw only (see menu_next).
}

static void menu_activate(void) {
    if (menu_confirm != MENU_CONFIRM_NONE) return;
    ESP_LOGI("UI", "activate row=%d edit=%u value=%d", menu_index, menu_edit, menu_edit_value);
    if (menu_edit) {
        menu_apply(menu_index, menu_edit_value);
        menu_edit = 0;
        menu_refresh = 1;
        return;
    }
    if (menu_index == M_LOCK) {
        ui_lock_screen();
        return;
    }
    if (menu_index == M_POWEROFF) {
        menu_confirm = MENU_CONFIRM_POWEROFF;
        menu_refresh = 1;
        return;
    }
    if (menu_index == M_RESTART) {
        menu_confirm = MENU_CONFIRM_RESTART;
        menu_refresh = 1;
        return;
    }
    if (menu_index == M_EXIT) {
        menu_close();
        return;
    }
    menu_edit = 1;
    menu_edit_value = menu_value(menu_index);
    menu_backlight_preview = backlight_level > 0 ? backlight_level : 3;
    menu_refresh = 1;
    ESP_LOGI("UI", "edit start row=%d value=%d", menu_index, menu_edit_value);
}

static void menu_back(void) {
    ESP_LOGI("UI", "back menu=%u edit=%u confirm=%u", menu_on, menu_edit, menu_confirm);
    if (menu_confirm != MENU_CONFIRM_NONE) {
        menu_confirm = MENU_CONFIRM_NONE;
        menu_refresh = 1;
    } else if (menu_edit) {
        if (menu_index == M_BACKLIGHT) {
            // Cancel discards the live preview and restores the saved duty.
            set_backlight(screen_on);
            ESP_LOGI("UI", "backlight preview cancelled, restored=%u", backlight_level);
        }
        menu_edit = 0;
        menu_refresh = 1;
    } else {
        menu_close();
    }
}

static void menu_confirm_action(bool confirmed) {
    uint8_t action = menu_confirm;
    menu_confirm = MENU_CONFIRM_NONE;
    menu_refresh = 1;
    if (!confirmed) return;
    if (action == MENU_CONFIRM_POWEROFF) {
        menu_power_off();
    } else if (action == MENU_CONFIRM_RESTART) {
        fflush(stdout);
        (void)pgp_restart_from_ui(); // failure aborts with a warning and returns to the list
    }
}

// Text helpers keep every label inside its own region, including on 240x240.
static int ui_fit_text(const char *text, char *buf, size_t n, int max_width) {
    if (n == 0) return 0;
    snprintf(buf, n, "%s", text ? text : "");
    if (max_width < 0) max_width = 0;
    size_t len = strlen(buf);
    while (len > 0 && TFT_getStringWidth(buf) > max_width) {
        buf[--len] = '\0';
    }
    return TFT_getStringWidth(buf);
}

static void ui_text_limited(const char *text, int x, int y, int max_width) {
    char buf[64];
    ui_fit_text(text, buf, sizeof(buf), max_width);
    TFT_print(buf, x, y);
}

static void ui_text_center_at(const char *text, int center_x, int y, int max_width) {
    char buf[64];
    int width = ui_fit_text(text, buf, sizeof(buf), max_width);
    TFT_print(buf, center_x - width / 2, y);
}

static void ui_text_center(const char *text, int y, int max_width) {
    ui_text_center_at(text, _width / 2, y, max_width);
}

static void ui_draw_button(int x, int y, int w, int h, const char *label, bool primary) {
    color_t col = ui_fg();
    // A button whose top edge sits inside the header bar is drawn as an
    // outline on the bar (Pokédex only; Classic has no bars and keeps the
    // exact original white/GUI-color button).
    bool on_bar = ui_chrome() && ui_chrome_header_h > 0 && y < ui_chrome_header_h;
    if (primary) {
        TFT_fillRect(x, y, w, h, ui_accent());
        _fg = ui_on_accent();
        _bg = ui_accent();
        TFT_drawRect(x, y, w, h, ui_accent());
    } else if (on_bar) {
        TFT_fillRect(x, y, w, h, ui_accent());
        _fg = ui_on_accent();
        _bg = ui_accent();
        TFT_drawRect(x, y, w, h, ui_on_accent());
    } else {
        ui_fill_bg(x, y, w, h);
        _fg = col;
        _bg = ui_bg();
        TFT_drawRect(x, y, w, h, col);
    }
    TFT_setFont(h < 40 ? DETAIL_FONT : MAIN_FONT, NULL);
    ui_text_center_at(label, x + w / 2, y + (h - TFT_getfontheight()) / 2, w - 8);
}

// Stat values never truncate digits: when the MAIN_FONT rendering is wider
// than its column (five digits and up), the value falls back to DETAIL_FONT
// instead of being cut off by ui_fit_text(). Classic behavior is unchanged
// for every value that already fit.
static void draw_stat_value_at(const char *text, int center_x, int y, int max_width)
{
    char buf[16];
    snprintf(buf, sizeof(buf), "%s", text);
    TFT_setFont(MAIN_FONT, NULL);
    if (TFT_getStringWidth(buf) > max_width) {
        TFT_setFont(DETAIL_FONT, NULL);
        y += 6; // keep the smaller digits vertically centered in the same slot
    }
    ui_text_center_at(buf, center_x, y, max_width);
}

// One list row strip. Always fills its own 29 px strip first so a regional
// redraw can repaint a single row over any previous content (selected or not).
static void draw_menu_row(int row, int y)
{
    int selected = (row == menu_index);
    if (selected) {
        TFT_fillRect(4, y, _width - 8, MENU_ROWH - 1, ui_accent());
        _fg = ui_on_accent();
        _bg = ui_accent();
    } else {
        ui_fill_bg(4, y, _width - 8, MENU_ROWH - 1);
        _fg = ui_fg();
        _bg = ui_bg();
    }
    TFT_setFont(DETAIL_FONT, NULL);

    char raw_value[32];
    char value[32];
    if (row == M_LOCK && !touch_available) snprintf(raw_value, sizeof(raw_value), "n/a");
    else if (row >= M_LOCK) snprintf(raw_value, sizeof(raw_value), ">");
    else menu_value_str(row, menu_value(row), raw_value, sizeof(raw_value));
    int value_w = ui_fit_text(raw_value, value, sizeof(value), 80);
    int label_max = _width - 16 - value_w - 10;
    if (label_max < 24) label_max = 24;
    ui_text_limited(menu_label(row), 8, y + 9, label_max);
    TFT_print(value, _width - 8 - value_w, y + 9);
    _fg = ui_fg();
    _bg = ui_bg();
}

// Top-right page indicator ("1-6/18"). Regional redraws clear only its own
// strip; the title and the separator never lose their pixels.
static void draw_menu_page_indicator(void)
{
    char page[32];
    int last = menu_first_row + MENU_VISIBLE;
    if (last > M_COUNT) last = M_COUNT;
    snprintf(page, sizeof(page), "%d-%d/%d", menu_first_row + 1, last, M_COUNT);
    ui_fill_bg(MENU_PAGE_X, MENU_PAGE_Y, _width - MENU_PAGE_X, MENU_PAGE_H);
    _fg = ui_bar_fg();
    _bg = ui_zone_bg(MENU_PAGE_Y);
    TFT_setFont(DETAIL_FONT, NULL);
    int page_w = TFT_getStringWidth(page);
    TFT_print(page, _width - 8 - page_w, 6);
}

// Value-only update: repaint list rows, not the title, page indicator,
// separators, buttons or theme chrome.
static void draw_menu_rows_region(void)
{
    ui_fill_bg(0, MENU_Y0, _width, MENU_LIST_END - MENU_Y0);
    for (int i = 0; i < MENU_VISIBLE && (menu_first_row + i) < M_COUNT; i++) {
        draw_menu_row(menu_first_row + i, MENU_Y0 + i * MENU_ROWH);
    }
}

// Page change: repaint only the list region plus the page indicator. Title,
// separator and the bottom buttons keep their pixels (no full-frame flash).
static void draw_menu_list_region(void)
{
    draw_menu_rows_region();
    draw_menu_page_indicator();
}

static void draw_menu(void) {
    draw_theme_chrome(26, -1); // red header bar on the title strip (Pokédex)
    _fg = ui_bar_fg();
    _bg = ui_zone_bg(6);
    TFT_setFont(DETAIL_FONT, NULL);

    menu_first_row = menu_compute_first();
    ui_text_limited(ui_tr("SETTINGS", "REGLAGES"), 8, 6, 112);
    draw_menu_page_indicator();
    TFT_drawFastHLine(4, 24, _width - 8, ui_separator(24));

    for (int i = 0; i < MENU_VISIBLE && (menu_first_row + i) < M_COUNT; i++) {
        draw_menu_row(menu_first_row + i, MENU_Y0 + i * MENU_ROWH);
    }

    _fg = ui_fg();
    _bg = ui_bg();
    // Touch-only scrolling and an explicit Back button; physical buttons remain
    // available in parallel for the same previous/next/back actions.
    ui_draw_button(4, _height - 28, 72, 28, "^", false);
    ui_draw_button(84, _height - 28, 72, 28, ui_tr("Back", "Retour"), true);
    ui_draw_button(164, _height - 28, 72, 28, "v", false);
}

// Editor value + hint regions only. The row label, title, Back button,
// -/OK/+ buttons and the bottom hint keep their pixels when the value changes.
static void draw_menu_edit_value(void)
{
    _fg = ui_fg();
    _bg = ui_bg();
    ui_fill_bg(0, MENU_EDIT_VALUE_Y, _width, MENU_EDIT_VALUE_H);
    char value[32];
    menu_value_str(menu_index, menu_edit_value, value, sizeof(value));
    TFT_setFont(MAIN_FONT, NULL);
    ui_text_center(value, 78, _width - 20);

    // The hint depends on the value for the Backlight row (live preview).
    ui_fill_bg(0, MENU_EDIT_HINT_Y, _width, MENU_EDIT_HINT_H);
    TFT_setFont(DETAIL_FONT, NULL);
    const char *hint = ui_tr("OK = save", "OK = sauver");
    if (menu_index == M_BACKLIGHT) {
        hint = menu_edit_value == 0 ? ui_tr("OK = screen off", "OK = ecran eteint")
                                     : ui_tr("Live preview", "Apercu direct");
    }
    ui_text_center(hint, 112, _width - 16);
    _fg = ui_fg();
    _bg = ui_bg();
}

static void draw_menu_edit(void) {
    draw_theme_chrome(28, -1); // header bar tall enough for the Back button
    _fg = ui_bar_fg();
    _bg = ui_zone_bg(6);
    TFT_setFont(DETAIL_FONT, NULL);
    ui_text_limited(ui_tr("EDIT", "EDITION"), 8, 6, 80);
    // Only this explicit rectangle is a touch Back target. The old whole top
    // and bottom strips caused accidental exits around the row/buttons.
    ui_draw_button(164, 2, 68, 26, ui_tr("Back", "Retour"), false);
    _fg = ui_fg();
    _bg = ui_bg();
    TFT_setFont(DETAIL_FONT, NULL);
    TFT_drawFastHLine(4, 32, _width - 8, ui_separator(32));
    ui_text_center(menu_label(menu_index), 44, _width - 16);

    draw_menu_edit_value();

    ui_draw_button(8, UI_BTN_Y, UI_BTN_W, UI_BTN_H, "-", false);
    ui_draw_button(84, UI_BTN_Y, UI_BTN_W, UI_BTN_H, "OK", true);
    ui_draw_button(160, UI_BTN_Y, UI_BTN_W, UI_BTN_H, "+", false);
    _fg = ui_fg();
    _bg = ui_bg();
    TFT_setFont(DETAIL_FONT, NULL);
    ui_text_center(ui_tr("BOOT=OK  PWR long=Back", "BOOT=OK  PWR long=Retour"),
                   _height - 18, _width - 12);
}

static void draw_menu_confirm(void) {
    draw_theme_chrome(28, -1); // header bar tall enough for the Back button
    _fg = ui_bar_fg();
    _bg = ui_zone_bg(6);
    TFT_setFont(DETAIL_FONT, NULL);
    ui_text_limited(ui_tr("CONFIRM", "CONFIRMER"), 8, 6, 112);
    ui_draw_button(164, 2, 68, 26, ui_tr("Back", "Retour"), false);
    _fg = ui_fg();
    _bg = ui_bg();
    TFT_setFont(DETAIL_FONT, NULL);
    TFT_drawFastHLine(4, 32, _width - 8, ui_separator(32));
    TFT_setFont(MAIN_FONT, NULL);
    const char *message = menu_confirm == MENU_CONFIRM_POWEROFF
                              ? ui_tr("Power off?", "Eteindre?")
                              : ui_tr("Restart?", "Redemarrer?");
    ui_text_center(message, 62, _width - 16);
    TFT_setFont(DETAIL_FONT, NULL);
    ui_text_center(ui_tr("Choose an option", "Choisir une option"), 104, _width - 16);
    ui_draw_button(20, UI_CONFIRM_Y, UI_CONFIRM_W, UI_CONFIRM_H, ui_tr("NO", "NON"), false);
    ui_draw_button(130, UI_CONFIRM_Y, UI_CONFIRM_W, UI_CONFIRM_H, ui_tr("YES", "OUI"), true);
    _fg = ui_fg();
    _bg = ui_bg();
    TFT_setFont(DETAIL_FONT, NULL);
    ui_text_center(ui_tr("PWR long = Back", "PWR long = Retour"), _height - 18, _width - 12);
}

// Shared session-stat values for Home and the Lock screen. BTC publishes the
// sum of every active phone's caught/fled/spin session counters; the total
// returns to zero when the last phone disconnects or the device reboots.
// FLED is the reference's actual fled event, not a seen-minus-caught estimate.
static void stat_values(int values[3])
{
    pgp_ui_state_snapshot_t snapshot;
    portENTER_CRITICAL(&pgp_ui_snapshot_mux);
    snapshot = pgp_ui_snapshot;
    portEXIT_CRITICAL(&pgp_ui_snapshot_mux);
    values[0] = snapshot.valid ? snapshot.stats.caught : 0;
    values[1] = snapshot.valid ? snapshot.stats.fled : 0;
    values[2] = snapshot.valid ? snapshot.stats.spin : 0;
}

// Lock-screen stats band geometry (240x240): three equal columns across the
// top, language-neutral icon above the numeric value, no text labels. The
// band owns y in [0, LOCK_STATS_H); the separator and everything below belong
// to the rest of the lock screen and are never touched by a stats redraw.
#define LOCK_STATS_H     60
#define LOCK_ICON_CY     16
#define LOCK_VALUES_Y    32
#define LOCK_SEPARATOR_Y 64

// Language-neutral icons drawn with TFT primitives only. Each fits in a box
// of roughly 20x20 px centered on (cx, cy). `bg` is the color of the surface
// behind the icon, used for the cutouts (button face / pin hole) so the icon
// sits correctly on the screen background or on a chrome bar.

// Caught: a Poké Ball (outline, equator band, ring button). Also reused on
// the lock screen and the Pokedex boot splash.
static void draw_icon_pokeball(int cx, int cy, int r, color_t col, color_t bg)
{
    int btn = r / 3; // center button radius
    TFT_drawCircle(cx, cy, r, col);
    TFT_drawFastHLine(cx - r, cy, 2 * r + 1, col);
    TFT_fillCircle(cx, cy, btn, bg);  // button face, clears the band behind it
    TFT_drawCircle(cx, cy, btn, col); // button ring
}

// Fled: a right-pointing motion arrow (solid head, shaft, trailing speed lines).
static void draw_icon_fled(int cx, int cy, color_t col)
{
    TFT_fillTriangle(cx + 9, cy, cx + 1, cy - 6, cx + 1, cy + 6, col);
    TFT_drawFastHLine(cx - 4, cy, 6, col);
    TFT_drawFastHLine(cx - 10, cy - 4, 5, col);
    TFT_drawFastHLine(cx - 10, cy + 4, 5, col);
}

// Stops: a map pin (solid head with a hole, tapered point).
static void draw_icon_pin(int cx, int cy, color_t col, color_t bg)
{
    TFT_fillTriangle(cx, cy + 10, cx - 5, cy, cx + 5, cy, col);
    TFT_fillCircle(cx, cy - 3, 6, col);
    TFT_fillCircle(cx, cy - 3, 2, bg); // hole
}

// Small Master Ball for the left of the Home title: purple upper half with a
// symmetric white M, light lower half, dark equator and center button. A light
// outer halo separates the purple from the Pokedex red bar. Scanline fills keep
// the shape circular without any external/copyrighted image asset.
static void draw_icon_masterball(int cx, int cy, int r)
{
    const color_t purple = {128,61,171};
    const color_t light = {244,244,244};
    const color_t dark = {59,35,70};
    const color_t white = {255,255,255};

    TFT_fillCircle(cx, cy, r + 1, light); // high-contrast halo on the red bar
    for (int dy = -r; dy <= r; dy++) {
        int span = 0;
        while ((span + 1) * (span + 1) + dy * dy <= r * r) span++;
        color_t fill = dy < 0 ? purple : (dy > 0 ? light : dark);
        TFT_drawFastHLine(cx - span, cy + dy, 2 * span + 1, fill);
    }
    TFT_drawCircle(cx, cy, r, dark);
    TFT_drawFastHLine(cx - r, cy, 2 * r + 1, dark);
    TFT_fillCircle(cx, cy, 3, dark);
    TFT_fillCircle(cx, cy, 2, light);

    /* Explicit symmetric pixels avoid TFT_drawLine's vertical endpoint and
     * Bresenham asymmetry at this tiny size. This 9x4 M stays entirely on the
     * purple half (no white-on-halo top row) and ends above the button. */
    int left = cx - 4;
    int right = cx + 4;
    int top = cy - 7;
    TFT_drawFastVLine(left, top, 4, white);
    TFT_drawFastVLine(right, top, 4, white);
    for (int dy = 0; dy <= 2; dy++) {
        int offset = 3 - dy;
        TFT_drawFastHLine(cx - offset, top + dy, 1, white);
        TFT_drawFastHLine(cx + offset, top + dy, 1, white);
    }
    TFT_drawFastHLine(cx, top + 3, 1, white);
}

// Physical-Pokedex cues on the fixed Home/boot header: the Master Ball and the
// red/yellow/green indicator trio. The header is not part of any regional
// dirty region, so dynamic Home updates cannot erase it.
static void draw_pokedex_header_decor(void)
{
    const color_t indicator_rim = {90,20,20};
    const color_t lights[3] = {
        {255,82,82}, {255,213,74}, {76,175,80}
    };

    draw_icon_masterball(17, 13, 9);
    for (int i = 0; i < 3; i++) {
        int x = 140 + i * 14;
        TFT_fillCircle(x, 13, 4, indicator_rim);
        TFT_fillCircle(x, 13, 3, lights[i]);
    }
}

// The three stat columns: icon on top, numeric value below, no text labels.
// Icons use the theme foreground; the values keep the GUI color so that
// setting stays meaningful as a secondary accent in both themes.
static void draw_lock_stats(void)
{
    color_t col = ui_fg();
    int values[3];
    stat_values(values);
    int column_width = _width / 3;
    _fg = ui_stat_accent();
    _bg = ui_bg();
    for (int i = 0; i < 3; i++) {
        int center_x = i * column_width + column_width / 2;
        if (i == 0) draw_icon_pokeball(center_x, LOCK_ICON_CY, 9, col, ui_bg());
        else if (i == 1) draw_icon_fled(center_x, LOCK_ICON_CY, col);
        else draw_icon_pin(center_x, LOCK_ICON_CY, col, ui_bg());
        char buf[16];
        snprintf(buf, sizeof(buf), "%d", values[i]);
        draw_stat_value_at(buf, center_x, LOCK_VALUES_Y, column_width - 8);
    }
    _fg = col;
    _bg = ui_bg();
}

// Regional redraw of only the stats band while locked (UI_DIRTY_STATS): the
// separator, title, instructions, progress bar and hint stay untouched, so a
// stat change never flashes the whole screen.
static void draw_lock_stats_region(void)
{
    ui_fill_bg(0, 0, _width, LOCK_STATS_H);
    draw_lock_stats();
}

static void draw_lock_progress(void)
{
    color_t col = ui_fg();
    int fill = (176 * lock_progress) / 100;
    ui_fill_bg(32, 152, 176, 20);
    if (fill > 0) {
        TFT_fillRect(32, 152, fill, 20, ui_accent2()); // yellow hold progress
    }
    TFT_drawRect(30, 150, 180, 24, col);

    // Only the bar and percentage are redrawn while the finger is held.
    ui_fill_bg(0, 180, _width, 24);
    _fg = col;
    _bg = ui_bg();
    TFT_setFont(DETAIL_FONT, NULL);
    char buf[32];
    if (lock_touch_active) snprintf(buf, sizeof(buf), "%u%%", lock_progress);
    else snprintf(buf, sizeof(buf), "%s", ui_tr("Waiting for touch", "En attente contact"));
    ui_text_center(buf, 184, _width - 16);
}

static void draw_lock_screen(void)
{
    // No header bar here: the live stats band is the top of this layer. The
    // red footer bar carries the early-release hint (Pokédex theme).
    draw_theme_chrome(0, 210);
    _fg = ui_fg();
    _bg = ui_bg();
    // Live stats across the top: same three values as Home, icons instead of
    // text labels, numeric values below each icon. Included in every full
    // lock redraw so the icons can never go missing.
    draw_lock_stats();
    TFT_drawFastHLine(0, LOCK_SEPARATOR_Y, _width, ui_separator(LOCK_SEPARATOR_Y));
    _fg = ui_fg();
    _bg = ui_bg();
    TFT_setFont(MAIN_FONT, NULL);
    ui_text_center(ui_tr("SCREEN LOCKED", "ECRAN BLOQUE"), 74, _width - 12);
    TFT_setFont(DETAIL_FONT, NULL);
    char hold[40];
    snprintf(hold, sizeof(hold), "%s %u s", ui_tr("Touch + hold", "Maintenir"),
             (unsigned)(UI_LOCK_HOLD_US / 1000000LL));
    ui_text_center(hold, 108, _width - 16);
    ui_text_center(ui_tr("anywhere to unlock", "n'importe ou"), 126, _width - 16);
    draw_lock_progress();
    _fg = ui_bar_fg(); // the hint sits on the footer bar
    _bg = ui_zone_bg(216);
    TFT_setFont(DETAIL_FONT, NULL);
    ui_text_center(ui_tr("Release early to cancel", "Relacher tot annule"), 216, _width - 12);
}

static void render_menu(void) {
    if (menu_confirm != MENU_CONFIRM_NONE) draw_menu_confirm();
    else if (menu_edit) draw_menu_edit();
    else draw_menu();
    // Snapshot what is now on screen for the regional (dirty) renderer.
    menu_drawn_index = menu_index;
    menu_drawn_first = menu_first_row;
    menu_drawn_edit_value = menu_edit_value;
    menu_drawn_edit = menu_edit;
    menu_drawn_confirm = menu_confirm;
    menu_values_dirty = 0; // the full list/editor already includes current values
}

// Regional menu renderer: repaints only what changed since the last frame.
// Full-layer transitions (open/close, list<->edit<->confirm, language or
// color change) go through render_menu() via menu_refresh/mode_changed.
static void render_menu_dynamic(void)
{
    if (menu_edit != menu_drawn_edit || menu_confirm != menu_drawn_confirm) {
        // Sub-layer changed without a full refresh request: stay safe.
        render_menu();
        return;
    }
    if (menu_confirm != MENU_CONFIRM_NONE) return; // static confirm layer
    if (menu_edit) {
        if (menu_edit_value != menu_drawn_edit_value) {
            // Value step: only the value and hint regions are repainted.
            draw_menu_edit_value();
            menu_drawn_edit_value = menu_edit_value;
        }
        return;
    }
    if (menu_first_row != menu_drawn_first) {
        // Page change and pending value changes coalesce into one list repaint.
        draw_menu_list_region();
        menu_values_dirty = 0;
        menu_drawn_first = menu_first_row;
        menu_drawn_index = menu_index;
    } else if (menu_values_dirty) {
        // External/local setting publication changes values, not static chrome.
        // The rows also include the current selection, so no second row pass.
        draw_menu_rows_region();
        menu_values_dirty = 0;
        menu_drawn_index = menu_index;
    } else if (menu_index != menu_drawn_index) {
        // Same page: repaint only the old and new 30 px row strips. The old
        // row is drawn with the current menu_index, so it renders unselected.
        int old_pos = menu_drawn_index - menu_drawn_first;
        int new_pos = menu_index - menu_first_row;
        if (old_pos >= 0 && old_pos < MENU_VISIBLE) {
            draw_menu_row(menu_drawn_index, MENU_Y0 + old_pos * MENU_ROWH);
        }
        if (new_pos >= 0 && new_pos < MENU_VISIBLE && new_pos != old_pos) {
            draw_menu_row(menu_index, MENU_Y0 + new_pos * MENU_ROWH);
        }
        menu_drawn_index = menu_index;
    }
}

// =============================================================================
// TOUCH PANEL (CST816, Waveshare ESP32-S3-Touch-LCD-1.54)
//  Home: tap opens Settings. List: one tap on a row opens its editor/action.
//  Only the drawn Back rectangles navigate back; large invisible strips are
//  intentionally not used because they caused accidental returns to Home.
// =============================================================================
static bool ui_touch_hit(int x, int y, int rx, int ry, int rw, int rh)
{
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

static void touch_handle(int x, int y)
{
    if (!screen_on || backlight_level == 0) return;

    if (menu_confirm != MENU_CONFIRM_NONE) {
        if (ui_touch_hit(x, y, 164, 2, 68, 26)) menu_back();
        else if (ui_touch_hit(x, y, 20, UI_CONFIRM_Y, UI_CONFIRM_W, UI_CONFIRM_H)) menu_confirm_action(false);
        else if (ui_touch_hit(x, y, 130, UI_CONFIRM_Y, UI_CONFIRM_W, UI_CONFIRM_H)) menu_confirm_action(true);
        return;
    }

    if (menu_edit) {
        if (ui_touch_hit(x, y, 164, 2, 68, 26)) {
            menu_back();
        } else if (ui_touch_hit(x, y, 8, UI_BTN_Y, UI_BTN_W, UI_BTN_H)) {
            ESP_LOGI("UI", "touch minus row=%d", menu_index);
            menu_prev();
        } else if (ui_touch_hit(x, y, 84, UI_BTN_Y, UI_BTN_W, UI_BTN_H)) {
            ESP_LOGI("UI", "touch OK row=%d", menu_index);
            menu_activate();
        } else if (ui_touch_hit(x, y, 160, UI_BTN_Y, UI_BTN_W, UI_BTN_H)) {
            ESP_LOGI("UI", "touch plus row=%d", menu_index);
            menu_next();
        }
        return;
    }

    if (!menu_on) {
        menu_open();
        return;
    }

    // Title and unused space are deliberately inert.
    if (y < MENU_Y0) return;
    if (y >= MENU_LIST_END) {
        int by = _height - 28;
        if (ui_touch_hit(x, y, 4, by, 72, 28)) menu_prev();
        else if (ui_touch_hit(x, y, 84, by, 72, 28)) menu_back();
        else if (ui_touch_hit(x, y, 164, by, 72, 28)) menu_next();
        return;
    }

    int idx = (y - MENU_Y0) / MENU_ROWH;
    if (idx < 0 || idx >= MENU_VISIBLE) return;
    menu_first_row = menu_compute_first();
    int row = menu_first_row + idx;
    if (row < 0 || row >= M_COUNT) return;

    // Direct activation avoids the old select-then-tap-again sequence, which
    // made the second tap land on Back when coordinates were near an edge.
    menu_index = (int8_t)row;
    menu_first_row = menu_compute_first();
    menu_refresh = 1;
    ESP_LOGI("UI", "touch row=%d", row);
    menu_activate();
}

static void touch_task(void *arg)
{
    int x = 0, y = 0;
    uint8_t read_errors = 0;

    // Two-tap-to-wake gesture state machine ( LCD off, MCU running ).
    //   TT_IDLE        : no finger down, no pending tap
    //   TT_FIRST_DOWN  : first press in progress (started at tt_down_us)
    //   TT_WAIT_SECOND : first short tap released at tt_release_us; waiting
    //                    for the second press within TT_GAP_MAX_US
    //   TT_SECOND_DOWN : second press in progress (started at tt_down_us),
    //                    its down already satisfied the gap window
    // A wake is posted only on the second RELEASE, and only when both presses
    // were shorter than TT_TAP_MAX_US and the second down came at most
    // TT_GAP_MAX_US after the first release. The first tap never posts any
    // event, so it cannot open Settings or activate a control.
    enum { TT_IDLE, TT_FIRST_DOWN, TT_WAIT_SECOND, TT_SECOND_DOWN };
    uint8_t tt_state = TT_IDLE;
    int64_t tt_down_us = 0;
    int64_t tt_release_us = 0;
    const int64_t TT_TAP_MAX_US = 250000LL; // each press must be shorter
    const int64_t TT_GAP_MAX_US = 400000LL; // second down <= this after first release

    ESP_LOGI("TOUCH", "[touch task start] available=%d", touch_available);
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(40));
        if (!touch_available) continue;

        if (!screen_on || backlight_level == 0) {
            // LCD off but the MCU is running (Screensaver timeout or manual
            // screen-off): keep polling the CST816S for two-tap-to-wake.
            // Ready deep sleep never reaches this code - the MCU is asleep
            // and GPIO48 (touch INT) is not an RTC wake source, so PWR
            // (GPIO5) remains the only wake path there.
            int sample = touch_poll(&x, &y);
            int down = (sample > 0) ? 1 : 0; // a bus glitch reads as "no finger"
            int64_t now = esp_timer_get_time();

            switch (tt_state) {
                case TT_IDLE:
                    if (down) {
                        tt_state = TT_FIRST_DOWN;
                        tt_down_us = now;
                    }
                    break;
                case TT_FIRST_DOWN:
                    if (!down) {
                        if (now - tt_down_us < TT_TAP_MAX_US) {
                            tt_state = TT_WAIT_SECOND;
                            tt_release_us = now;
                        } else {
                            tt_state = TT_IDLE; // long press: not a tap
                        }
                    }
                    break;
                case TT_WAIT_SECOND:
                    if (down) {
                        if (now - tt_release_us <= TT_GAP_MAX_US) {
                            tt_state = TT_SECOND_DOWN;
                            tt_down_us = now;
                        } else {
                            // Gap expired: this press starts a new first tap.
                            tt_state = TT_FIRST_DOWN;
                            tt_down_us = now;
                        }
                    } else if (now - tt_release_us > TT_GAP_MAX_US) {
                        tt_state = TT_IDLE; // window expired, no second tap
                    }
                    break;
                case TT_SECOND_DOWN:
                    if (!down) {
                        if (now - tt_down_us < TT_TAP_MAX_US) {
                            ESP_LOGI("TOUCH", "two-tap wake gesture (locked=%d)", screen_locked);
                            ui_post_event(UI_EVT_TOUCH_WAKE, x, y);
                        }
                        tt_state = TT_IDLE;
                    }
                    break;
            }

            // Phantom suppression stays armed the whole time the panel is
            // off: the wake gesture itself never produces a touch down/up,
            // and after the wake a real release followed by a fresh press is
            // required before any input is accepted (no accidental Settings
            // open, no accidental unlock-hold start).
            touch_prev_down = 1;
            touch_down_state = 0;
            touch_wait_release = 1;
            read_errors = 0;
            continue;
        }

        tt_state = TT_IDLE; // gesture tracking only runs while the LCD is off

        int sample = touch_poll(&x, &y);
        if (sample < 0) {
            // A shared-bus glitch is not a finger release. Tolerate two bad
            // reads; a real 0 sample still releases immediately.
            if (touch_prev_down) {
                read_errors++;
                ESP_LOGW("TOUCH", "read error while pressed (%u/3)", read_errors);
                if (read_errors < 3) continue;
            }
            sample = 0;
            read_errors = 0;
        } else {
            read_errors = 0;
        }
        int down = sample;

        if (touch_wait_release) {
            // Swallow all input until the panel reports a real release (no
            // finger). This removes the phantom TOUCH_UP that the forced
            // touch_prev_down=1 produced on the first poll after every wake.
            touch_down_state = 0;
            if (!down) {
                touch_wait_release = 0;
                touch_prev_down = 0;
            }
            continue;
        }

        touch_down_state = (uint8_t)down;
        if (down && !touch_prev_down) {
            int64_t now = esp_timer_get_time();
            if (screen_locked || now - touch_last_us > 250000) {
                touch_last_us = now;
                ESP_LOGI("TOUCH", "touch down at %d,%d (menu=%d edit=%d confirm=%d locked=%d)",
                         x, y, menu_on, menu_edit, menu_confirm, screen_locked);
                ui_post_event(UI_EVT_TOUCH, x, y);
            }
        } else if (!down && touch_prev_down) {
            ESP_LOGI("TOUCH", "touch up at %d,%d", x, y);
            ui_post_event(UI_EVT_TOUCH_UP, x, y);
        }
        touch_prev_down = (uint8_t)down;
    }
}

static void pgp_button_send_btc(void *context) {
    pgp_button_request_t *request = context;
    esp_gatt_if_t gatts_ifs[PGP_MAX_SLOTS];
    uint16_t conn_ids[PGP_MAX_SLOTS];
    /* Target lookup, generation validation and sending are one BTC work item:
     * disconnect/reuse cannot redirect this request between those steps. */
    size_t count = pgp_button_targets(request, gatts_ifs, conn_ids, PGP_MAX_SLOTS);
    for (size_t i = 0; i < count; i++) {
        pgp_handshake_slot_t *state = pgp_handshake_get(conn_ids[i]);
        if (state != NULL && state->model == PGP_MODEL_PLUS_PLUS) {
            pgp_pp_send_button_press(gatts_ifs[i], conn_ids[i], state->pp.active_ball);
        } else {
            esp_ble_gatts_send_indicate(gatts_ifs[i], conn_ids[i],
                    led_button_handle_table[IDX_CHAR_BUTTON_VAL],
                    sizeof(request->value), request->value, false);
        }
    }
    free(request);
}

static void auto_button_task(void *pvParameters) {
    ESP_LOGI("BUTTON", "[button task start]");
    while (1) {
        pgp_button_request_t request;
        if (xQueueReceive(button_queue, &request, portMAX_DELAY)) {
            pgp_button_request_t *copy = malloc(sizeof(*copy));
            if (copy == NULL) {
                ESP_LOGW(GATTS_TABLE_TAG, "button request dropped (allocation failed)");
                continue;
            }
            *copy = request;
            if (!pgp_post_btc(pgp_button_send_btc, copy)) {
                free(copy);
                ESP_LOGW(GATTS_TABLE_TAG, "button request dropped (BTC queue full)");
            }
        }
    }
}

static void ui_handle_ok(void)
{
    if (screen_locked || !screen_on || backlight_level == 0) return;

    /* Deliberately contextual: BOOT validates only the editor's visible OK
     * button. It never activates list rows or the destructive YES/OUI button
     * on Power off / Restart confirmations. PLUS long keeps its old behavior.
     * Outside the editor it is completely inert, including activity timers. */
    if (!menu_on || !menu_edit || menu_confirm != MENU_CONFIRM_NONE) return;
    ui_note_activity();
    ESP_LOGI("UI", "BOOT OK row=%d", menu_index);
    menu_activate();
}

static void ui_handle_plus(bool long_press)
{
    if (screen_locked) return;
    if (!screen_on || backlight_level == 0) return;

    if (menu_confirm != MENU_CONFIRM_NONE) {
        if (long_press) menu_confirm_action(true);
        return;
    }
    if (menu_on) {
        if (long_press) menu_activate();
        else menu_next();
        return;
    }

    if (long_press) {
        font_color = (font_color + 1) % color_size;
        ui_set_refresh();
        nvs_request_write();
    } else {
        menu_open();
    }
}

static void ui_handle_pwr_short(void)
{
    if (screen_locked) {
        // PWR may wake the panel, but it never bypasses the touch hold.
        if (!screen_on || backlight_level == 0) {
            ui_screen_on();
        }
        return;
    }
    if (menu_confirm != MENU_CONFIRM_NONE) {
        menu_back();
        return;
    }
    if (menu_on) {
        menu_prev();
        return;
    }
    if (!screen_on || backlight_level == 0) {
        ui_screen_on();
        return;
    }

    if (backlight_level > 1) {
        backlight_level--;
        set_backlight(1);
        settings_overlay_request = 1; // overlay_refresh draws the changed value
    } else {
        // Level zero is a real off state: no invisible touch targets.
        backlight_level = 0;
        ui_screen_off();
    }
    nvs_request_write();
}

static void ui_handle_pwr_long(void)
{
    if (screen_locked) {
        if (!screen_on || backlight_level == 0) {
            ui_screen_on();
        }
        return;
    }
    if (menu_on || menu_confirm != MENU_CONFIRM_NONE) {
        menu_back();
        return;
    }
    if (screen_on && backlight_level > 0) {
        backlight_level = 0;
        ui_screen_off();
        nvs_request_write();
    } else {
        // ui_screen_on() queues a write only for the exceptional 0 -> default wake.
        ui_screen_on();
    }
}

static void ui_handle_event(const ui_event_t *event)
{
    switch (event->type) {
        case UI_EVT_TOUCH_WAKE:
            // Two-tap-to-wake completed while the LCD was off. Same wake path
            // as PWR: ui_screen_on() applies the saved backlight level (a
            // saved level of 0 wakes at the visible factory default). When
            // screen_locked is set this only lights the panel on the lock
            // screen - the continuous 2s hold is still required to unlock,
            // and the gesture posted no UI_EVT_TOUCH so no hold was started.
            if (!screen_on || backlight_level == 0) {
                ui_screen_on();
                ESP_LOGI("UI", "two-tap wake (locked=%d)", screen_locked);
            }
            break;
        case UI_EVT_TOUCH:
            if (screen_on && backlight_level > 0) {
                ui_note_activity();
                if (screen_locked) {
                    lock_touch_active = 1;
                    lock_touch_started_us = esp_timer_get_time();
                    lock_progress = 0;
                    lock_progress_dirty = 1;
                    ESP_LOGI("UI", "unlock hold started");
                } else {
                    touch_handle(event->x, event->y);
                }
            }
            break;
        case UI_EVT_TOUCH_UP:
            if (screen_locked && lock_touch_active) {
                // Regional redraw only: ui_cancel_lock_hold() marks
                // lock_progress_dirty, so no full-screen refresh is needed.
                // Touch-down and the continuous-held path already count as
                // activity, so a release must not reset the idle timers.
                ESP_LOGI("UI", "unlock hold cancelled at %u%%", lock_progress);
                ui_cancel_lock_hold();
            }
            break;
        case UI_EVT_OK_SHORT:
            ui_handle_ok();
            break;
        case UI_EVT_PLUS_SHORT:
        case UI_EVT_PLUS_LONG:
            if (!screen_locked && screen_on && backlight_level > 0) {
                ui_note_activity();
                ui_handle_plus(event->type == UI_EVT_PLUS_LONG);
            }
            break;
        case UI_EVT_PWR_SHORT:
            ui_note_activity();
            ui_handle_pwr_short();
            break;
        case UI_EVT_PWR_LONG:
            ui_note_activity();
            ui_handle_pwr_long();
            break;
        case UI_EVT_PWR_OFF:
            menu_power_off();
            break;
        case UI_EVT_CONNECTING:
            if (display_state == 2) break; // duplicate publication is not activity
            display_state = 2;
            current_time = waiting_time;
            screensaver = screensaver_time;
            ui_dynamic_dirty |= UI_DIRTY_STATE;
            if (settings_overlay_on) overlay_refresh = 1; // overlay has its own BT row
            break;
        case UI_EVT_CONNECTED:
            // In particular, a duplicate Connected event must not restart the
            // session clock or repaint static Home chrome.
            if (display_state == 3) break;
            display_state = 3;
            minute = 60;
            second = 0;
            current_time = waiting_time;
            screensaver = screensaver_time;
            ui_dynamic_dirty |= UI_DIRTY_STATE;
            if (settings_overlay_on) overlay_refresh = 1; // overlay has its own BT row
            break;
        case UI_EVT_DISCONNECTED:
            // Preserve screen/menu state; only changed Home regions are dirty.
            if (display_state == 1) break;
            display_state = 1;
            minute = 60;
            second = 0;
            current_time = waiting_time;
            screensaver = screensaver_time;
            settings_overlay_on = 0;
            settings_overlay_request = 0;
            settings_overlay_hide_request = 0;
            overlay_refresh = 1;
            ui_dynamic_dirty |= UI_DIRTY_STATE;
            break;
        case UI_EVT_REFRESH:
            ui_set_refresh();
            break;
        case UI_EVT_STATS_CHANGED:
        case UI_EVT_SETTINGS_CHANGED:
            // Reconcile revisions, not just queue delivery. Regional Home/Lock
            // stats stay flicker-free even if an earlier notification dropped.
            ui_poll_snapshot_revisions();
            break;
    }
}

static void ui_update_lock_hold(int64_t now)
{
    if (!screen_locked || !lock_touch_active) return;
    // The polled level is a fallback in case a release event was dropped.
    if (!touch_down_state) {
        ESP_LOGI("UI", "unlock hold cancelled at %u%% (touch released)", lock_progress);
        ui_cancel_lock_hold();
        return;
    }
    int64_t held = now - lock_touch_started_us;
    if (held >= UI_LOCK_HOLD_US) {
        ui_unlock_screen();
        return;
    }
    uint8_t progress = (uint8_t)((held * 100) / UI_LOCK_HOLD_US);
    if (progress > 99) progress = 99;
    if (progress != lock_progress) {
        lock_progress = progress;
        lock_progress_dirty = 1;
    }
}

static void ui_second_tick(uint32_t task_time)
{
    uint8_t battery_sampled = 0;
    if (task_time % 5 == 0) {
        uint32_t mv = calculate_battery();
        battery_sampled = 1;
        ui_battery_mv = mv;
        // ADC noise that cannot change the percent, gauge, CHG or LOW pixels
        // does not cause a redraw. The dynamic renderer reuses this one sample.
        if (battery_view_signature(mv) != battery_drawn_signature) ui_battery_dirty = 1;
        // Battery protection remains in the render thread. A critical warning
        // replaces the current layer instead of drawing over the menu/overlay.
        if (!charging && mv > 2500 && mv < BATTERY_CUTOFF_MV) {
            if (++low_batt_count >= 2) {
                ESP_LOGW("BATTERY", "vbat=%lu mV critically low: cutting power to protect the cell", (unsigned long)mv);
                ui_store_lock_state(0);
                menu_close();
                settings_overlay_on = 0;
                draw_battery_critical();
                ui_clear_refresh();
                ui_dynamic_dirty = 0;
                ui_battery_dirty = 0;
                nvs_write();
                fflush(stdout);
                pgp_flush_lifetime_before_sleep();
                vTaskDelay(2000 / portTICK_PERIOD_MS);
#if CONFIG_EXAMPLE_DISPLAY_TYPE == 4
                gpio_hold_dis(POWER_LATCH_GPIO);
                gpio_set_level(POWER_LATCH_GPIO, 0);
#endif
                set_backlight(0);
                esp_deep_sleep_start();
                return;
            }
        } else {
            low_batt_count = 0;
        }
    }
    if (charge_stat_prev != charge_stat_active) {
        // STAT can toggle while the combined power heuristic stays high (for
        // example at end-of-charge above 4.15 V). Refresh CHG/bolt/overlay even
        // when there is no combined-power transition.
        if (!battery_sampled) {
            ui_battery_mv = calculate_battery();
            battery_sampled = 1;
        }
        charge_stat_prev = charge_stat_active;
        ui_battery_dirty = 1;
        if (settings_overlay_on) overlay_refresh = 1;
    }
    if (charging_prev != charging) {
        if (!battery_sampled) ui_battery_mv = calculate_battery();
        charging_prev = charging;
        current_time = waiting_time;
        screensaver = screensaver_time;
        // Only the Ready countdown and battery cluster can change on USB
        // plug/unplug; the title, stats, clock and center stay untouched.
        ui_dynamic_dirty |= UI_DIRTY_COUNTDOWN;
        ui_battery_dirty = 1;
        if (settings_overlay_on) overlay_refresh = 1; // overlay also prints Batt/CHG
    }

    if (menu_on && menu_timeout_time > 0 && screen_on && !screen_locked) {
        // A finger held on the panel is continuous activity: reset the idle
        // counter before decrementing so a long press cannot expire mid-gesture.
        if (touch_down_state) menu_idle = menu_timeout_time;
        if (menu_idle > 0) menu_idle--;
        if (menu_idle == 0) {
            ESP_LOGI("UI", "menu inactivity timeout, returning home");
            menu_close_timeout();
        }
    }

    if (display_state == 3) {
        // Session time keeps its original meaning; it is only rendered on the
        // connected home screen, never in Ready or in the settings menu.
        second--;
        if (second == -1) {
            second = 59;
            minute--;
        }
        if (minute == -1) {
            minute = 0;
            second = 0;
            ESP_LOGI("CLOCK", "Time is up; checking lifetime flush before restart..");
            fflush(stdout);
            (void)pgp_restart_from_ui(); // unsuccessful checked flush aborts this restart attempt
            return;
        }
        ui_dynamic_dirty |= UI_DIRTY_CLOCK;
        // Stats are revision-driven in ui_poll_snapshot_revisions(); do not
        // copy and sum the snapshot a second time on every 1 Hz clock tick.
        // Activity resets this timer on every input. Leaving a menu untouched
        // still turns the screen off, protecting the battery from indefinite drain.
        if (screensaver > 0 && charging == 0) {
            screensaver--;
            if (screensaver == 0) {
                ui_auto_lock_before_sleep("screensaver");
                ui_screen_off();
            }
        }
        // minute/second are RAM-only session state. Never commit them (or any
        // other unchanged UI setting) from this periodic render/input task.
    } else if (display_state == 1) {
        // Connecting (state 2) is deliberately sleep-proof during pairing.
        if (charging == 1 || OPTION_USE_SLEEP == 0) {
            current_time = waiting_time;
        } else {
            if (current_time > 0) {
                current_time--;
                ui_dynamic_dirty |= UI_DIRTY_COUNTDOWN;
            }
            if (current_time == 0) {
                // Arm the PWR wake source BEFORE touching the lock or the
                // screen: on failure we stay awake with no lock applied and
                // no off/on blink of the panel.
                esp_err_t wake_err = ui_enable_pwr_wake();
                if (wake_err != ESP_OK) {
                    // Fail safe: never enter a wake-source-less sleep that
                    // could leave the board unrecoverable without a power cycle.
                    ESP_LOGE("CLOCK", "PWR wake setup failed: %s; staying awake", esp_err_to_name(wake_err));
                    current_time = waiting_time; // back off rather than retry every second
                    return;
                }
                ESP_LOGI("CLOCK", "Ready inactivity timeout, entering deep sleep");
                ui_auto_lock_before_sleep("ready-depth-sleep");
                ui_screen_off();
                nvs_write();
                fflush(stdout);
                pgp_flush_lifetime_before_sleep();
                esp_bluedroid_disable();
                esp_bt_controller_disable();
                // Keep the ESP-IDF default ESP_PD_OPTION_AUTO for every power
                // domain. Manual OFF calls without matching ON calls decrement
                // the IDF reference counters and assert on ESP-IDF 5.3.
                esp_deep_sleep_start();
                return;
            }
        }
    }
}

static void render_frame(void)
{
    // Atomically take the full-redraw request. Periodic dirty flags are owned
    // by main_task and never require a full-screen white fill.
    uint8_t full_dirty = ui_take_refresh();
    uint8_t dynamic_dirty = ui_dynamic_dirty;
    uint8_t battery_dirty = ui_battery_dirty;
    ui_dynamic_dirty = 0;
    ui_battery_dirty = 0;

    static uint8_t last_mode = 255;
    uint8_t mode;
    if (!screen_on || backlight_level == 0) mode = 0;
    else if (screen_locked) mode = 4;
    else if (menu_on) mode = 1;
    else if (settings_overlay_on) mode = 2;
    else mode = 3;
    uint8_t mode_changed = (mode != last_mode);
    if (mode_changed) {
        ESP_LOGI("UI", "render mode=%u", mode);
        last_mode = mode;
    }

    if (mode == 0) {
        if (ui_screen_dirty || mode_changed) {
            display_clean();
            ui_screen_dirty = 0;
        }
        menu_refresh = 0;
        overlay_refresh = 0;
        return;
    }

    // Exactly one layer is eligible to draw during a frame. Mode transitions
    // always force a full frame, even if a flag was consumed by another event.
    if (mode == 4) {
        if (lock_refresh || full_dirty || mode_changed) {
            draw_lock_screen();
            lock_refresh = 0;
            lock_progress_dirty = 0;
        } else {
            if (lock_progress_dirty) {
                draw_lock_progress();
                lock_progress_dirty = 0;
            }
            if (dynamic_dirty & UI_DIRTY_STATS) {
                // Live stats while locked: repaint only the top stats band
                // (icons + values), never the whole screen.
                draw_lock_stats_region();
            }
        }
    } else if (mode == 1) {
        if (menu_refresh || mode_changed) {
            render_menu();
            menu_refresh = 0;
        } else {
            // Fluidity: regional redraws only (rows / list region / value).
            render_menu_dynamic();
        }
    } else if (mode == 2) {
        if (overlay_refresh || full_dirty || mode_changed) {
            draw_settings_overlay();
            overlay_refresh = 0;
        }
    } else if (full_dirty || mode_changed) {
        render_home();
    } else if (dynamic_dirty || battery_dirty) {
        render_home_dynamic(dynamic_dirty, battery_dirty);
    }
}

static void main_task(void *pvParameters) {
    uint32_t task_time = 0;
    int64_t last_tick_us = esp_timer_get_time();
    charging_prev = charging;
    charge_stat_prev = charge_stat_active;
    current_time = waiting_time;
    ui_set_refresh();
    ui_screen_dirty = 1;

    while (1) {
        ui_event_t event;
        if (ui_event_queue != NULL) {
            while (xQueueReceive(ui_event_queue, &event, 0) == pdTRUE) {
                ui_handle_event(&event);
            }
        }

        int64_t now = esp_timer_get_time();
        ui_update_lock_hold(now);
        if (settings_overlay_hide_request) {
            settings_overlay_hide_request = 0;
            if (settings_overlay_on) {
                settings_overlay_on = 0;
                overlay_refresh = 1;
                // The overlay -> Home mode change is the one full redraw.
            }
        }
        if (settings_overlay_request) {
            settings_overlay_request = 0;
            // A companion-app overlay never covers the menu or lock screen.
            if (screen_on && backlight_level > 0 && !menu_on && !screen_locked) {
                settings_overlay_on = 1;
                settings_overlay_until = now + 5000000LL;
                screensaver = screensaver_time;
                current_time = waiting_time;
                overlay_refresh = 1; // also covers an already-visible overlay
            }
        }
        if (settings_overlay_on && now >= settings_overlay_until) {
            settings_overlay_on = 0;
            overlay_refresh = 1;
            // No full_dirty request: mode_changed renders Home exactly once.
        }

        if (now - last_tick_us >= 1000000LL) {
            // Do not spiral after a long SPI/NVS operation; the next loop can
            // still process input within one 50 ms scheduling slot.
            last_tick_us = now;
            task_time++;
            ui_second_tick(task_time);
        }

        ui_poll_snapshot_revisions();
        ui_poll_control_settings();
        render_frame();
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

static void gpio_task(void* arg) {
    uint32_t io_num;
    uint8_t pressed0 = 1;
    uint8_t pressed1 = 1;
    int64_t press0_time = 0;
    int64_t press1_time = 0;
#if GPIO_INPUT_IO_2 >= 0
    uint8_t pressed2 = 1;
    int64_t press2_time = 0;
#endif

    for (;;) {
        if (xQueueReceive(gpio_evt_queue, &io_num, portMAX_DELAY) != pdTRUE) continue;
        int64_t now = esp_timer_get_time();
        switch (io_num) {
            case GPIO_INPUT_IO_0:
                // Track both edges even while the screen is off, so a stale
                // press can never become a long-press action on the next use.
                if (gpio_get_level(io_num) == 0) {
                    if (pressed0 == 1) {
                        pressed0 = 0;
                        press0_time = now;
                    }
                } else if (pressed0 == 0) {
                    int64_t held = now - press0_time;
                    pressed0 = 1;
                    ui_post_event(held >= 1200000 ? UI_EVT_PLUS_LONG : UI_EVT_PLUS_SHORT, 0, 0);
                }
                break;
            case GPIO_INPUT_IO_1:
                if (gpio_get_level(io_num) == 0) {
                    if (pressed1 == 1) {
                        pressed1 = 0;
                        press1_time = now;
                    }
                } else if (pressed1 == 0) {
                    int64_t held = now - press1_time;
                    pressed1 = 1;
                    ui_event_type_t type = held >= 4000000 ? UI_EVT_PWR_OFF :
                                           (held >= 1200000 ? UI_EVT_PWR_LONG : UI_EVT_PWR_SHORT);
                    ui_post_event(type, 0, 0);
                }
                break;
#if GPIO_INPUT_IO_2 >= 0
            case GPIO_INPUT_IO_2:
                if (gpio_get_level(io_num) == 0) {
                    if (pressed2 == 1) {
                        pressed2 = 0;
                        press2_time = now;
                    }
                } else if (pressed2 == 0) {
                    int64_t held = now - press2_time;
                    pressed2 = 1;
                    /* A long BOOT press is intentionally inert. Holding BOOT
                     * during reset still selects the ROM bootloader. */
                    if (held < 1200000) ui_post_event(UI_EVT_OK_SHORT, 0, 0);
                }
                break;
#endif
        }
    }
}

// =============================================================================
//                                GPIO
// =============================================================================

void configure_gpio() {
    gpio_config_t io_conf;
    io_conf.intr_type = GPIO_INTR_ANYEDGE; //GPIO_PIN_INTR_POSEDGE; //GPIO_INTR_ANYEDGE 
    io_conf.pin_bit_mask = GPIO_INPUT_PIN_SEL;
    io_conf.mode = GPIO_MODE_INPUT;
    io_conf.pull_down_en = 1;
    io_conf.pull_up_en = 1;
    esp_err_t error = gpio_config(&io_conf);
    if (error != ESP_OK) {
        printf("error configuring inputs \n");
    }

#if GPIO_OK_PIN_SEL != 0
    /* BOOT/GPIO0 is a strapping input. Use the official active-low pull-up
     * arrangement only; never enable its internal pull-down. This separate
     * configuration leaves the established PLUS/PWR electrical setup intact. */
    io_conf.intr_type = GPIO_INTR_ANYEDGE;
    io_conf.pin_bit_mask = GPIO_OK_PIN_SEL;
    io_conf.mode = GPIO_MODE_INPUT;
    io_conf.pull_down_en = 0;
    io_conf.pull_up_en = 1;
    error = gpio_config(&io_conf);
    if (error != ESP_OK) {
        printf("error configuring BOOT/OK input \n");
    }
#endif

#if GPIO_OUTPUT_PIN_SEL != 0
    io_conf.intr_type = GPIO_INTR_DISABLE;
    io_conf.mode = GPIO_MODE_OUTPUT;
    io_conf.pin_bit_mask = GPIO_OUTPUT_PIN_SEL;
    io_conf.pull_down_en = 0;
    io_conf.pull_up_en = 0;
    error = gpio_config(&io_conf);
    if (error != ESP_OK) {
        printf("error configuring outputs \n");
    }
#endif

    //create a queue to handle gpio event from isr
    gpio_evt_queue = xQueueCreate(10, sizeof (uint32_t));
    //start gpio task
    xTaskCreate(gpio_task, "gpio_task", 8192, NULL, 10, NULL);
    if (touch_available) {
        xTaskCreate(touch_task, "touch_task", 4096, NULL, 10, NULL);
    }

    gpio_install_isr_service(ESP_INTR_FLAG_DEFAULT);
    //hook isr handler for specific gpio pin
    gpio_isr_handler_add(GPIO_INPUT_IO_0, gpio_isr_handler, (void*) GPIO_INPUT_IO_0);
#if GPIO_INPUT_IO_1 >= 0
    gpio_isr_handler_add(GPIO_INPUT_IO_1, gpio_isr_handler, (void*) GPIO_INPUT_IO_1);
#endif
#if GPIO_INPUT_IO_2 >= 0
    gpio_isr_handler_add(GPIO_INPUT_IO_2, gpio_isr_handler, (void*) GPIO_INPUT_IO_2);
#endif
}

static void IRAM_ATTR gpio_isr_handler(void* arg) {
    uint32_t gpio_num = (uint32_t) arg;
    xQueueSendFromISR(gpio_evt_queue, &gpio_num, NULL);
}

// =============================================================================
//                                  NVS
// =============================================================================

typedef struct {
    uint32_t sequence;
    int8_t font_color;
    int8_t device;
    uint8_t backlight;
    uint8_t screensaver;
    uint8_t menu_timeout;
    uint8_t auto_lock;
    uint8_t language;
    uint8_t theme;
} ui_nvs_settings_t;

enum {
    UI_NVS_FONT_COLOR,
    UI_NVS_DEVICE,
    UI_NVS_BACKLIGHT,
    UI_NVS_SCREENSAVER,
    UI_NVS_MENU_TIMEOUT,
    UI_NVS_AUTO_LOCK,
    UI_NVS_LANGUAGE,
    UI_NVS_THEME,
    UI_NVS_FIELD_COUNT
};

typedef struct {
    const char *key;
    size_t offset;
} ui_nvs_field_desc_t;

static const ui_nvs_field_desc_t ui_nvs_fields[UI_NVS_FIELD_COUNT] = {
    [UI_NVS_FONT_COLOR]   = { "font_color",  offsetof(ui_nvs_settings_t, font_color) },
    [UI_NVS_DEVICE]       = { "device",      offsetof(ui_nvs_settings_t, device) },
    [UI_NVS_BACKLIGHT]    = { "backlight",   offsetof(ui_nvs_settings_t, backlight) },
    [UI_NVS_SCREENSAVER]  = { "screensaver", offsetof(ui_nvs_settings_t, screensaver) },
    [UI_NVS_MENU_TIMEOUT] = { "menu_to",     offsetof(ui_nvs_settings_t, menu_timeout) },
    [UI_NVS_AUTO_LOCK]    = { "auto_lock",   offsetof(ui_nvs_settings_t, auto_lock) },
    [UI_NVS_LANGUAGE]     = { "lang",        offsetof(ui_nvs_settings_t, language) },
    [UI_NVS_THEME]        = { "theme",       offsetof(ui_nvs_settings_t, theme) },
};

/* The cache describes known NVS contents, not just the last RAM snapshot.
 * Missing/invalid keys stay invalid in the mask so the next write repairs them
 * individually instead of repeatedly committing an unchanged whole struct. */
static ui_nvs_settings_t nvs_cache;
static uint8_t nvs_cache_valid_mask;
static QueueHandle_t nvs_write_queue;
static SemaphoreHandle_t nvs_io_mutex;
static portMUX_TYPE nvs_sequence_mux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t nvs_latest_sequence;
static uint32_t nvs_committed_sequence; // protected by nvs_io_mutex

static int8_t ui_nvs_default(uint8_t field)
{
    switch (field) {
        case UI_NVS_BACKLIGHT:    return UI_BACKLIGHT_DEFAULT;
        case UI_NVS_SCREENSAVER:  return 30;
        case UI_NVS_MENU_TIMEOUT: return 30;
        case UI_NVS_THEME:        return UI_THEME_POKEDEX;
        default:                  return 0; // color, device, auto lock, English
    }
}

static bool ui_nvs_value_valid(uint8_t field, int8_t value)
{
    switch (field) {
        case UI_NVS_FONT_COLOR:
            return value >= 0 && value < color_size;
        case UI_NVS_DEVICE:
            return value >= 0 && value < PGP_SLOT_COUNT;
        case UI_NVS_BACKLIGHT:
            return value >= 0 && value <= 3;
        case UI_NVS_SCREENSAVER:
        case UI_NVS_MENU_TIMEOUT:
            for (int i = 0; i < 5; i++) {
                if (value == (int8_t)ss_opts[i]) return true;
            }
            return false;
        case UI_NVS_AUTO_LOCK:
        case UI_NVS_LANGUAGE:
            return value >= 0 && value <= 1;
        case UI_NVS_THEME:
            return value >= UI_THEME_CLASSIC && value < UI_THEME_COUNT;
        default:
            return false;
    }
}

static void ui_nvs_apply(uint8_t field, int8_t value)
{
    switch (field) {
        case UI_NVS_FONT_COLOR:   font_color = value; break;
        case UI_NVS_DEVICE:       device = value; break;
        case UI_NVS_BACKLIGHT:    backlight_level = (uint8_t)value; break;
        case UI_NVS_SCREENSAVER:  screensaver_time = (uint8_t)value; break;
        case UI_NVS_MENU_TIMEOUT: menu_timeout_time = (uint8_t)value; break;
        case UI_NVS_AUTO_LOCK:    auto_lock_enabled = (uint8_t)value; break;
        case UI_NVS_LANGUAGE:     ui_language = (uint8_t)value; break;
        case UI_NVS_THEME:        ui_theme = (uint8_t)value; break;
        default: break;
    }
}

static int8_t ui_nvs_sanitized(uint8_t field, int8_t value)
{
    return ui_nvs_value_valid(field, value) ? value : ui_nvs_default(field);
}

static void nvs_capture_settings(ui_nvs_settings_t *settings)
{
    memset(settings, 0, sizeof(*settings));
    settings->font_color = ui_nvs_sanitized(UI_NVS_FONT_COLOR, font_color);
    settings->device = ui_nvs_sanitized(UI_NVS_DEVICE, device);
    settings->backlight = (uint8_t)ui_nvs_sanitized(UI_NVS_BACKLIGHT, (int8_t)backlight_level);
    settings->screensaver = (uint8_t)ui_nvs_sanitized(UI_NVS_SCREENSAVER, (int8_t)screensaver_time);
    settings->menu_timeout = (uint8_t)ui_nvs_sanitized(UI_NVS_MENU_TIMEOUT, (int8_t)menu_timeout_time);
    settings->auto_lock = (uint8_t)ui_nvs_sanitized(UI_NVS_AUTO_LOCK, (int8_t)auto_lock_enabled);
    settings->language = (uint8_t)ui_nvs_sanitized(UI_NVS_LANGUAGE, (int8_t)ui_language);
    settings->theme = (uint8_t)ui_nvs_sanitized(UI_NVS_THEME, (int8_t)ui_theme);
    portENTER_CRITICAL(&nvs_sequence_mux);
    settings->sequence = ++nvs_latest_sequence;
    portEXIT_CRITICAL(&nvs_sequence_mux);
}

static void nvs_cache_store(uint8_t field, int8_t value)
{
    ((uint8_t *)&nvs_cache)[ui_nvs_fields[field].offset] = (uint8_t)value;
    nvs_cache_valid_mask |= (uint8_t)(1u << field);
}

void nvs_init() {
    // Initialize NVS
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        // NVS partition was truncated and needs to be erased
        // Retry nvs_flash_init
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
    if (nvs_io_mutex == NULL) {
        nvs_io_mutex = xSemaphoreCreateMutex();
        if (nvs_io_mutex == NULL) ESP_LOGE("NVS", "could not create UI write mutex");
    }
}

#define UI_MIGRATION_KEY "ui_mig"
#define UI_MIGRATION_VERSION 1

static int8_t ui_migrated_backlight_value(int8_t stored)
{
    // Migrate only the old factory maximum. Explicit off/low/medium choices
    // and every choice made after this one-time migration are preserved.
    return stored == 3 ? UI_BACKLIGHT_DEFAULT : stored;
}

static void ui_migrate_defaults_once(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("storage", NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGW("NVS", "migration open failed: %s; defaults will be used", esp_err_to_name(err));
        return;
    }

    int8_t version = 0;
    err = nvs_get_i8(handle, UI_MIGRATION_KEY, &version);
    if (err == ESP_OK && version >= UI_MIGRATION_VERSION) {
        nvs_close(handle);
        return; // Never reset a user choice after the one-time migration.
    }
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW("NVS", "migration version read failed: %s", esp_err_to_name(err));
        nvs_close(handle);
        return;
    }

    int8_t stored = UI_BACKLIGHT_DEFAULT;
    esp_err_t backlight_err = nvs_get_i8(handle, "backlight", &stored);
    if (backlight_err != ESP_OK && backlight_err != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW("NVS", "migration backlight read failed: %s", esp_err_to_name(backlight_err));
        nvs_close(handle);
        return;
    }

    bool changed = false;
    esp_err_t write_err = ESP_OK;
    if (backlight_err == ESP_OK) {
        int8_t migrated = ui_migrated_backlight_value(stored);
        if (migrated != stored) {
            write_err = nvs_set_i8(handle, "backlight", migrated);
            changed = (write_err == ESP_OK);
        }
    }
    if (write_err == ESP_OK) write_err = nvs_set_i8(handle, UI_MIGRATION_KEY, UI_MIGRATION_VERSION);
    if (write_err == ESP_OK) write_err = nvs_commit(handle);
    if (write_err == ESP_OK) {
        ESP_LOGI("NVS", "migration v%d committed; backlight %s",
                 UI_MIGRATION_VERSION, changed ? "3->1" : "preserved");
    } else {
        ESP_LOGW("NVS", "migration v%d failed: %s; outcome unknown",
                 UI_MIGRATION_VERSION, esp_err_to_name(write_err));
    }
    nvs_close(handle);
}

void nvs_read() {
    // Defaults are applied first, so missing, unreadable and invalid keys can
    // never leave a previous RAM value behind. Session clock/countdowns are
    // deliberately reset below instead of loaded from legacy NVS keys.
    memset(&nvs_cache, 0, sizeof(nvs_cache));
    nvs_cache_valid_mask = 0;
    for (uint8_t field = 0; field < UI_NVS_FIELD_COUNT; field++) {
        ui_nvs_apply(field, ui_nvs_default(field));
    }

    nvs_handle_t handle;
    esp_err_t err = nvs_open("storage", NVS_READONLY, &handle);
    if (err != ESP_OK) {
        ESP_LOGW("NVS", "open for read failed: %s; using UI defaults", esp_err_to_name(err));
    } else {
        for (uint8_t field = 0; field < UI_NVS_FIELD_COUNT; field++) {
            int8_t value = ui_nvs_default(field);
            err = nvs_get_i8(handle, ui_nvs_fields[field].key, &value);
            if (err == ESP_OK && ui_nvs_value_valid(field, value)) {
                ui_nvs_apply(field, value);
                nvs_cache_store(field, value);
            } else {
                ui_nvs_apply(field, ui_nvs_default(field));
                if (err == ESP_OK) {
                    ESP_LOGW("NVS", "invalid %s=%d; using %d", ui_nvs_fields[field].key,
                             value, ui_nvs_default(field));
                } else if (err != ESP_ERR_NVS_NOT_FOUND) {
                    ESP_LOGW("NVS", "read %s failed: %s; using %d", ui_nvs_fields[field].key,
                             esp_err_to_name(err), ui_nvs_default(field));
                }
            }
        }
        nvs_close(handle);
    }

    // RAM-only session values: legacy "minute"/"second" keys are ignored and
    // are never written again. Persistent policy values remain in *_time flags.
    minute = 60;
    second = 0;
    current_time = waiting_time;
    screensaver = screensaver_time;
    menu_idle = menu_timeout_time;
    ESP_LOGI("NVS", "font_color=%d device=%d backlight=%u lang=%u auto_lock=%u menu_timeout=%u screensaver=%u theme=%u",
             font_color, device, backlight_level, ui_language, auto_lock_enabled,
             menu_timeout_time, screensaver_time, ui_theme);
}

/* Actual NVS access is serialized and sequence-checked. If a synchronous flush
 * commits a newer snapshot while an older worker item is pending, that older
 * item becomes a no-op and can never overwrite the newer settings. */
static bool nvs_store_settings_locked(const ui_nvs_settings_t *settings)
{
    if (settings->sequence < nvs_committed_sequence) return true;

    const uint8_t *new_bytes = (const uint8_t *)settings;
    const uint8_t *cached_bytes = (const uint8_t *)&nvs_cache;
    uint8_t needed_mask = 0;
    for (uint8_t field = 0; field < UI_NVS_FIELD_COUNT; field++) {
        uint8_t bit = (uint8_t)(1u << field);
        size_t offset = ui_nvs_fields[field].offset;
        if ((nvs_cache_valid_mask & bit) == 0 || new_bytes[offset] != cached_bytes[offset]) {
            needed_mask |= bit;
        }
    }
    if (needed_mask == 0) {
        nvs_committed_sequence = settings->sequence;
        return true; // no open, no commit, no flash wear for an unchanged snapshot
    }

    nvs_handle_t handle;
    esp_err_t err = nvs_open("storage", NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGW("NVS", "open for write failed: %s", esp_err_to_name(err));
        return false;
    }

    uint8_t written_mask = 0;
    bool ok = true;
    for (uint8_t field = 0; field < UI_NVS_FIELD_COUNT; field++) {
        uint8_t bit = (uint8_t)(1u << field);
        if ((needed_mask & bit) == 0) continue;
        int8_t value = (int8_t)new_bytes[ui_nvs_fields[field].offset];
        err = nvs_set_i8(handle, ui_nvs_fields[field].key, value);
        if (err == ESP_OK) {
            written_mask |= bit;
        } else {
            ok = false;
            ESP_LOGW("NVS", "write %s failed: %s", ui_nvs_fields[field].key, esp_err_to_name(err));
        }
    }

    if (written_mask != 0) {
        err = nvs_commit(handle);
        if (err == ESP_OK) {
            for (uint8_t field = 0; field < UI_NVS_FIELD_COUNT; field++) {
                if (written_mask & (uint8_t)(1u << field)) {
                    nvs_cache_store(field, (int8_t)new_bytes[ui_nvs_fields[field].offset]);
                }
            }
        } else {
            ok = false;
            nvs_cache_valid_mask = 0; // commit outcome is unknown; rewrite next time
            ESP_LOGW("NVS", "commit failed: %s", esp_err_to_name(err));
        }
    }
    nvs_close(handle);
    if (ok) {
        nvs_committed_sequence = settings->sequence;
        if (written_mask != 0) {
            ESP_LOGI("NVS", "committed seq=%lu keys=0x%02x",
                     (unsigned long)settings->sequence, (unsigned)written_mask);
        }
    }
    return ok;
}

static bool nvs_store_settings(const ui_nvs_settings_t *settings)
{
    if (nvs_io_mutex == NULL) return nvs_store_settings_locked(settings);
    if (xSemaphoreTake(nvs_io_mutex, portMAX_DELAY) != pdTRUE) return false;
    bool ok = nvs_store_settings_locked(settings);
    xSemaphoreGive(nvs_io_mutex);
    return ok;
}

/* Synchronous entry point retained for boot and power/restart barriers. Normal
 * render/input paths call nvs_request_write() instead. */
void nvs_write() {
    ui_nvs_settings_t settings;
    nvs_capture_settings(&settings);
    if (!nvs_store_settings(&settings)) {
        ESP_LOGW("NVS", "synchronous UI settings flush failed");
    }
}

static void nvs_request_write(void)
{
    ui_nvs_settings_t settings;
    nvs_capture_settings(&settings);
    if (nvs_write_queue == NULL) {
        // Boot/early-call fallback: never silently drop a setting if the worker
        // could not be created. Once running, input tasks only overwrite a
        // one-entry queue and never wait for NVS.
        if (!nvs_store_settings(&settings)) ESP_LOGW("NVS", "UI settings fallback write failed");
        return;
    }
    if (xQueueOverwrite(nvs_write_queue, &settings) != pdPASS) {
        ESP_LOGW("NVS", "UI settings queue failed; using synchronous fallback");
        if (!nvs_store_settings(&settings)) ESP_LOGW("NVS", "UI settings fallback write failed");
    }
}

static void nvs_worker_task(void *arg)
{
    (void)arg;
    ui_nvs_settings_t settings;
    while (xQueueReceive(nvs_write_queue, &settings, portMAX_DELAY) == pdTRUE) {
        // Coalesce a burst into the newest complete snapshot. Requests arriving
        // during the write remain queued for the next pass.
        TickType_t debounce = pdMS_TO_TICKS(75);
        vTaskDelay(debounce > 0 ? debounce : 1);
        ui_nvs_settings_t latest;
        while (xQueueReceive(nvs_write_queue, &latest, 0) == pdTRUE) settings = latest;

        bool ok = false;
        for (int attempt = 0; attempt < 3 && !ok; attempt++) {
            ok = nvs_store_settings(&settings);
            if (!ok && attempt < 2) vTaskDelay(pdMS_TO_TICKS(50));
        }
        if (!ok) ESP_LOGW("NVS", "deferred UI settings write failed after 3 attempts");
    }
}

static void nvs_worker_start(void)
{
    if (nvs_write_queue != NULL) return;
    if (nvs_io_mutex == NULL) {
        ESP_LOGE("NVS", "worker not started: mutex unavailable; writes use fallback");
        return;
    }
    nvs_write_queue = xQueueCreate(1, sizeof(ui_nvs_settings_t));
    if (nvs_write_queue == NULL) {
        ESP_LOGE("NVS", "worker queue allocation failed; writes use fallback");
        return;
    }
    if (xTaskCreate(nvs_worker_task, "ui_nvs", 4096, NULL, 5, NULL) != pdPASS) {
        ESP_LOGE("NVS", "worker task creation failed; writes use fallback");
        vQueueDelete(nvs_write_queue);
        nvs_write_queue = NULL;
    }
}

int8_t nvs_check_stats_change() {
    if (display_state == 3) {
        pgp_ui_state_snapshot_t snapshot;
        portENTER_CRITICAL(&pgp_ui_snapshot_mux);
        snapshot = pgp_ui_snapshot;
        portEXIT_CRITICAL(&pgp_ui_snapshot_mux);
        uint32_t sum = snapshot.valid
                           ? (uint32_t)snapshot.stats.caught + snapshot.stats.fled + snapshot.stats.spin
                           : 0;
        if (pgp_ui_stats_last_sum != sum) {
            pgp_ui_stats_last_sum = sum;
            return 1;
        }
    }
    return 0;
}

// =============================================================================
//                                DISPLAY
// =============================================================================

void init_display() {
    esp_err_t ret;

    // Display config
    tft_disp_type = DEFAULT_DISP_TYPE;
    _width = DEFAULT_TFT_DISPLAY_WIDTH; // smaller dimension
    _height = DEFAULT_TFT_DISPLAY_HEIGHT; // larger dimension
    max_rdclock = 8000000;

    // Initialize pins
    TFT_PinsInit();

    // Configure SPI bus and attach the display device (standard spi_master driver)
    spi_bus_config_t buscfg = {
        .miso_io_num = PIN_NUM_MISO, // set SPI MISO pin (-1 if not connected)
        .mosi_io_num = PIN_NUM_MOSI, // set SPI MOSI pin
        .sclk_io_num = PIN_NUM_CLK, // set SPI CLK pin
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 8 * 1024,
    };
    ret = spi_bus_initialize(SPI_BUS, &buscfg, SPI_DMA_CH_AUTO);
    assert(ret == ESP_OK);

    spi_device_interface_config_t devcfg = {
        .clock_speed_hz = DEFAULT_SPI_CLOCK, // clock out at DEFAULT_SPI_CLOCK
        .mode = 0, // SPI mode 0
        .spics_io_num = -1, // we will use external CS pin
        .queue_size = 7,
    };

    ret = spi_bus_add_device(SPI_BUS, &devcfg, &disp_spi);
    assert(ret == ESP_OK);
    ESP_LOGI("SPI", "display device added to spi bus (%d)", SPI_BUS);

    // ==== Test select/deselect ====
    ret = disp_select();
    assert(ret == ESP_OK);
    ret = disp_deselect();
    assert(ret == ESP_OK);

    ESP_LOGI("SPI", "attached display device");

    // Initialize display
    ESP_LOGI("SPI", "display init...");
    TFT_display_init();
    TFT_invertDisplay(INVERT_ON);

    TFT_resetclipwin();
    TFT_setRotation(LANDSCAPE);
    display_clean();
    TFT_setFont(MAIN_FONT, NULL);
    _fg = colors[font_color];
    _bg = TFT_WHITE; //TFT_WHITE;
    // Red = Cyan
    // Green = Pink
    // Yellow = Blue (dark)
    ESP_LOGI("SPI", "Done");
}


// Backlight: on the Waveshare board GPIO46 is driven by LEDC PWM so we get
// several brightness levels (3=100%, 2=65%, 1=30%, 0=off while the panel stays on).
#if PIN_NUM_BCKL > 0 && BACKLIGHT_USE_PWM
static const uint32_t backlight_duty[4] = {0, 308, 666, 1023}; // 10-bit duty: 0/30/65/100%

void backlight_init(void) {
    ledc_timer_config_t tcfg = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = 5000,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ledc_timer_config(&tcfg);
    ledc_channel_config_t ccfg = {
        .gpio_num = PIN_NUM_BCKL,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = LEDC_TIMER_0,
        .duty = 0,
        .hpoint = 0,
    };
    ledc_channel_config(&ccfg);
    set_backlight(screen_on);
    ESP_LOGI("GPIO", "backlight PWM on GPIO%d, level=%u", PIN_NUM_BCKL, backlight_level);
}
#endif

// Apply a specific duty without changing the persisted backlight_level. The
// editor uses this for live preview; OK alone updates the saved level.
static void set_backlight_level(uint8_t on, uint8_t level) {
    uint8_t lvl = level > 3 ? 3 : level;
#if PIN_NUM_BCKL > 0 && BACKLIGHT_USE_PWM
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, on ? backlight_duty[lvl] : 0);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
#elif PIN_NUM_BCKL > 0
    gpio_set_level(PIN_NUM_BCKL, (on && lvl > 0) ? PIN_BCKL_ON : PIN_BCKL_OFF);
#else
    (void)on;
    (void)lvl;
#endif
}

// Turn the LCD backlight on/off together with the screen state;
// when on, the current backlight_level (0..3) is applied.
static void set_backlight(uint8_t on) {
    set_backlight_level(on, backlight_level);
}

// ---------------------------------------------------------------------------
// On-screen settings overlay (shown for 5s after a button/app settings change)
// ---------------------------------------------------------------------------
void ui_show_settings_overlay(void) {
    // Called by the companion-app task; main_task owns the actual UI state.
    settings_overlay_request = 1;
}

void ui_hide_settings_overlay(void) {
    settings_overlay_hide_request = 1;
}

void draw_settings_overlay(void) {
    control_settings_t cs;
    control_get_settings_snapshot(&cs); /* coherent copy for the UI task */
    draw_theme_chrome(32, -1); // header bar tall enough for the MAIN title
    _fg = ui_bar_fg();
    _bg = ui_zone_bg(6);
    TFT_setFont(MAIN_FONT, NULL);
    ui_text_center(ui_tr("SETTINGS", "REGLAGES"), 6, _width - 16);
    _fg = ui_fg();
    _bg = ui_bg();
    TFT_setFont(DETAIL_FONT, NULL);
    TFT_drawFastHLine(4, 34, _width - 8, ui_separator(34));
    TFT_drawRect(6, 40, _width - 12, 168, ui_fg());

    char buf[96];
    int y = 48;
    const char *bt = display_state == 3 ? ui_tr("Connected", "Connecte")
                   : (display_state == 2 ? ui_tr("Connecting", "Connexion")
                                         : ui_tr("Ready", "Pret"));
    snprintf(buf, sizeof(buf), "BT     %s", bt);
    ui_text_limited(buf, 14, y, _width - 28); y += 19;
    uint32_t mv = calculate_battery();
    snprintf(buf, sizeof(buf), "%-7s%u%% %lumV%s%s", ui_tr("Batt", "Bat"), battery_char_value[0], (unsigned long)mv,
             charge_stat_active ? ui_tr(" CHG", " CHARGE") : "", (!charge_stat_active && mv > 2500 && mv < BATTERY_WARN_MV) ? ui_tr(" LOW", " BAS") : "");
    ui_text_limited(buf, 14, y, _width - 28); y += 19;
    snprintf(buf, sizeof(buf), "Conn   %u max", cs.max_connections);
    ui_text_limited(buf, 14, y, _width - 28); y += 19;
    snprintf(buf, sizeof(buf), "LED    %s", cs.led_enabled ? ui_tr("on", "oui") : ui_tr("off", "non"));
    ui_text_limited(buf, 14, y, _width - 28); y += 19;
    bool autospin;
    uint8_t catch_mode;
    ui_profile_settings(&autospin, &catch_mode);
    snprintf(buf, sizeof(buf), "Auto   %s%s", autospin ? "spin" : "-", catch_mode != PGP_CATCH_OFF ? ui_tr("+catch", "+capture") : "");
    ui_text_limited(buf, 14, y, _width - 28); y += 19;
    snprintf(buf, sizeof(buf), "Log    %u", cs.log_level);
    ui_text_limited(buf, 14, y, _width - 28); y += 19;
    snprintf(buf, sizeof(buf), "%-7s%u%s", ui_tr("Bkl", "Lum"), backlight_level, backlight_level == 0 ? ui_tr(" off", " eteint") : "");
    ui_text_limited(buf, 14, y, _width - 28); y += 19;
    snprintf(buf, sizeof(buf), "%-7sP%d", ui_tr("Dev", "App"), device);
    ui_text_limited(buf, 14, y, _width - 28);

    _fg = ui_fg();
    _bg = ui_bg();
    ui_text_center(ui_tr("Tap for full menu", "Toucher pour menu"), _height - 18, _width - 12);
}

void display_clean() {
    // Theme-aware clear using the chrome geometry of the layer that was last
    // rendered (a full layer render always re-establishes its own chrome).
    ui_fill_bg(0, 0, _width, _height);
}

void display_clean_status() {
    ui_fill_bg(0, _height - 30, _width, 30);
}

void display_clean_stats() {
    ui_fill_bg(0, 30, _width, 44);
}

void draw_screen() {
    _fg = ui_fg();
    _bg = ui_bg();
    TFT_setFont(DETAIL_FONT, NULL);
    TFT_drawFastHLine(0, 26, _width, ui_separator(26));
    TFT_drawFastHLine(0, _height - 30, _width, ui_separator(_height - 30));

    // Three equal columns, derived from the actual display width.
    const char *labels[3] = { ui_tr("CAUGHT", "PRIS"), ui_tr("FLED", "FUITES"), "STOPS" };
    int column_width = _width / 3;
    for (int i = 0; i < 3; i++) {
        int center_x = i * column_width + column_width / 2;
        ui_text_center_at(labels[i], center_x, 32, column_width - 6);
    }
}

// Home's bottom bar has three independent regions: active/max connections plus
// the Ready countdown or USB (left), connection state (center), and battery
// (right). A state change never repaints the fixed header or the other regions.
#define HOME_COUNTDOWN_W  80
#define HOME_BATTERY_W    76
#define HOME_CENTER_Y     74
#define HOME_CENTER_H     82
#define HOME_CONNECTION_X HOME_COUNTDOWN_W

static int home_connection_width(void)
{
    return _width - HOME_COUNTDOWN_W - HOME_BATTERY_W;
}

static void draw_countdown(void) {
    pgp_ui_state_snapshot_t snapshot;
    portENTER_CRITICAL(&pgp_ui_snapshot_mux);
    snapshot = pgp_ui_snapshot;
    portEXIT_CRITICAL(&pgp_ui_snapshot_mux);
    control_settings_t settings;
    control_get_settings_snapshot(&settings);

    char buf[24];
    if (display_state == 1 && OPTION_USE_SLEEP) {
        if (charging) {
            snprintf(buf, sizeof(buf), "%u/%u USB",
                     (unsigned)snapshot.active_connections,
                     (unsigned)settings.max_connections);
        } else {
            snprintf(buf, sizeof(buf), "%u/%u %us",
                     (unsigned)snapshot.active_connections,
                     (unsigned)settings.max_connections,
                     (unsigned)current_time);
        }
    } else {
        snprintf(buf, sizeof(buf), "%u/%u",
                 (unsigned)snapshot.active_connections,
                 (unsigned)settings.max_connections);
    }
    TFT_setFont(DETAIL_FONT, NULL);
    if (TFT_getStringWidth(buf) > HOME_COUNTDOWN_W - 12) {
        // Preserve the requested connection count; only the optional suffix
        // is dropped if a theme/font cannot fit it beside the center status.
        snprintf(buf, sizeof(buf), "%u/%u",
                 (unsigned)snapshot.active_connections,
                 (unsigned)settings.max_connections);
    }
    _fg = ui_bar_fg(); // active/max and the Ready countdown share the footer
    _bg = ui_zone_bg(_height - 18);
    ui_text_limited(buf, 8, _height - 18, HOME_COUNTDOWN_W - 12);
}

static void draw_countdown_region(void)
{
    ui_fill_bg(0, _height - 30, HOME_COUNTDOWN_W, 30);
    TFT_drawFastHLine(0, _height - 30, HOME_COUNTDOWN_W, ui_separator(_height - 30));
    draw_countdown();
}

static const char *home_connection_text(void)
{
    if (display_state == 3) return ui_tr("Connected", "Connecte");
    if (display_state == 2) return ui_tr("Connecting", "Connexion");
    if (display_state == 1) return ui_tr("Ready", "Pret");
    return "";
}

static void draw_connection_status(void)
{
    int width = home_connection_width();
    const char *state = home_connection_text();
    if (width < 24 || state[0] == '\0') return;
    _fg = ui_bar_fg();
    _bg = ui_zone_bg(_height - 18);
    TFT_setFont(DETAIL_FONT, NULL);
    ui_text_center_at(state, HOME_CONNECTION_X + width / 2, _height - 18, width - 8);
}

static void draw_connection_status_region(void)
{
    int width = home_connection_width();
    if (width <= 0) return;
    ui_fill_bg(HOME_CONNECTION_X, _height - 30, width, 30);
    TFT_drawFastHLine(HOME_CONNECTION_X, _height - 30, width, ui_separator(_height - 30));
    draw_connection_status();
}

// Fixed Home identity in every theme and every connection state. Only the
// Pokédex theme adds the Master Ball/indicator details; the ASCII title itself
// is unconditional and keeps the same position in every connection state.
static void draw_header_logo(void)
{
    color_t on_bar = ui_bar_fg();
    if (ui_deck()) draw_pokedex_header_decor();
    _fg = on_bar;
    _bg = ui_zone_bg(6);
    TFT_setFont(DETAIL_FONT, NULL);
    TFT_print("PokeCube", ui_deck() ? 30 : 8, 6);
}

// Center content is independent from the fixed header and bottom status. The
// region y=74..155 contains every boot/Ready/Connecting/Connected/no-keys
// variant, so connection transitions can repaint just this band.
static void draw_home_center_state(void)
{
    _fg = ui_fg();
    _bg = ui_bg();
    if (!pgp_keys_valid) {
        // Keep the key warning out of the title bar. BLE advertising remains
        // gated off and the settings menu remains reachable.
        TFT_setFont(MAIN_FONT, NULL);
        ui_text_center(ui_tr("NO KEYS", "AUCUNE CLE"), 88, _width - 16);
        TFT_setFont(DETAIL_FONT, NULL);
        ui_text_center(ui_tr("Add keys + reboot", "Ajouter cles + reboot"), 126, _width - 16);
        return;
    }

    if (display_state == 0) {
        if (ui_deck()) {
            draw_icon_pokeball(_width / 2, 96, 20, ui_accent(), ui_bg());
            TFT_setFont(MAIN_FONT, NULL);
            ui_text_center("PokeCube", 126, _width - 16);
        } else {
            TFT_setFont(POKEMON48_FONT, NULL);
            ui_text_center("PokeCube", 92, _width - 12);
        }
    } else if (display_state == 1) {
        TFT_setFont(MAIN_FONT, NULL);
        ui_text_center(ui_tr("Ready", "Pret"), 88, _width - 16);
        TFT_setFont(DETAIL_FONT, NULL);
        ui_text_center(ui_tr("Tap for settings", "Toucher pour reglages"), 126, _width - 16);
    } else if (display_state == 2) {
        TFT_setFont(MAIN_FONT, NULL);
        ui_text_center(ui_tr("Connecting", "Connexion"), 92, _width - 16);
        TFT_setFont(DETAIL_FONT, NULL);
        ui_text_center(ui_tr("Please wait", "Veuillez patienter"), 130, _width - 16);
    } else if (display_state == 3) {
        TFT_setFont(DETAIL_FONT, NULL);
        ui_text_center("SESSION", 80, _width - 16);
        draw_session_clock();
    }
}

void draw_status() {
    display_state_old = display_state;
    display_state_ready = charging;

    _fg = ui_bar_fg();
    _bg = ui_zone_bg(6);
    TFT_setFont(DETAIL_FONT, NULL);
    draw_header_logo();
    draw_home_center_state();
    draw_countdown();
    draw_connection_status();
}

static void draw_stat_values(void) {
    // Values keep the GUI color in all themes (secondary accent, lifted on dark
    // backgrounds); the background follows the active theme so regional
    // redraws never flash white.
    _fg = ui_stat_accent();
    _bg = ui_bg();
    int values[3];
    stat_values(values); // same three live values as the lock-screen icons
    int column_width = _width / 3;
    for (int i = 0; i < 3; i++) {
        char buf[16];
        snprintf(buf, sizeof(buf), "%d", values[i]);
        draw_stat_value_at(buf, i * column_width + column_width / 2, 48, column_width - 8);
    }
}

static void draw_session_clock(void) {
    if (display_state != 3) return;
    _fg = ui_stat_accent(); // GUI color stays the clock accent in all themes
    _bg = ui_bg();
    TFT_setFont(DIGITAL32_FONT, NULL);
    char str[16];
    snprintf(str, sizeof(str), "%02d:%02d", minute, second);
    int width = TFT_getStringWidth(str);
    // Digital32 gives every digit/colon the same 27px advance. TFT_print
    // replaces each glyph cell (background + new pixels) in one transaction,
    // so no white rectangle or full-region erase is needed once per second.
    TFT_print(str, (_width - width) / 2, 104);
}

void draw_stats() {
    // Session label/clock belong to the center-state region, not the stats
    // region; a stats update therefore never repaints static SESSION text.
    draw_stat_values();
}

void draw_device() {
    char str[10];
    snprintf(str, sizeof(str), "P%d", device);
    TFT_setFont(DETAIL_FONT, NULL);
    _fg = ui_bar_fg(); // top-right profile sits on the header bar
    _bg = ui_zone_bg(6);
    int width = TFT_getStringWidth(str);
    TFT_print(str, _width - 8 - width, 6);
}

static void render_home(void) {
    // A full frame is intentional: transitions cannot leave menu/overlay
    // pixels or old LOW/battery/countdown fragments behind. The theme chrome
    // (background, grid, red header/footer bars) is drawn first.
    draw_theme_chrome(26, 210);
    _fg = ui_fg();
    _bg = ui_bg();
    draw_screen();
    draw_status();
    draw_stats();
    draw_device();
    draw_battery();
    _fg = ui_fg();
    _bg = ui_bg();
}

static void render_home_dynamic(uint8_t dirty, uint8_t battery_dirty) {
    _fg = ui_fg();
    _bg = ui_bg();

    if (dirty & UI_DIRTY_STATE) {
        // The center draw includes the current clock and the bottom draw
        // includes the current countdown, so coalesce duplicate dirty bits.
        dirty &= (uint8_t)~(UI_DIRTY_CLOCK | UI_DIRTY_COUNTDOWN);
        ui_fill_bg(0, HOME_CENTER_Y, _width, HOME_CENTER_H);
        draw_home_center_state();
        draw_countdown_region();
        draw_connection_status_region();
    }
    if (dirty & UI_DIRTY_STATS) {
        // Only the numeric values change; labels and separators stay untouched.
        ui_fill_bg(0, 46, _width, 28);
        draw_stat_values();
    }
    if (dirty & UI_DIRTY_CLOCK) {
        // Glyph cells are replaced directly: no central white flash at 1 Hz.
        draw_session_clock();
    }
    if (dirty & UI_DIRTY_COUNTDOWN) {
        draw_countdown_region();
    }
    if (battery_dirty) draw_battery_reading(ui_battery_mv);
    _fg = ui_fg();
    _bg = ui_bg();
}

// app_main makes the first calculate_battery() call before UI/control tasks
// start, so successful initialization is published before concurrent readers.
// Later GET_BATTERY calls can arrive from btc_task: IDF serializes ADC reads,
// status stores are single-byte, and the level hysteresis has its own lock.
// An initialization failure keeps the explicit logged fallback until reboot.
static bool battery_chg_stat_initialized = false;
static bool battery_chg_stat_available = false;

static void battery_charging_status_init(void)
{
    if (battery_chg_stat_initialized) return;
    battery_chg_stat_initialized = true;
#if BATTERY_CHG_STAT_GPIO >= 0
    // ETA6098 STAT is open-drain: low while charging, high-impedance at EOC.
    // The Waveshare schematic routes it directly to GPIO3, so use the internal
    // pull-up exactly as the official Waveshare BSP does.
    gpio_config_t io_conf = {
        .pin_bit_mask = 1ULL << BATTERY_CHG_STAT_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t err = gpio_config(&io_conf);
    battery_chg_stat_available = (err == ESP_OK);
    if (err != ESP_OK) {
        ESP_LOGE("BATTERY", "CHG_STAT GPIO%d init failed: %s; using voltage fallback",
                 BATTERY_CHG_STAT_GPIO, esp_err_to_name(err));
    }
#endif
}

static uint8_t battery_percent_from_mv(uint32_t mv)
{
    // Same stepped curve as the official Waveshare BSP, plus an explicit empty
    // guard at/below 3.00 V. This avoids reporting an optimistic 50% at 3.50 V.
    if (mv <= BATTERY_EMPTY_MV) return 0;
    if (mv < BATTERY_LEVEL_20_MV) return 1;
    if (mv < BATTERY_LEVEL_40_MV) return 20;
    if (mv < BATTERY_LEVEL_60_MV) return 40;
    if (mv < BATTERY_LEVEL_80_MV) return 60;
    if (mv < BATTERY_FULL_MV) return 80;
    return 100;
}

// The vendor BSP reevaluates its level only after a 100 mV change from the
// last accepted sample. Keep the same hysteresis so a pack resting on a step
// boundary cannot flap the screen, gauge, and BLE value every five seconds.
// The short critical section also serializes UI and GET_BATTERY callers.
static portMUX_TYPE battery_level_mux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t battery_level_reference_mv = 0;
static uint8_t battery_level_value = 0;
static bool battery_level_valid = false;

static uint8_t battery_percent_update(uint32_t mv)
{
    portENTER_CRITICAL(&battery_level_mux);
    uint32_t delta = mv > battery_level_reference_mv
                         ? mv - battery_level_reference_mv
                         : battery_level_reference_mv - mv;
    if (!battery_level_valid || delta >= BATTERY_LEVEL_UPDATE_MV) {
        battery_level_reference_mv = mv;
        battery_level_value = battery_percent_from_mv(mv);
        battery_level_valid = true;
    }
    uint8_t result = battery_level_value;
    portEXIT_CRITICAL(&battery_level_mux);
    return result;
}

static uint8_t battery_charging_from_stat(int stat_level, bool stat_available, uint32_t mv)
{
    if (stat_available) return stat_level == 0 ? 1 : 0;
    return mv >= BATTERY_LEGACY_CHG_MV ? 1 : 0;
}

static uint8_t battery_power_present_from_stat(uint8_t stat_active, uint32_t mv)
{
    return stat_active || (mv >= BATTERY_LEGACY_CHG_MV);
}

static adc_oneshot_unit_handle_t adc1_handle = NULL;

uint32_t calculate_battery() {
    // Battery voltage in millivolts, measured on BATTERY_ADC_CHANNEL through
    // the board's resistor divider (BATTERY_DIVIDER_COEF, x3 on the Waveshare).
    battery_charging_status_init();
    uint32_t adc_reading = 0;
    uint8_t NO_OF_SAMPLES = 64;
    int raw = 0;
    static adc_cali_handle_t cali_handle = NULL;

    if (adc1_handle == NULL) {
        adc_oneshot_unit_init_cfg_t init_config = {
            .unit_id = ADC_UNIT_1,
            .ulp_mode = ADC_ULP_MODE_DISABLE,
        };
        ESP_ERROR_CHECK(adc_oneshot_new_unit(&init_config, &adc1_handle));
        adc_oneshot_chan_cfg_t chan_config = {
            .atten = ADC_ATTEN_DB_12,
            .bitwidth = ADC_BITWIDTH_12,
        };
        ESP_ERROR_CHECK(adc_oneshot_config_channel(adc1_handle, BATTERY_ADC_CHANNEL, &chan_config));
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
        adc_cali_curve_fitting_config_t cali_config = {
            .unit_id = ADC_UNIT_1,
            .chan = BATTERY_ADC_CHANNEL,
            .atten = ADC_ATTEN_DB_12,
            .bitwidth = ADC_BITWIDTH_12,
        };
        if (adc_cali_create_scheme_curve_fitting(&cali_config, &cali_handle) != ESP_OK) {
            cali_handle = NULL;
        }
#endif
    }

    for (int i = 0; i < NO_OF_SAMPLES; i++) {
        if (adc_oneshot_read(adc1_handle, BATTERY_ADC_CHANNEL, &raw) == ESP_OK) {
            adc_reading += raw;
        }
    }
    adc_reading /= NO_OF_SAMPLES;

    // pin voltage in mV (calibrated when possible, ~3.1V full scale at 12dB otherwise)
    int pin_mv = 0;
    if (cali_handle) {
        if (adc_cali_raw_to_voltage(cali_handle, adc_reading, &pin_mv) != ESP_OK) {
            pin_mv = (adc_reading * 3100) / 4095;
        }
    } else {
        pin_mv = (adc_reading * 3100) / 4095;
    }

    // real battery voltage through the divider
    uint32_t vbat_mv = (uint32_t)pin_mv * BATTERY_DIVIDER_COEF;
    int chg_stat_level = battery_chg_stat_available
                             ? gpio_get_level(BATTERY_CHG_STAT_GPIO) : -1;
    charge_stat_active = battery_charging_from_stat(chg_stat_level, battery_chg_stat_available, vbat_mv);
    charging = battery_power_present_from_stat(charge_stat_active, vbat_mv);
    battery_char_value[0] = battery_percent_update(vbat_mv);

    // Log the first sample, real charge-state transitions, and the first time
    // full scale is reached. Do not spam one line per ADC/percent fluctuation.
    static bool bat_logged = false;
    static int bat_last_charging = -1;
    static int bat_last_power = -1;
    static bool bat_full_logged = false;
    // Re-arm full-scale logging only after a substantial drop below the 80%
    // step, not on every 100% <-> 80% boundary crossing.
    if (battery_char_value[0] < 80) bat_full_logged = false;
    bool full_transition = battery_char_value[0] == 100 && !bat_full_logged;
    if (!bat_logged || charge_stat_active != bat_last_charging ||
        charging != bat_last_power || full_transition) {
        ESP_LOGI("BATTERY", "raw=%lu pin=%dmV vbat=%lumV percent=%u chg=%u power=%u chg_stat=%d source=%s",
                 (unsigned long)adc_reading, pin_mv, (unsigned long)vbat_mv,
                 (unsigned)battery_char_value[0], (unsigned)charge_stat_active,
                 (unsigned)charging, chg_stat_level,
                 battery_chg_stat_available ? "CHG_STAT" : "voltage-fallback");
        bat_logged = true;
        bat_last_charging = charge_stat_active;
        bat_last_power = charging;
        if (battery_char_value[0] == 100) bat_full_logged = true;
    }

    return vbat_mv;
}

static int battery_gauge_part(uint8_t percent)
{
    // Keep the bar consistent with the same hysteresis-filtered BLE percentage.
    return (int)((percent * (UI_BATTERY_GAUGE_W - 4)) / 100u);
}

static uint16_t battery_view_signature(uint32_t mv)
{
    // Percent uses 7 bits, CHG/LOW one bit each, and the 0..20 gauge fill 5.
    // Raw ADC millivolt noise alone therefore cannot dirty the battery region.
    uint16_t signature = (uint16_t)(battery_char_value[0] & 0x7F);
    if (charge_stat_active) signature |= (1u << 7);
    if (!charge_stat_active && mv > 2500 && mv < BATTERY_WARN_MV) signature |= (1u << 8);
    signature |= (uint16_t)(battery_gauge_part(battery_char_value[0]) & 0x1F) << 9;
    return signature;
}

static void draw_battery_reading(uint32_t mv) {
    // The whole battery cluster sits on the footer bar: labels and gauge use
    // the on-bar foreground, and the clear is bar-aware (no white flash).
    color_t col = ui_bar_fg();
    ui_fill_bg(_width - HOME_BATTERY_W, _height - 30, HOME_BATTERY_W, 30);
    TFT_drawFastHLine(_width - HOME_BATTERY_W, _height - 30, HOME_BATTERY_W, ui_separator(_height - 30));
    int x = _width - 30;
    int y = _height - 13;
    int width = UI_BATTERY_GAUGE_W;
    int height = 12;
    int label_x = _width - 68;

    TFT_setFont(DETAIL_FONT, NULL);
    _bg = ui_zone_bg(_height - 28);
    if (charge_stat_active) {
        _fg = col;
        TFT_print("CHG", label_x, _height - 28);
    } else if (mv > 2500 && mv < BATTERY_WARN_MV) {
        char low[8];
        _fg = ui_chrome() ? ui_on_accent() : colors[2]; // contrasting on-bar warning
        snprintf(low, sizeof(low), "%s", ui_tr("LOW", "BAS"));
        TFT_print(low, label_x, _height - 28);
    }
    char percent[8];
    snprintf(percent, sizeof(percent), "%u%%", battery_char_value[0]);
    _fg = col;
    TFT_print(percent, label_x, _height - 16);

    int part = battery_gauge_part(battery_char_value[0]);
    int top = y - height / 2;

    TFT_drawRect(x, top, width, height, col);
    TFT_fillRect(x + width, y - height / 4, width / 8, height / 2, col);
    TFT_fillRect(x + 2, top + 2, part, height - 4, col);
    TFT_fillRect(x + 2 + part, top + 2, (width - 4) - part, height - 4, ui_zone_bg(y));

    if (charge_stat_active) {
        color_t bolt = (part > (width - 4) / 2) ? ui_zone_bg(y) : col;
        int cx = x + 2 + (width - 4) / 2;
        int mid = y;
        int bot = y + height / 2 - 2;
        TFT_fillTriangle(cx - 4, top + 3, cx + 2, top + 3, cx - 1, mid + 1, bolt);
        TFT_fillTriangle(cx - 1, mid - 1, cx + 4, mid - 1, cx + 1, bot, bolt);
    }
    _fg = col;
    _bg = ui_zone_bg(y);
    battery_drawn_signature = battery_view_signature(mv);
}

void draw_battery() {
    // Full layers take one fresh sample. Periodic regional draws reuse the
    // sample from ui_second_tick() instead of running the 64-sample ADC twice.
    ui_battery_mv = calculate_battery();
    draw_battery_reading(ui_battery_mv);
}

void draw_battery_critical(void) {
    draw_theme_chrome(0, -1); // plain themed background, no bars
    _bg = ui_bg();
    _fg = ui_chrome() ? ui_fg() : colors[2];
    TFT_setFont(MAIN_FONT, NULL);
    ui_text_center(ui_tr("BATT LOW", "BATT BASSE"), 88, _width - 16);
    TFT_setFont(DETAIL_FONT, NULL);
    if (ui_chrome()) _fg = ui_fg(); // Classic keeps colors[2] on both lines
    ui_text_center(ui_tr("Powering off", "Arret en cours"), 128, _width - 16);
}

// =============================================================================
//                                MAIN
// =============================================================================

void app_main() {
    ui_restore_lock_state();
#if CONFIG_EXAMPLE_DISPLAY_TYPE == 4
    // Battery power latch (BAT_EN on GPIO2): the PWR button only powers the
    // board momentarily through P-FET Q2; holding GPIO2 HIGH keeps VSYS on so
    // the device keeps running from the LiPo when USB is unplugged.
    // gpio_hold_en keeps the latch alive during deep sleep.
    gpio_reset_pin(POWER_LATCH_GPIO);
    gpio_set_direction(POWER_LATCH_GPIO, GPIO_MODE_OUTPUT);
    gpio_set_level(POWER_LATCH_GPIO, 1);
    gpio_hold_en(POWER_LATCH_GPIO);
#endif
	uint32_t vbat_boot = calculate_battery();
	if (!charging && vbat_boot > 2500 && vbat_boot < BATTERY_WARN_MV) {
		ESP_LOGW("BATTERY", "low battery at boot: %lu mV", (unsigned long) vbat_boot);
	}

    // NVS
    nvs_init();
    ui_migrate_defaults_once(); // one-time 3->1 factory-default migration
    nvs_read();
	
	// Set device
	if (device < 0 || device >= PGP_SLOT_COUNT) device = 0; // sanitize persisted slot
	pgp_load_slot((uint8_t)device);

	// Empty-slot safety: scan every PGP slot once, then never boot into a slot
	// without key material. Fall back to the first configured slot when the
	// persisted one is empty; with no configured slot at all, keep the UI up
	// but leave BLE advertising off (an empty MAC is never advertised).
	pgp_slots_scan();
	if (!pgp_slot_configured((uint8_t)device)) {
		int first = -1;
		for (int s = 0; s < PGP_SLOT_COUNT; s++) {
			if (pgp_slot_configured((uint8_t)s)) { first = s; break; }
		}
		if (first >= 0) {
			ESP_LOGW(GATTS_TABLE_TAG, "profile P%d has no keys; falling back to P%d", device, first);
			device = (int8_t)first;
			pgp_load_slot((uint8_t)device);
			nvs_write(); // persist the fallback so every boot is stable
		} else {
			ESP_LOGW(GATTS_TABLE_TAG, "no configured PGP profile slot; advertising stays off");
		}
	}
	pgp_keys_valid = pgp_slot_configured((uint8_t)device);
	// No key material or MAC bytes are logged - only the slot state and model.
	ESP_LOGI(GATTS_TABLE_TAG, "profile P%d (%s) keys %s", device,
		 pgp_model_short_name(pgp_slot_model((uint8_t)device)),
		 pgp_keys_valid ? "loaded" : "MISSING (advertising off)");

    // Draw
    init_display();

    // Touch panel (CST816, Touch-LCD-1.54). Probed on I2C: when the board has
    // no touch controller (plain LCD-1.54) this simply logs and the physical
    // buttons keep working alone.
    touch_available = touch_init() ? 1 : 0;
    if (!touch_available && screen_locked) {
        // Fail safe: never leave a buttons-only board trapped on a touch lock.
        ESP_LOGW("UI", "touch unavailable after wake; clearing retained lock");
        ui_store_lock_state(0);
    }
#if PIN_NUM_BCKL > 0 && BACKLIGHT_USE_PWM
    backlight_init(); // LEDC PWM on the backlight pin, applies backlight_level from NVS
#endif
    ESP_LOGI("DISPLAY", "Trying to draw something..");
    if (screen_locked) draw_lock_screen();
    else {
        draw_theme_chrome(26, 210); // boot splash uses the Home chrome
        draw_status();
    }
    ESP_LOGI("DISPLAY", "Done");

    // Input tasks post events here; main_task is the only UI state owner.
    ui_event_queue = xQueueCreate(32, sizeof(ui_event_t));

    ESP_LOGI("GPIO", "Initialising button..");
    // Static state is reinitialized after deep sleep. Arm the release gate
    // before touch_task starts so a finger already held across boot/wake can
    // neither open the UI nor start the retained-lock unlock hold. A real
    // release followed by a fresh press is always required first.
    touch_prev_down = 1;
    touch_down_state = 0;
    touch_wait_release = 1;
    configure_gpio();
    ESP_LOGI("GPIO", "Done");
	
	// Check for device switch.
	// On battery the board is powered on BY pressing PWR, so a short press at boot
	// must NOT switch profile (that would load an empty slot and make BLE
	// undiscoverable). Only a long hold (>= 2.5 s) switches to the next
	// non-empty profile.
#if GPIO_INPUT_IO_1 >= 0
	if (gpio_get_level(GPIO_INPUT_IO_1) == 0) {
		int64_t t0 = esp_timer_get_time();
		while (esp_timer_get_time() - t0 < 2500000 && gpio_get_level(GPIO_INPUT_IO_1) == 0) {
			vTaskDelay(pdMS_TO_TICKS(50));
		}
		if (gpio_get_level(GPIO_INPUT_IO_1) == 0) {
			int8_t orig = device;
			for (int i = 1; i <= PGP_SLOT_COUNT; i++) {
				int8_t cand = (int8_t)((orig + i) % PGP_SLOT_COUNT);
				if (cand < 0) cand += PGP_SLOT_COUNT;
				if (pgp_slot_configured((uint8_t)cand)) { device = cand; break; } // skip empty slots
			}
			pgp_load_slot((uint8_t)device); // load the selected slot (orig when none configured)
			pgp_keys_valid = pgp_slot_configured((uint8_t)device);
			nvs_write();
			ESP_LOGI("GPIO", "PWR held >= 2.5s at boot: profile %d -> %d", orig, device);
		} else {
			ESP_LOGI("GPIO", "PWR pressed at boot (power-on): keeping profile %d", device);
		}
	}
	if (!screen_locked) draw_device();
#endif
	
    /* nvs_init()/nvs_read() already ran once above. A second nvs_flash_init()
     * here could needlessly retry/erase the just-read UI settings. Start the
     * deferred writer only after the boot-time synchronous profile writes. */
    esp_err_t ret;
    nvs_worker_start();
    // esp_restart() invokes shutdown handlers before suspending the scheduler.
    // This covers companion/control-originated restarts without editing their
    // module; deep sleep does not call them and keeps its explicit flush above.
    ret = esp_register_shutdown_handler(nvs_write);
    if (ret != ESP_OK) {
        ESP_LOGW("NVS", "could not register restart flush handler: %s", esp_err_to_name(ret));
    }

    /* Phase-B boot wiring: exactly once, after NVS is ready and before the
     * controller/Bluedroid can deliver any BLE event. */
    profiles_init();
    known_devices_init();
    for (int i = 0; i < PGP_MAX_SLOTS; i++) {
        pgp_handshake_slots[i].conn_id = PGP_CONN_ID_EMPTY;
        pgp_handshake_slots[i].gatts_if = ESP_GATT_IF_NONE;
    }

    /* Configure parameters of an UART driver,
     * communication pins and install the driver */
    uart_config_t uart_config = {
        .baud_rate = 115200,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE
    };

    uart_param_config(EX_UART_NUM, &uart_config);

    /* control_init() applied the persisted frozen log level (1..3) to all
     * tags; do not override it with the legacy fixed UART INFO level. */
    //Set UART pins (using UART0 default pins ie no changes.)
    uart_set_pin(EX_UART_NUM, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    //Install UART driver, and get the queue.
    uart_driver_install(EX_UART_NUM, BUF_SIZE * 2, BUF_SIZE * 2, 20, &uart0_queue, 0);

    button_queue = xQueueCreate(10, sizeof(pgp_button_request_t));

    //Create a task to handler UART event from ISR
    xTaskCreate(uart_event_task, "uart_event_task", 8192, NULL, 12, NULL);

    xTaskCreate(auto_button_task, "auto_button_task", 8192, NULL, 12, NULL);

    ESP_ERROR_CHECK(esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT));

    memcpy(bt_mac, MAC, 6);
    memcpy(mac, MAC, 6);

    mac[5] -= 2; //TODO: check what happens if last byte is 0 or 1

    // Never program a base MAC derived from an empty slot; advertising is
    // gated off in that case, so the controller simply keeps its default MAC.
    if (pgp_keys_valid) esp_base_mac_addr_set(mac);

    esp_bt_controller_config_t bt_cfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    ret = esp_bt_controller_init(&bt_cfg);
    if (ret) {
        ESP_LOGE(GATTS_TABLE_TAG, "%s enable controller failed: %s", __func__, esp_err_to_name(ret));
        return;
    }

    /* Never dump certificate/key material at boot. */
    ret = esp_bt_controller_enable(ESP_BT_MODE_BLE);
    if (ret) {
        ESP_LOGE(GATTS_TABLE_TAG, "%s enable controller failed: %s", __func__, esp_err_to_name(ret));
        return;
    }

    ret = esp_bluedroid_init();
    if (ret) {
        ESP_LOGE(GATTS_TABLE_TAG, "%s init bluetooth failed: %s", __func__, esp_err_to_name(ret));
        return;
    }

    ret = esp_bluedroid_enable();
    if (ret) {
        ESP_LOGE(GATTS_TABLE_TAG, "%s enable bluetooth failed: %s", __func__, esp_err_to_name(ret));
        return;
    }

    ret = esp_ble_gatts_register_callback(gatts_event_handler);
    if (ret) {
        ESP_LOGE(GATTS_TABLE_TAG, "gatts register error, error code = %x", ret);
        return;
    }

    ret = esp_ble_gap_register_callback(gap_event_handler);
    if (ret) {
        ESP_LOGE(GATTS_TABLE_TAG, "gap register error, error code = %x", ret);
        return;
    }

    /* Load persisted global settings before the PGP registration can complete
     * raw advertising configuration and request a start. */
    control_init();

    ret = esp_ble_gatts_app_register(ESP_APP_ID);
    if (ret) {
        ESP_LOGE(GATTS_TABLE_TAG, "gatts app register error, error code = %x", ret);
        return;
    }

    /* set the security iocap & auth_req & key size & init key response key parameters to the stack*/
    esp_ble_auth_req_t auth_req = ESP_LE_AUTH_BOND; //bonding with peer device after authentication
    esp_ble_io_cap_t iocap = ESP_IO_CAP_NONE; //set the IO capability to No output No input
    uint8_t key_size = 16; //the key size should be 7~16 bytes
    uint8_t init_key = ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK;
    uint8_t rsp_key = ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK;
    esp_ble_gap_set_security_param(ESP_BLE_SM_AUTHEN_REQ_MODE, &auth_req, sizeof (uint8_t));
    esp_ble_gap_set_security_param(ESP_BLE_SM_IOCAP_MODE, &iocap, sizeof (uint8_t));
    esp_ble_gap_set_security_param(ESP_BLE_SM_MAX_KEY_SIZE, &key_size, sizeof (uint8_t));
    /* If your BLE device act as a Slave, the init_key means you hope which types of key of the master should distribut to you,
    and the response key means which key you can distribut to the Master;
    If your BLE device act as a master, the response key means you hope which types of key of the slave should distribut to you,
    and the init key means which key you can distribut to the slave. */
    esp_ble_gap_set_security_param(ESP_BLE_SM_SET_INIT_KEY, &init_key, sizeof (uint8_t));
    esp_ble_gap_set_security_param(ESP_BLE_SM_SET_RSP_KEY, &rsp_key, sizeof (uint8_t));


    esp_err_t local_mtu_ret = esp_ble_gatt_set_local_mtu(500);
    if (local_mtu_ret) {
        ESP_LOGE(GATTS_TABLE_TAG, "set local  MTU failed, error code = %x", local_mtu_ret);
    }
    
    display_state = 1;
    ui_set_refresh();
    ui_screen_dirty = 1;
    if (xHandleMainTask == NULL) {
        xTaskCreate(main_task, "main_task", 10240, NULL, 12, &xHandleMainTask);
    }
}