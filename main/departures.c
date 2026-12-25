
/* Departure board: the next departures per line and direction from the
 * location's stops (entur_client), under a large clock; in two columns when
 * one won't hold them all. Lines the user put under headings of their own
 * ("Til jobb") come first, under those; the rest under their stop's name. Painted from one
 * draw handler like the radar, which keeps the row count free of widgets.
 * Polled every 30 s, and repainted between polls so the "N min" countdowns
 * stay current. */

#include "esp_attr.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_heap_caps.h"

#include "app.h"
#include "diag.h"
#include "departures.h"
#include "draw.h"
#include "entur_client.h"
#include "waveshare_rgb_lcd_port.h"
#include "nb_text.h"
#include "theme.h"

#define DEP_POLL_MS         30000
#define DEP_RETRY_MS        15000
#define DEP_JUST_MS         14000   /* just fetched: not asked again yet */
#define DEP_REDRAW_S        15
#define DEP_BODY_Y          64
#define DEP_X               12
#define DEP_BADGE_W         64
#define DEP_TIME_W          112
#define DEP_COL_GAP         24  /* between two columns of rows */
#define DEP_GONE_S          30  /* a departure this long past is no longer shown */
#define DEP_NOTICE_COLOUR   0xD35400 /* disruption notices */
#define DEP_SHARED_MAX      3        /* notices listed once at the bottom */

/* Departure board (built only if some location has one): the location's
 * name, a large 24-hour clock, and the rows painted by dep_draw_cb from
 * s_dep_data. s_dep_sel is the parsed selection of the location on show. */
static lv_obj_t *s_dep_root;
static lv_obj_t *s_dep_title;
static big_clock_t s_dep_clock;
static lv_obj_t *s_dep_updated;
static lv_obj_t *s_dep_canvas;
static entur_departures_t *s_dep_data; /* PSRAM */
static entur_selection_t *s_dep_sel;   /* PSRAM */
static bool s_dep_valid;
#define DEP_CACHE_MAX_MS    (5 * 60 * 1000)
static entur_departures_t *s_dep_cache[APP_CONFIG_MAX_LOCATIONS];
static fetch_stamp_t s_dep_at[APP_CONFIG_MAX_LOCATIONS];
static entur_departures_t *s_dep_scratch; /* PSRAM; each fetch lands here first */

static lv_color_t dep_text_color(void)
{
    return theme_color(0xDDE6EE, 0x1B2631);
}

static lv_color_t dep_dim_color(void)
{
    return theme_color(0x8AA0B4, 0x5D6D7E);
}

/* Badge colour for lines without one of their own (Ruter's mode colours). */
static uint32_t dep_mode_colour(const char *mode)
{
    if (strcmp(mode, "bus") == 0 || strcmp(mode, "coach") == 0) return 0xE60000;
    if (strcmp(mode, "tram") == 0) return 0x0B91EF;
    if (strcmp(mode, "metro") == 0) return 0xEC700C;
    if (strcmp(mode, "rail") == 0) return 0x003087;
    if (strcmp(mode, "water") == 0) return 0x682C88;
    return 0x607D8B;
}

/* One departure in the time column `w` wide ending at x_right ("N m" for
 * minutes if `short_min`): red "Innstilt" if cancelled, orange if a bus
 * goes in place of the train (as the row's "Buss for tog" notice), dimmed
 * if it's only the timetable (no realtime data). */
static void dep_draw_call(lv_layer_t *layer, const entur_call_t *c, int x_right, int w, int y, time_t now,
                          bool short_min)
{
    char buf[16];
    lv_color_t color = dep_text_color();
    if (c->cancelled) {
        /* "Innst." where "Innstilt" won't fit (in two columns). */
        snprintf(buf, sizeof(buf), "%s", draw_text_w("Innstilt") <= w ? "Innstilt" : "Innst.");
        color = lv_palette_main(LV_PALETTE_RED);
    } else {
        nb_departure(buf, sizeof(buf), c->expected, now, short_min);
        if (c->replacement_bus) {
            color = lv_color_hex(DEP_NOTICE_COLOUR);
        } else if (!c->realtime) {
            color = dep_dim_color();
        }
    }
    draw_text(layer, buf, x_right - w, y, w, LV_TEXT_ALIGN_RIGHT, color);
}

/* Whether call `c` is still to come (or only just gone) at `now`, or
 * `start_h` hours after it for a stop shown from then on - the data can be
 * up to a poll old, or much older while fetches fail. */
static bool dep_call_upcoming(const entur_call_t *c, time_t now, int start_h)
{
    const int64_t t = c->cancelled ? c->aimed : c->expected;
    return t >= (int64_t)now + start_h * 3600 - DEP_GONE_S;
}

/* Where `notice` is in shared[0..n), or -1. */
static int dep_shared_index(const char *const *shared, int n, const char *notice)
{
    for (int k = 0; notice[0] && k < n; k++) {
        if (strcmp(shared[k], notice) == 0) {
            return k;
        }
    }
    return -1;
}

/* Notice number k + 1 in an orange dot `d` px across at x, y. */
static void dep_note_mark(lv_layer_t *layer, int x, int y, int d, int k)
{
    draw_dot(layer, x + d / 2, y + d / 2, d / 2, lv_color_hex(DEP_NOTICE_COLOUR));
    const char num[2] = { (char)('1' + k % 9), '\0' };
    const int lh = lv_font_get_line_height(g_font_body);
    draw_text(layer, num, x, y + (d - lh) / 2, d, LV_TEXT_ALIGN_CENTER, lv_color_white());
}

/* How the stops and rows are laid out: in `cols` columns of rows `row_h`
 * high, filled top to bottom, the left column first, ending above
 * `bottom`. A notice in shared[0..n_shared) is listed once at the bottom
 * instead of under each row. */
typedef struct {
    int cols;
    int row_h;
    int bottom;
    const char *const *shared;
    int n_shared;
} dep_layout_t;

/* The width of a time column: room for "Innstilt" and "88 min" on one
 * column; on two, measured to fit "88 m", "88:88" and "Innst." (see
 * dep_draw_call). */
static int dep_time_w(int cols)
{
    if (cols == 1) {
        return DEP_TIME_W;
    }
    static const char *const widest[] = { "88 m", "88:88", "N\xC3\xA5", "Innst." };
    int w = 0;
    for (size_t k = 0; k < sizeof(widest) / sizeof(widest[0]); k++) {
        const int tw = draw_text_w(widest[k]);
        w = tw > w ? tw : w;
    }
    return w + 8;
}

/* One row of group `grp` at x0, y in a column `col_w` wide: the line's
 * badge, the destination (cut short to fit), and the next one or two of
 * calls[0..n_calls). from_h > 0: the row alone under its heading is shown
 * from that many hours ahead, and says so. */
static void dep_draw_row(lv_layer_t *layer, const dep_layout_t *lay, const entur_group_t *grp,
                         const entur_call_t *const *calls, int n_calls, int from_h, int x0, int col_w, int y,
                         time_t now)
{
    const int lh = lv_font_get_line_height(g_font_body);
    const int row_h = lay->row_h;
    const int tw = dep_time_w(lay->cols);
    const int x_t2 = x0 + col_w;
    const int x_dest = x0 + DEP_BADGE_W + 14;
    const bool narrow = lay->cols > 1;
    const int x_t1 = x_t2 - tw - (narrow ? 8 : 12);
    const lv_color_t c_txt = dep_text_color();

    /* The line number on the line's own colour, as on the web page. */
    lv_area_t badge = { x0, y + 2, x0 + DEP_BADGE_W - 1, y + row_h - 3 };
    if (draw_area_visible(layer, &badge)) {
        lv_draw_rect_dsc_t d;
        lv_draw_rect_dsc_init(&d);
        d.radius = 6;
        d.bg_opa = LV_OPA_COVER;
        d.bg_color = lv_color_hex(grp->has_colour ? grp->colour : dep_mode_colour(grp->mode));
        lv_draw_rect(layer, &d, &badge);
    }
    draw_text(layer, grp->code, x0, y + (row_h - lh) / 2, DEP_BADGE_W, LV_TEXT_ALIGN_CENTER,
              lv_color_hex(grp->has_colour ? grp->text_colour : 0xFFFFFF));

    /* The quay only for trains, as "(Spor 2)"; a bus stop's letter
     * ("Fornebu (F)") is left out. */
    char dest[sizeof(grp->dest) + sizeof(grp->quay) + 40];
    int n = 0;
    if (from_h > 0 && now > PLAUSIBLE_EPOCH_S) {
        const time_t from = now + from_h * 3600;
        struct tm lt;
        localtime_r(&from, &lt);
        n = (int)strftime(dest, sizeof(dest), "Fra %H:%M: ", &lt);
    }
    if (grp->quay[0] && strcmp(grp->mode, "rail") == 0) {
        snprintf(dest + n, sizeof(dest) - n, "%s (Spor %s)", grp->dest, grp->quay);
    } else {
        snprintf(dest + n, sizeof(dest) - n, "%s", grp->dest);
    }
    const int shared_i = dep_shared_index(lay->shared, lay->n_shared, grp->notice);
    const int dest_w = x_t1 - tw - x_dest - 8;
    if (shared_i >= 0) {
        /* Room for the notice's number after the destination. */
        const int dot = lh - 4;
        const int text_w = draw_text_w(dest);
        const int fit_w = dest_w - dot - 6;
        draw_text_fit(layer, dest, x_dest, y + (row_h - lh) / 2, fit_w, c_txt);
        dep_note_mark(layer, x_dest + (text_w < fit_w ? text_w : fit_w) + 6, y + (row_h - dot) / 2, dot, shared_i);
    } else {
        draw_text_fit(layer, dest, x_dest, y + (row_h - lh) / 2, dest_w, c_txt);
    }

    dep_draw_call(layer, calls[0], x_t1, tw, y + (row_h - lh) / 2, now, narrow);
    if (n_calls > 1) {
        dep_draw_call(layer, calls[1], x_t2, tw, y + (row_h - lh) / 2, now, narrow);
    }
    if (grp->notice[0] && shared_i < 0) {
        draw_text_fit(layer, grp->notice, x_dest, y + row_h - 6, x_t2 - x_dest, lv_color_hex(DEP_NOTICE_COLOUR));
    }
}

/* A block of rows under one heading: the user's own (section > 0), or a
 * stop's name for its lines under none. */
typedef struct {
    uint8_t section;
    uint8_t stop;
    uint8_t start_h; /* departures from this many hours ahead; 0 = from now */
    const char *name;
} dep_block_t;

static bool dep_in_block(const entur_group_t *grp, const dep_block_t *b)
{
    return b->section ? grp->section == b->section : (grp->section == 0 && grp->stop == b->stop);
}

/* Block `b`'s heading at x, y: its name, after "Fra kl. 17:35:" if it is
 * shown from later on. */
static void dep_draw_heading(lv_layer_t *layer, const dep_block_t *b, int x, int y, int w, time_t now)
{
    char text[ENTUR_SECTION_MAX + 24];
    if (b->start_h > 0 && now > PLAUSIBLE_EPOCH_S) {
        const time_t from = now + b->start_h * 3600;
        struct tm lt;
        localtime_r(&from, &lt);
        snprintf(text, sizeof(text), "Fra kl. %02d:%02d: %s", lt.tm_hour, lt.tm_min, b->name);
    } else {
        snprintf(text, sizeof(text), "%s", b->name);
    }
    draw_text_fit(layer, text, x, y, w, dep_dim_color());
}

/* Lay out the stops and rows as `lay` says and, given a layer, draw them.
 * Returns how many rows with something still to come didn't fit. */
static int dep_layout(lv_layer_t *layer, const dep_layout_t *lay, time_t now)
{
    const int lh = lv_font_get_line_height(g_font_body);
    const int row_h = lay->row_h;
    const int col_w = (BOARD_LCD_H_RES - 2 * DEP_X - (lay->cols - 1) * DEP_COL_GAP) / lay->cols;
    dep_block_t blocks[ENTUR_MAX_SECTIONS + ENTUR_MAX_STOPS];
    int n_blocks = 0;
    bool own = false, later = false;
    for (int k = 0; k < s_dep_data->section_count; k++) {
        if (s_dep_data->section[k][0]) {
            blocks[n_blocks++] = (dep_block_t){ .section = (uint8_t)(k + 1), .start_h = s_dep_data->section_start_h[k],
                                                .name = s_dep_data->section[k] };
            own = true;
        }
    }
    for (int si = 0; si < s_dep_data->stop_count; si++) {
        if (s_dep_data->stop_rest[si]) {
            blocks[n_blocks++] = (dep_block_t){ .stop = (uint8_t)si, .start_h = s_dep_data->stop_start_h[si],
                                                .name = s_dep_data->stop_name[si] };
            later |= s_dep_data->stop_start_h[si] > 0;
        }
    }
    /* Headings only to tell several apart - or the user's own, always, and
     * one that says from when. */
    const int head_h = (n_blocks > 1 || own || later) ? lh + 6 : 0;
    int col = 0, x0 = DEP_X, y = DEP_BODY_Y, col0_end = 0, left = 0;
    bool full = false;

    for (int bi = 0; bi < n_blocks; bi++) {
        const dep_block_t *blk = &blocks[bi];
        /* The heading goes with at least one row, into the next column if
         * need be. */
        if (!full && y + head_h + row_h > lay->bottom) {
            if (col + 1 < lay->cols) {
                col0_end = y;
                col++;
                x0 += col_w + DEP_COL_GAP;
                y = DEP_BODY_Y;
            } else {
                full = true;
            }
        }
        if (!full && head_h > 0) {
            if (layer != NULL) {
                dep_draw_heading(layer, blk, x0, y + 4, col_w - DEP_TIME_W, now);
            }
            y += head_h;
        }
        bool any = false, waiting = false; /* waiting: for the clock, to know from when */
        for (int g = 0; g < s_dep_data->group_count; g++) {
            const entur_group_t *grp = &s_dep_data->groups[g];
            if (!dep_in_block(grp, blk)) {
                continue;
            }
            /* Only the departures still to come; a row whose departures have all gone
             * is left out until the next poll brings the next ones. */
            const int start_h = s_dep_data->stop_start_h[grp->stop];
            if (start_h > 0 && s_dep_data->no_clock) {
                waiting = true;
                continue;
            }
            const entur_call_t *calls[ENTUR_PER_GROUP];
            int n_calls = 0;
            for (int c = 0; c < grp->call_count; c++) {
                if (now <= PLAUSIBLE_EPOCH_S || dep_call_upcoming(&grp->calls[c], now, start_h)) {
                    calls[n_calls++] = &grp->calls[c];
                }
            }
            if (n_calls == 0) {
                continue;
            }
            any = true;
            /* A row with a disruption notice gets a line under it for it. */
            const bool own_notice =
                grp->notice[0] && dep_shared_index(lay->shared, lay->n_shared, grp->notice) < 0;
            const int this_h = row_h + (own_notice ? lh : 0);
            if (!full && y + this_h > lay->bottom) {
                if (col + 1 < lay->cols) {
                    /* On in the next column, under the heading again. */
                    col0_end = y;
                    col++;
                    x0 += col_w + DEP_COL_GAP;
                    y = DEP_BODY_Y;
                    if (head_h > 0 && layer != NULL) {
                        dep_draw_heading(layer, blk, x0, y + 4, col_w - DEP_TIME_W, now);
                    }
                    y += head_h;
                }
                full = y + this_h > lay->bottom;
            }
            if (full) {
                left++;
                continue;
            }
            if (layer != NULL) {
                dep_draw_row(layer, lay, grp, calls, n_calls, start_h != blk->start_h ? start_h : 0, x0, col_w, y, now);
            }
            y += this_h;
        }
        if (!any && !full && y + row_h <= lay->bottom) {
            if (layer != NULL) {
                const char *none = waiting            ? "Venter p\xC3\xA5 at klokken stilles."
                                   : blk->start_h > 0 ? "Ingen avganger det neste d\xC3\xB8gnet."
                                                      : "Ingen avganger de neste 24 timene.";
                draw_text(layer, none, x0 + DEP_BADGE_W + 14, y + (row_h - lh) / 2, col_w - DEP_BADGE_W - 14,
                          LV_TEXT_ALIGN_LEFT, dep_dim_color());
            }
            y += row_h;
        }
        y += 6;
    }
    /* A thin line between the columns. */
    if (layer != NULL && col > 0) {
        const int x = DEP_X + col_w + DEP_COL_GAP / 2;
        draw_line(layer, x, DEP_BODY_Y + 4, x, (col0_end > y ? col0_end : y) - 10, 1, dep_dim_color());
    }
    return left;
}

static void dep_draw_cb(lv_event_t *e)
{
    if (!s_dep_valid) {
        return;
    }
    lv_layer_t *layer = lv_event_get_layer(e);
    const int lh = lv_font_get_line_height(g_font_body);
    const int bottom = BOARD_LCD_V_RES - lh - 8; /* leaves the footnote clear */
    const int x_t2 = BOARD_LCD_H_RES - DEP_X;
    const int x_t1 = x_t2 - DEP_TIME_W - 12;
    const time_t now = time(NULL);

    /* A notice on several rows is listed once at the bottom, and those rows
     * get its number in an orange dot instead; one on a single row stays
     * under that row. */
    const char *shared[DEP_SHARED_MAX];
    int n_shared = 0;
    for (int g = 0; g < s_dep_data->group_count; g++) {
        const char *nt = s_dep_data->groups[g].notice;
        if (nt[0] == '\0' || n_shared == DEP_SHARED_MAX || dep_shared_index(shared, n_shared, nt) >= 0) {
            continue;
        }
        for (int h = g + 1; h < s_dep_data->group_count; h++) {
            if (strcmp(s_dep_data->groups[h].notice, nt) == 0) {
                shared[n_shared++] = nt;
                break;
            }
        }
    }

    /* The first of these that fits every row: the shared notices on up to
     * two lines each, then on one; then the rows closer together; then two
     * columns, likewise. Departures come before the notices' full text. */
    static const struct {
        uint8_t cols, compact, note_lines;
    } TRY[] = { { 1, 0, 2 }, { 1, 0, 1 }, { 1, 1, 1 }, { 2, 0, 2 }, { 2, 0, 1 }, { 2, 1, 1 } };
    const int note_x = DEP_X + (lh - 4) + 8, note_w = x_t2 - note_x;
    int note_lines[DEP_SHARED_MAX], notes_h = 0;
    dep_layout_t lay = { .shared = shared, .n_shared = n_shared };
    for (size_t t = 0; t < sizeof(TRY) / sizeof(TRY[0]); t++) {
        notes_h = 0;
        for (int k = 0; k < n_shared; k++) {
            note_lines[k] = draw_text_lines(shared[k], note_w, TRY[t].note_lines);
            notes_h += note_lines[k] * lh + 2;
        }
        lay.cols = TRY[t].cols;
        lay.row_h = TRY[t].compact ? lh + 6 : lh + 12;
        lay.bottom = bottom - notes_h;
        if (dep_layout(NULL, &lay, now) == 0) {
            break;
        }
    }
    const int rows_left = dep_layout(layer, &lay, now);

    /* The shared notices, once each, above the bottom line. */
    int ny = lay.bottom + 4;
    for (int k = 0; k < n_shared; k++) {
        const int dot = lh - 4;
        dep_note_mark(layer, DEP_X, ny + (lh - dot) / 2, dot, k);
        draw_text_wrap(layer, shared[k], note_x, ny, note_w, note_lines[k], lv_color_hex(DEP_NOTICE_COLOUR));
        ny += note_lines[k] * lh + 2;
    }

    if (rows_left > 0) {
        char more[64];
        /* At ENTUR_MAX_GROUPS the fetch itself may have left some out. */
        snprintf(more, sizeof(more), "+ %s%d %s som ikke f\xC3\xA5r plass",
                 s_dep_data->group_count >= ENTUR_MAX_GROUPS ? "minst " : "", rows_left,
                 rows_left == 1 ? "linje" : "linjer");
        draw_text(layer, more, DEP_X, bottom + 4, x_t1 - DEP_X, LV_TEXT_ALIGN_LEFT, dep_dim_color());
    }
}

/* Every second while the board is on show: the clock, and every
 * DEP_REDRAW_S a repaint so "N min" counts down between polls. */
static void dep_clock_timer_cb(lv_timer_t *t)
{
    (void)t;
    static time_t last_redraw;
    if (lv_obj_has_flag(s_dep_root, LV_OBJ_FLAG_HIDDEN)) {
        return;
    }
    time_t now = time(NULL);
    big_clock_set(&s_dep_clock, now);
    if (now <= PLAUSIBLE_EPOCH_S) {
        return;
    }
    struct tm lt;
    localtime_r(&now, &lt);
    if (s_dep_valid && (now - last_redraw >= DEP_REDRAW_S || lt.tm_sec == 0)) {
        last_redraw = now;
        lv_obj_invalidate(s_dep_canvas);
    }
}

lv_obj_t *departures_build(lv_obj_t *screen)
{
    s_dep_data = heap_caps_calloc(1, sizeof(*s_dep_data), MALLOC_CAP_SPIRAM);
    s_dep_sel = heap_caps_calloc(1, sizeof(*s_dep_sel), MALLOC_CAP_SPIRAM);
    s_dep_scratch = heap_caps_malloc(sizeof(*s_dep_scratch), MALLOC_CAP_SPIRAM);
    assert(s_dep_data != NULL && s_dep_sel != NULL && s_dep_scratch != NULL);
    for (int i = 0; i < g_cfg->location_count; i++) {
        if (g_cfg->show[i] & APP_SHOW_DEPARTURES) {
            s_dep_cache[i] = heap_caps_malloc(sizeof(entur_departures_t), MALLOC_CAP_SPIRAM);
        }
    }
    lv_obj_t *root = s_dep_root = screen_root_create(screen);

    s_dep_canvas = lv_obj_create(root);
    lv_obj_remove_style_all(s_dep_canvas);
    lv_obj_set_pos(s_dep_canvas, 0, 0);
    lv_obj_set_size(s_dep_canvas, LV_PCT(100), LV_PCT(100));
    lv_obj_clear_flag(s_dep_canvas, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_dep_canvas, dep_draw_cb, LV_EVENT_DRAW_MAIN, NULL);

    s_dep_title = lv_label_create(root);
    lv_obj_set_style_text_font(s_dep_title, g_font_large, 0);
    lv_obj_set_pos(s_dep_title, DEP_X, 4);
    lv_obj_set_width(s_dep_title, 480);
    lv_label_set_long_mode(s_dep_title, LV_LABEL_LONG_MODE_DOTS);
    lv_label_set_text(s_dep_title, "");

    big_clock_create(&s_dep_clock, root, DEP_X);

    s_dep_updated = lv_label_create(root);
    lv_obj_set_style_text_color(s_dep_updated, dep_dim_color(), 0);
    lv_obj_align(s_dep_updated, LV_ALIGN_BOTTOM_RIGHT, -DEP_X, -4);
    lv_label_set_text(s_dep_updated, "");

    lv_timer_create(dep_clock_timer_cb, 1000, NULL);

    return root;
}

/* "Oppdatert HH:MM:SS" for data fetched at `at` (adapter lock held). */
static void dep_updated_set(const fetch_stamp_t *at)
{
    if (at->when > 0) {
        struct tm lt;
        localtime_r(&at->when, &lt);
        lv_label_set_text_fmt(s_dep_updated, "Oppdatert %02d:%02d:%02d", lt.tm_hour, lt.tm_min, lt.tm_sec);
    } else {
        lv_label_set_text(s_dep_updated, "");
    }
}

/* Location `loc`'s kept departures onto the board (adapter lock held). */
static void dep_show_kept(int loc)
{
    memcpy(s_dep_data, s_dep_cache[loc], sizeof(*s_dep_data));
    s_dep_valid = true;
    lv_label_set_text(g_status_label, "");
    lv_obj_set_style_text_color(s_dep_updated, dep_dim_color(), 0);
    dep_updated_set(&s_dep_at[loc]);
    lv_obj_invalidate(s_dep_canvas);
}

/* Point the board at location `loc` (adapter lock held): its title and its
 * selection, and its last departures if they're recent - otherwise blank
 * until the first fetch for it lands. */
void departures_enter(int loc)
{
    if (!entur_parse_selection(g_cfg->departures[loc], s_dep_sel)) {
        s_dep_sel->stop_count = 0;
    }
    lv_label_set_text_fmt(s_dep_title, "Avganger %s", g_cfg->locations[loc].name);
    s_dep_valid = s_dep_cache[loc] != NULL && stamp_fresh(&s_dep_at[loc], DEP_CACHE_MAX_MS);
    if (s_dep_valid) {
        memcpy(s_dep_data, s_dep_cache[loc], sizeof(*s_dep_data));
        dep_updated_set(&s_dep_at[loc]);
    } else {
        lv_label_set_text(s_dep_updated, "");
    }
    lv_obj_invalidate(s_dep_canvas);
    lv_label_set_text(g_status_label, s_dep_valid ? "" : "Henter avganger...");
}

/* Fetch `loc`'s departures into the cache only, before the rotation comes. */
void departures_prefetch(int loc)
{
    static EXT_RAM_BSS_ATTR entur_selection_t sel;
    if (s_dep_cache[loc] == NULL || stamp_fresh(&s_dep_at[loc], DEP_JUST_MS) ||
        !entur_parse_selection(g_cfg->departures[loc], &sel)) {
        return;
    }
    const esp_err_t err = entur_client_fetch(&sel, s_dep_scratch);
    if (err != ESP_OK) {
        diag_fail(DIAG_DEPARTURES, err); /* asked again as the screen comes up */
        return;
    }
    diag_ok(DIAG_DEPARTURES);
    if (esp_lv_adapter_lock(-1) == ESP_OK) {
        memcpy(s_dep_cache[loc], s_dep_scratch, sizeof(*s_dep_scratch));
        stamp_now(&s_dep_at[loc]);
        esp_lv_adapter_unlock();
    }
}

/* Fetch `loc`'s departures and show them if the screen is still `for_view`.
 * Returns how long to wait before the next poll. */
uint32_t departures_poll(int loc, int for_view)
{
    /* s_dep_sel was parsed for `loc` by departures_enter; copied, as a tap
     * may re-parse it for another location while the fetch is under way. */
    static EXT_RAM_BSS_ATTR entur_selection_t sel;
    bool have = false;
    if (lock_for_view(for_view)) {
        if (s_dep_cache[loc] != NULL && stamp_fresh(&s_dep_at[loc], DEP_JUST_MS)) {
            /* Fetched ahead for the rotation, perhaps after the board came
             * up with older ones. */
            dep_show_kept(loc);
            esp_lv_adapter_unlock();
            return DEP_POLL_MS;
        }
        sel = *s_dep_sel;
        have = true;
        if (sel.stop_count == 0) {
            lv_label_set_text(g_status_label, "Ingen holdeplasser valgt.\nLegg dem inn p\xC3\xA5 oppsettsiden.");
        }
        esp_lv_adapter_unlock();
    }
    if (!have || sel.stop_count == 0) {
        return DEP_RETRY_MS;
    }
    esp_err_t err = entur_client_fetch(&sel, s_dep_scratch);
    if (err == ESP_OK) {
        diag_ok(DIAG_DEPARTURES);
    } else {
        diag_fail(DIAG_DEPARTURES, err);
    }

    if (!lock_for_view(for_view)) {
        return DEP_RETRY_MS;
    }
    if (err == ESP_OK) {
        memcpy(s_dep_data, s_dep_scratch, sizeof(*s_dep_data));
        s_dep_valid = true;
        stamp_now(&s_dep_at[loc]);
        if (s_dep_cache[loc] != NULL) {
            memcpy(s_dep_cache[loc], s_dep_scratch, sizeof(*s_dep_scratch));
        }
        lv_label_set_text(g_status_label, "");
        lv_obj_set_style_text_color(s_dep_updated, dep_dim_color(), 0);
        dep_updated_set(&s_dep_at[loc]);
        lv_obj_invalidate(s_dep_canvas);
    } else if (!s_dep_valid) {
        lv_label_set_text(g_status_label, "Kunne ikke hente avganger. Pr\xC3\xB8ver igjen...");
    } else {
        updated_label_set(s_dep_updated, s_dep_at[loc].when, true, NULL); /* when the data shown is from */
    }
    const bool shown = s_dep_valid;
    esp_lv_adapter_unlock();
    return shown ? DEP_POLL_MS : DEP_RETRY_MS;
}
