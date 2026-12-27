// Headway — a Pebble watchface that reads from the cuff in.
//
// Information is ranked by edge, so a sleeve sliding in from the wrist side
// uncovers the most time-critical zone last:
//
//   rail (outer edge) > countdown > minute > hour & date (wrist side)
//
// Layout is authored against the 144x168 reference and scaled by display
// width; text is positioned from measured glyph boxes rather than fixed
// offsets, so it holds on emery's 200x228 too.

#include <pebble.h>
#include "keys.auto.h"   // the message keys as constants (wscript): the SDK's variables take 400 B of the Classic's 24 KB
// Digits and capitals by hand: ctype's isdigit and toupper brought its 257-byte table, a sixth of the Classic's
// free heap, for the ten digits and the month and day names strftime writes in English.
#define IS_DIGIT(c) ((unsigned)((c) - '0') < 10u)
#define UPPER(c) ((c) >= 'a' && (c) <= 'z' ? (c) - ('a' - 'A') : (c))
#include <stddef.h>

// ---------------------------------------------------------------- settings

#define TIME_FMT_SYSTEM 0
#define TIME_FMT_12H    1
#define TIME_FMT_24H    2

#define THEME_DARK  0   // inverted: the default
#define THEME_LIGHT 1
#define THEME_AUTO  2   // dark through the night window

#define MODULE_NONE    0
#define MODULE_HR      1
#define MODULE_STEPS   2
#define MODULE_BATTERY 3
#define MODULE_WEATHER 4
#define MODULE_WEATHER_WIDE 5   // 1.28's weather with its high and low; reads as the weather
#define MODULE_WEATHER_BIG  6   // the weather as a large icon and a large temperature
#define MODULE_HILO         7   // today's high and low, H over L
#define MODULE_COUNT   3

#define TRANSIT_OFF   0   // no system: a plain watch, nothing asked of the phone
#define TRANSIT_CHIPS 1   // the countdown everywhere, and the hub's chips at the hub
#define TRANSIT_NEAR  2   // an older name for AUTO, kept for saved settings
#define TRANSIT_AUTO  3   // a plain watch until a hub it knows is near

typedef struct {
  uint8_t version;     // bumped whenever the fields below change
  bool wrist_right;    // true: rail on the left, sleeve from the right
  uint8_t offset;      // departure, minutes past the hour (0..headway-1)
  uint8_t headway;     // minutes between runs: 30, 20 or 15
  uint8_t buzz;        // BUZZ_*: where one pulse marks the block going solid
  uint8_t time_fmt;    // TIME_FMT_*
  uint8_t theme;       // THEME_*
  uint8_t night_start; // hour the night window opens
  uint8_t night_end;   // hour it closes
  uint32_t accent;     // 0xRRGGBB, snapped to the Pebble 64 at use
  uint8_t mod[3];      // MODULE_*, left to right from the wrist edge
  uint8_t mod_icons;   // MOD_ICONS_*: captions, icons, or icons in colour
  bool final_seconds;  // count the last minute down in seconds
  bool imperial;
  uint8_t transit;     // TRANSIT_*: what knowing the hub changes
  uint16_t radius;     // metres around the hub that count as near
  bool flick;          // a flick asks for the nearest stop
  bool anywhere;       // and asks outside the systems the face knows (Transitous)
  bool flick2;         // retired in 1.34.0 (a double flick pins now); kept, unread, so the layout stands
} Settings;

#define MOD_ICONS_OFF    0
#define MOD_ICONS_ON     1
#define MOD_ICONS_COLOUR 2

#define BUZZ_OFF    0
#define BUZZ_HUB    1   // only at the hub, where a countdown is a bus to catch
#define BUZZ_ALWAYS 2   // wherever the countdown runs

#define ANY_READY 1   // Transitous on, for those who choose it
#define SETTINGS_KEY 1
#define SETTINGS_VERSION 7
#define WEATHER_KEY  2
#define TRANSIT_KEY  3
#define THRESHOLD 5   // minutes; block goes solid at or under this
#define BATT_LOW 10   // percent; at or under this the battery shows itself

typedef struct {
  int16_t temp;
  uint8_t code;
  bool valid;
  time_t at;
  int32_t rain_at;   // when rain is due to start, epoch seconds; 0 none due
  int16_t hi, lo;    // today's high and low; WX_NOHL until the phone says
} Weather;
#define WX_NOHL INT16_MIN

// What the phone last said about the hub: whether the wearer is there in
// its hours, the minutes its routes leave together (h: the one just gone,
// then the next), and the next departures of the routes on their own
// timetable, as minutes past midnight, 0xFFFF for none. The face counts down
// from these on its own; the phone refreshes them every few minutes.
#define TR_MAX 4
#define H_MAX 6
#define TR_NONE 0xFFFF
#define TR_STALE (3 * 60 * 60)   // seconds before the phone's word lapses
typedef struct {
  uint8_t state;           // 0 away or out of hours, 1 at the hub
  uint8_t area;            // 1 inside a system the face knows
  uint8_t near;            // 1 within a walk of a hub: the watch asks the phone to look as you walk
  uint16_t g[TR_MAX], b[TR_MAX];
  uint16_t km;             // outside every system: how far to the nearest, 0 unknown
  time_t at;
  uint16_t h[H_MAX];
  char who[2][21];         // who leaves on them: ROUTES 1-15; two such lines,
  uint8_t which[H_MAX];    // and the one each minute of h takes, past 1 for none
} Transit;

// A flick's answer: the hub's lines, or the stop's list the countdown below
// takes. Lit for a few seconds, then the face is itself again.
#define SV_ROWS 3
#define SV_SHOW_MS 12000
#define SV_WAIT_MS 15000
#define SV_MIN_MS 8000    // an answer that lands late still gets this long
// Not on the Classic: its 24 KB holds neither the hub's view nor the yard's
// count and the heap too.
#ifndef PBL_PLATFORM_APLITE
#define HAS_WAVE 1
#define HAS_YARD 1   // the yard's count in the countdown's place
#define HAS_RAIN 1   // RAIN IN 15 MIN beside the modules
#endif
static struct {
  bool valid, pending, lit;   // lit: a flick was heard; the seconds show until the answer's time is up
  bool wave;                  // the hub's answer: lines by departure time
  // The hairline's countdown, from the flick: it drains from seg_f (in
  // ten-thousandths of the line) at seg_at to nothing at end_at, both in ms
  // since the flick at t0. An answer starts a new segment from where the line
  // is, so it never jumps, only slows.
  bool draining;
  time_t t0_s;
  uint16_t t0_ms;
  int32_t seg_at, end_at;
  int16_t seg_f;
  char stop[24];              // the hub's name over its lines
  int n;                      // how many lines
  AppTimer *timer;
  AppTimer *drain;            // repaints the hairline as it shortens
} s_sv;
static time_t s_now;   // the frame's clock, read by its layouts (face_now)
#ifdef HAS_YARD
// Coming home: after the day's last trip, at the yard, the phone says
// without a flick how many buses are still moving (out), when the last one
// stopped (end) and when to stop saying so (until), in epoch seconds. Once
// none move the minutes count up, and at YARD_GATES the block goes solid:
// close the gates.
#define YARD_KEY 4
#define YARD_GATES (15 * 60)
static struct { int8_t out; int32_t end, until; int32_t from, wuntil; bool near; } s_yd;
static time_t s_yd_asked;   // when the watch last asked the phone to look at the yard
static bool yard_counting(void) {
  return s_yd.end && s_now < s_yd.until;
}
// The buses still moving, from the phone's word in its window; -1 outside it.
static int yard_out(void) {
  if (s_yd.out > 0 && s_now < s_yd.until) return s_yd.out;
  if (s_yd.out == 0 && yard_counting()) return 0;
  return -1;
}
#define YARD_ON() (yard_out() >= 0)
#else
#define YARD_ON() false
#endif

// ---- the countdown at any stop. A flick's answer is the stop and a row for
// each place its buses go next, soonest first, the nearest stop's before any
// the fix's accuracy adds. The face counts down to the first: where it's
// going, its route's badge and the big minutes, the stop's name above. It
// stays until that bus has gone or the phone finds the wearer has left; a
// flick while it's up steps to the next place. A route that goes both ways
// from here shows both, a row each: which 16 it is, is the whole question.
// Only a bus within the hour is counted to. One later, or tomorrow's, or a
// closed stop, is an answer to read: it goes with the flick's light.
// (Until 1.35 a flick's countdown went in seconds unless a double flick
// pinned it.)
#ifdef PBL_PLATFORM_APLITE
#define CD_MAX 3   // the Classic's 24 KB
#else
#define CD_MAX 5
#endif
#define CD_CLOCK_MIN 60   // past this many minutes the block reads the clock time
#define STOPCD_KEY 5
#define ROW_TIMETABLE 1   // the system has live times and this has none
#define ROW_LAST 2        // the day's last to there
#ifdef PBL_PLATFORM_APLITE
#define LAST_WORD(d) "LAST BUS"
#else
#define ROW_OTHER 4       // and it's no bus: a train, a tram, a ferry
#define LAST_WORD(d) ((d)->flags & ROW_OTHER ? "LAST ONE" : "LAST BUS")
#endif
typedef struct { int32_t at; uint8_t col[3], flags; char routes[12], to[20]; } CdRow;   // routes: 2,5
static struct {
  uint8_t n, cur;      // cur: the row chosen
  bool live_sys;       // the system has live times: the phone is asked again near the end
  bool shut;           // the stop is closed: alt the next open one, dist to it
  int16_t dist;        // metres to the stop, 0 at it
  char stop[24], alt[24];
  CdRow d[CD_MAX];
} s_cd;                // all of it kept: no more than persistent storage's 256 bytes
_Static_assert(sizeof(s_cd) <= PERSIST_DATA_MAX_LENGTH, "the countdown must fit one stored value");
static bool s_cd_shown;   // the face is a stop's this frame
static bool s_glance;     // with nothing counting down in it: gone with the flick's light
static int8_t s_cd_cur;   // the row counted to
static int8_t s_cd_two;   // the same route's other way, under it, or -1
static bool s_cd_picked;  // the wearer flicked to this row, rather than it being the soonest

static bool cd_ahead(int i, time_t now) { return i < s_cd.n && now < s_cd.d[i].at + 60; }   // a minute's grace after its time
static bool cd_counts(int i, time_t now) { return cd_ahead(i, now) && s_cd.d[i].at - now <= CD_CLOCK_MIN * 60; }
// The row the other way on the same route, both within the hour; -1 for none.
static int cd_other(int i, time_t now) {
  if (!cd_counts(i, now)) return -1;
  for (int j = 0; j < s_cd.n; j++)
    if (j != i && cd_counts(j, now) && !strcmp(s_cd.d[j].routes, s_cd.d[i].routes)) return j;
  return -1;
}
// The row the face counts to, the sooner where it shows two; -1 with none.
// When one way's bus has gone the other's stays.
static int cd_current(time_t now) {
  if (!s_cd.n) return -1;
  if (!cd_ahead(s_cd.cur, now)) {
    int j = 0;
    while (j < s_cd.n && !(cd_counts(j, now) && !strcmp(s_cd.d[j].routes, s_cd.d[s_cd.cur].routes))) j++;
    if (j == s_cd.n) return -1;
    s_cd.cur = (uint8_t)j;
  }
  if (!s_sv.lit && !cd_counts(s_cd.cur, now)) return -1;
  const int two = cd_other(s_cd.cur, now);
  return two >= 0 && s_cd.d[two].at < s_cd.d[s_cd.cur].at ? two : s_cd.cur;
}
// Step to the next row not on the face, round to the first. False with nowhere to step.
static bool cd_step(time_t now) {
  if (cd_current(now) < 0) return false;
  const int two = cd_other(s_cd.cur, now);
  for (int k = 1; k < s_cd.n; k++) {
    const int i = (s_cd.cur + k) % s_cd.n;
    if (i == two || !cd_ahead(i, now)) continue;
    s_cd.cur = (uint8_t)i;
    return true;
  }
  return false;
}
#define AT_STOP() s_cd_shown

// The hub's answer, a line a departure minute: the minute, and every route
// leaving then as a badge, in route order. live has a bit a badge for a
// predicted time, away one for a bus not in at its bay yet. Not on
// aplite: its 24 KB could not hold it and the heap too, so the phone sends a
// Pebble Classic the board it always had. A line whose minute is empty (or
// only a day word) has no time: the flick's line of every route at the hub.
#ifndef PBL_PLATFORM_APLITE
#define WV_MAX 16
typedef struct { char when[16]; uint8_t n; char lab[WV_MAX][6]; uint32_t col[WV_MAX]; uint16_t live, away; } WaveLine;
static WaveLine s_wave[SV_ROWS];
#endif

static Settings s_set;
static Weather s_wx;
static Transit s_tr;

static void settings_defaults(void) {
  s_set.version = SETTINGS_VERSION;
  s_set.wrist_right = false;
  s_set.offset = 0;
  s_set.headway = 30;
  s_set.buzz = BUZZ_HUB;
  s_set.time_fmt = TIME_FMT_SYSTEM;
  s_set.theme = THEME_AUTO;   // dark through the night, light by day
  s_set.night_start = 19;
  s_set.night_end = 7;
  s_set.accent = 0x0055AA;   // Cobalt Blue, the design's one accent
  // Out of the box: heart rate and the weather as coloured icons, hung from
  // the outer edge over the date. A watch without a heart-rate sensor shows
  // its battery in that slot instead.
  s_set.mod[0] = MODULE_HR;
  s_set.mod[1] = MODULE_WEATHER;
  s_set.mod[2] = MODULE_NONE;
  s_set.mod_icons = MOD_ICONS_COLOUR;
  s_set.final_seconds = true;
  s_set.imperial = false;
  s_set.transit = TRANSIT_AUTO;
  s_set.radius = 100;   // every bay, and hardly a house
  s_set.flick = true;
  s_set.anywhere = false;   // never on unless chosen
}

static void settings_clamp(void) {
  if (s_set.headway != 30 && s_set.headway != 20 && s_set.headway != 15) {
    s_set.headway = 30;
  }
  if (s_set.offset >= s_set.headway) s_set.offset %= s_set.headway;
  if (s_set.time_fmt > TIME_FMT_24H) s_set.time_fmt = TIME_FMT_SYSTEM;
  if (s_set.theme > THEME_AUTO) s_set.theme = THEME_AUTO;
  if (s_set.night_start > 23) s_set.night_start = 19;
  if (s_set.night_end > 23) s_set.night_end = 7;
  s_set.accent &= 0xFFFFFF;
  for (int i = 0; i < MODULE_COUNT; i++) {
    if (s_set.mod[i] > MODULE_HILO) s_set.mod[i] = MODULE_NONE;
    // The wide weather is now the weather, its high and low a module of their own.
    if (s_set.mod[i] == MODULE_WEATHER_WIDE) s_set.mod[i] = MODULE_WEATHER;
  }
  if (s_set.transit > TRANSIT_AUTO) s_set.transit = TRANSIT_AUTO;
  if (s_set.buzz > BUZZ_ALWAYS) s_set.buzz = BUZZ_HUB;
  if (s_set.radius < 50) s_set.radius = 50;
  if (s_set.radius > 2000) s_set.radius = 2000;
}

static void settings_load(void) {
  settings_defaults();
  // Only adopt a stored blob written by this layout. Size alone will not do
  // it: a new bool lands in the struct's existing padding, so the size is
  // unchanged while the byte it reads is whatever the old build left there —
  // which reads back as a setting silently stuck off.
  if (persist_exists(SETTINGS_KEY)) {
    const int n = persist_get_size(SETTINGS_KEY);
    Settings stored = s_set;   // the defaults, for whatever the blob lacks
    bool adopted = false;
    if (n == (int)sizeof(s_set)) {
      persist_read_data(SETTINGS_KEY, &stored, sizeof(stored));
      // Layouts 4 and 5 are this one byte for byte; only the buzz's meaning
      // moved, and the byte that holds anywhere was padding, read as off.
      if (stored.version >= 4 && stored.version <= SETTINGS_VERSION) { s_set = stored; adopted = true; }
    } else if (n >= (int)offsetof(Settings, transit) && n < (int)sizeof(s_set)) {
      // An older layout: the same fields up to where new ones were appended.
      // Carry it over rather than hand the wearer the defaults again.
      persist_read_data(SETTINGS_KEY, &stored, n);
      if (stored.version >= 1 && stored.version <= SETTINGS_VERSION) { s_set = stored; adopted = true; }
      // Before layout 4 the hub was off unless chosen; now it is automatic
      // unless chosen, and an unchosen off reads as automatic.
      if (stored.version < 4 && s_set.transit == TRANSIT_OFF) s_set.transit = TRANSIT_AUTO;
    }
    // Before layout 5 the buzz was a switch, off unless chosen. A chosen on
    // meant wherever the countdown ran; an unchosen off reads as the hub.
    if (adopted && stored.version < 5) s_set.buzz = stored.buzz ? BUZZ_ALWAYS : BUZZ_HUB;
    // Before layout 6 the byte that holds anywhere was padding: off.
    if (adopted && stored.version < 6) s_set.anywhere = false;
  }
  s_set.version = SETTINGS_VERSION;
  settings_clamp();
}

static void settings_save(void) {
  persist_write_data(SETTINGS_KEY, &s_set, sizeof(s_set));
}

static void weather_load(void) {
  memset(&s_wx, 0, sizeof(s_wx));
  s_wx.hi = s_wx.lo = WX_NOHL;
  // A reading kept before the high and low were added is the same up to them.
  const int n = persist_exists(WEATHER_KEY) ? persist_get_size(WEATHER_KEY) : 0;
  if (n == (int)sizeof(s_wx) || n == (int)offsetof(Weather, hi)) persist_read_data(WEATHER_KEY, &s_wx, n);
  // A reading more than three hours old is worse than no reading.
  if (s_wx.valid && time(NULL) - s_wx.at > 3 * 60 * 60) s_wx.valid = false;
}

static void transit_load(void) {
  memset(&s_tr, 0, sizeof(s_tr));
  if (persist_exists(TRANSIT_KEY)
      && persist_get_size(TRANSIT_KEY) == (int)sizeof(s_tr)) {
    persist_read_data(TRANSIT_KEY, &s_tr, sizeof(s_tr));
  }
}
static void transit_save(void) {
  persist_write_data(TRANSIT_KEY, &s_tr, sizeof(s_tr));
}
// What the setting comes to right now: automatic is the second countdown
// and the flick inside a known system, and nothing outside one.
static uint8_t transit_mode(void) {
  if (s_set.transit == TRANSIT_AUTO || s_set.transit == TRANSIT_NEAR) return s_tr.area ? TRANSIT_CHIPS : TRANSIT_OFF;
  return s_set.transit;
}
// The phone's word holds for a few hours, then the face falls back to the
// plain countdown rather than stay quiet on a stale fix.
static bool transit_fresh(time_t now) {
  return transit_mode() != TRANSIT_OFF && s_tr.at != 0 && now - s_tr.at < TR_STALE;
}
// Minutes since the latest of n departures gone, within the last most, or -1.
static int transit_ago(const uint16_t *list, int n, int now_min, int most) {
  int best = -1;
  for (int i = 0; i < n; i++) {
    const int ago = now_min - (int)list[i];
    if (list[i] != TR_NONE && ago > 0 && ago <= most && (best < 0 || ago < best)) best = ago;
  }
  return best;
}
// A loop due in the last BOARD_WAIT minutes may still be at its bay, late.
#define BOARD_WAIT 10
#define transit_prev(list, now_min) transit_ago(list, TR_MAX, now_min, BOARD_WAIT)
// Minutes until the first of n departures still ahead, or -1.
static int transit_next(const uint16_t *list, int n, int now_min) {
  for (int i = 0; i < n; i++) {
    if (list[i] != TR_NONE && (int)list[i] >= now_min) return (int)list[i] - now_min;
  }
  return -1;
}

// ------------------------------------------------------------------ layout

#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_GABBRO)
#define LARGE 1   // the large fonts, icons and fuel gauge
#endif
#define REF_W 144
// The Round 2 is drawn at the Time 2's sizes: its circle holds that much and no more.
#ifdef PBL_ROUND
#define SCALE_W 200
#else
#define SCALE_W s_w
#endif

// Reference metrics, in 144-wide pixels.
#define RAIL_W        7
#define RAIL_BORDER   1
#define PAD_TOP       8
#define PAD_BOTTOM    7
#define PAD_WRIST     8   // inline-start: the wrist side
#define PAD_GUTTER    6   // inline-end: between content and the rail
#define DATE_PAD_BOT  5
#define BLOCK_PAD_T   4
#define BLOCK_PAD_B   2
#define BLOCK_PAD_IN  6   // toward the wrist
#define BLOCK_PAD_OUT 5   // toward the rail
#define BLOCK_MIN_W  65
#define LABEL_GAP     2   // number to its MIN, on the baseline
// Label cap bottom to number cap top. The Gothic label's estimated cap runs a
// pixel long, two on emery's larger face, so the constant carries the slack.
#ifdef LARGE
  #define BLOCK_ROW_GAP 9
#else
  #define BLOCK_ROW_GAP 8
#endif
#define DOW_GAP       5
#define YARD_GAP      6   // the yard's label, above the count's digits
#define ROW_GAP       2
#define MOD_GAP       9
#define MOD_LABEL_GAP 4
#define MOD_BIG_GAP   4   // the large weather's icon to its figures
#define MOD_ICON_GAP  4
#define BLOCK_PAD_MIN 3
#define BLOCK_ROW_GAP_P 3   // and under a peek
#define TIME_MARGIN_TOP_P 4
#define TIME_MARGIN_TOP 10
#define COLON_GAP     0   // the design's 2px margin, less its tracking

// The design's own face. System LECO tops out at 42px, which is half the
// scale the mock draws, so the numerals ship as a resource and scale per
// platform. Labels stay in the system Gothic the build notes ask for.
#ifdef LARGE
  #define RES_TIME  RESOURCE_ID_FONT_TIME_83
  #define RES_COUNT RESOURCE_ID_FONT_COUNT_61
  #define RES_MOD   RESOURCE_ID_FONT_MOD_21
  #define RES_LABEL RESOURCE_ID_FONT_LABEL_15
  #define RES_DATE  RESOURCE_ID_FONT_DATE_17
  #define RES_BOARD RESOURCE_ID_FONT_BOARD_17
  #define RES_CAP   RESOURCE_ID_FONT_CAP_12
  #define RES_BIGDATE RESOURCE_ID_FONT_DATE_25
  #define RES_COUNT_S RESOURCE_ID_FONT_COUNT_42
  #define RES_TIME_P  RESOURCE_ID_FONT_TIME_53
#else
  #define RES_TIME  RESOURCE_ID_FONT_TIME_60
  #define RES_COUNT RESOURCE_ID_FONT_COUNT_44
  #define RES_MOD   RESOURCE_ID_FONT_MOD_15
  #define RES_LABEL RESOURCE_ID_FONT_LABEL_11
  #define RES_DATE  RESOURCE_ID_FONT_DATE_12
  #define RES_BOARD RESOURCE_ID_FONT_BOARD_12
  #define RES_CAP   RESOURCE_ID_FONT_CAP_9
  #define RES_BIGDATE RESOURCE_ID_FONT_DATE_18
  #define RES_COUNT_S RESOURCE_ID_FONT_COUNT_30
  #define RES_TIME_P  RESOURCE_ID_FONT_TIME_38
  #define RES_GOING   RESOURCE_ID_FONT_GOING_13
#endif

static GFont s_f_time, s_f_count, s_f_mod, s_f_label, s_f_date, s_f_cap, s_f_bigdate;
#ifdef HAS_WAVE
static GFont s_f_board;   // the hub's clock times, in the wider cut
#endif
static GFont s_f_to, s_f_badge;   // where a bus is going, and its route
static GFont s_f_count_s;   // the countdown a size down, under a timeline peek
static GFont s_f_time_p;                // the time under a timeline peek
static Window *s_window;
static Layer *s_face;
static int s_last_remaining = -1;
static int16_t s_w = REF_W;   // display width, for scaling

static int sc(int v) { return (v * SCALE_W + REF_W / 2) / REF_W; }

// x of a logical box, measured from the wrist edge, mapped to the screen.
static int16_t mapx(int lx, int w) {
  return s_set.wrist_right ? (int16_t)(s_w - lx - w) : (int16_t)lx;
}

// Every call into the firmware's text engine goes through one of two leaves.
// The engine wants over a kilobyte of the app's 2KB stack on the watches
// this runs on, so what sits beneath it must be nearly nothing: a leaf's
// arguments live in static storage and its frame is the link register and
// the words the ABI spills.
static GContext *s_ctx;                                   // the frame being painted
static struct { const char *t; GFont f; GRect r; GTextOverflowMode mode; } s_tx;

static GSize measure(const char *t, GFont f) __attribute__((noinline));
static GSize measure(const char *t, GFont f) {
  return graphics_text_layout_get_content_size(
      t, f, GRect(0, 0, 400, 200), GTextOverflowModeWordWrap, GTextAlignmentLeft);
}
static void tx_draw(void) __attribute__((noinline));
static void tx_draw(void) {
  graphics_draw_text(s_ctx, s_tx.t, s_tx.f, s_tx.r, s_tx.mode, GTextAlignmentLeft, NULL);
}

// A system font's glyph box carries fixed top bearing and sits shorter than
// the box: LECO 42 draws a 30px glyph 11px down. Everything below is placed
// optically, from the glyph, so blocks and baselines land where the design
// puts them at any font scale.
#define BARLOW_BEARING 30
#define BARLOW_CAP 70
typedef struct { int bearing, cap; } Metrics;
static Metrics barlow_metrics(int boxh) {
  Metrics m = { boxh * BARLOW_BEARING / 100, boxh * BARLOW_CAP / 100 };
  return m;
}
static Metrics s_m_cap;   // the small caps', measured once the font loads

// Draw text with its measured box placed at a logical origin. Inlined: the
// caller stores the arguments and drops straight to the leaf.
static inline __attribute__((always_inline))
void draw_at(const char *t, GFont f, int lx, int y, GSize sz) {
  s_tx.t = t; s_tx.f = f; s_tx.mode = GTextOverflowModeTrailingEllipsis;
  s_tx.r = GRect(mapx(lx, sz.w), y, sz.w, sz.h);
  tx_draw();
}

// Text drawn a glyph at a time, so the face can do what the design's CSS
// does and the Pebble text layer cannot: tabular figures (every digit takes
// the advance of a zero, so a 1 no longer pulls its neighbours in and 10:11
// is as wide as 00:00) and tracking (the design's labels are set with 6-10%
// of letter-space). The design's -0.03em tracking on the numerals is folded
// in: a tabular cell less that tracking is, to the pixel, a zero's own
// advance in this face.
// One UTF-8 sequence — the degree sign is two bytes — copied into a buffer.
static int glyph_at(const char *p, char *out) {
  const unsigned char c = (unsigned char)*p;
  const int n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : 4;
  int i = 0;
  for (; i < n && p[i]; i++) out[i] = p[i];
  out[i] = 0;
  return i;
}

static char s_glyph[5];
// strchr and strrchr, in a tenth of newlib's bytes.
static char *find_last(const char *s, char c) __attribute__((noinline));
static char *find_last(const char *s, char c) {
  const char *at = NULL;
  for (; *s; s++) if (*s == c) at = s;
  return (char *)at;
}
static char *find(const char *s, char c) __attribute__((noinline));
static char *find(const char *s, char c) {
  for (; *s; s++) if (*s == c) return (char *)s;
  return NULL;
}
static int run_w(const char *t, GFont f, bool tabular, int track) {
  const int cell = tabular ? measure("0", f).w : 0;
  int w = 0;
  for (const char *p = t; *p;) {
    p += glyph_at(p, s_glyph);
    w += ((tabular && IS_DIGIT((int)s_glyph[0])) ? cell : measure(s_glyph, f).w) + (*p ? track : 0);
  }
  return w;
}

// A run is described in static storage and drawn by one function whose
// frame is a few saved registers. It draws from a screen x, advancing
// rightwards: the glyphs keep their reading order whichever wrist the face
// is laid out for.
static struct { const char *t; GFont f; int x, y, track; bool tab; } s_run;
static void run_draw(void) __attribute__((noinline));
static void run_draw(void) {
  const int cell = s_run.tab ? measure("0", s_run.f).w : 0;
  for (const char *p = s_run.t; *p;) {
    p += glyph_at(p, s_glyph);
    const GSize z = measure(s_glyph, s_run.f);
    // A glyph boxed at exactly its measured width can still be judged not
    // to fit and drawn as an ellipsis, so the box gets slack past its end.
    s_tx.t = s_glyph; s_tx.f = s_run.f; s_tx.mode = GTextOverflowModeWordWrap;
    s_tx.r = GRect(s_run.x, s_run.y, 2 * z.w + 4, z.h);
    tx_draw();
    s_run.x += ((s_run.tab && IS_DIGIT((int)s_glyph[0])) ? cell : z.w) + s_run.track;
  }
}
static inline __attribute__((always_inline))
void draw_run_s(const char *t, GFont f, int x, int y, bool tabular, int track) {
  s_run.t = t; s_run.f = f; s_run.x = x; s_run.y = y; s_run.tab = tabular; s_run.track = track;
  run_draw();
}
// The same run placed by its logical x, measured from the wrist edge.
static inline __attribute__((always_inline))
void draw_run(const char *t, GFont f, int lx, int y, bool tabular, int track) {
  draw_run_s(t, f, mapx(lx, run_w(t, f, tabular, track)), y, tabular, track);
}

#define TRACK 1   // the design's 6-10% letter-space, one pixel at these sizes

// ---------------------------------------------------------------- icons
// Drawn rather than bundled: they invert with the theme, scale with the
// display, and cost no resource budget.

// Every icon is a hand-placed ten-by-ten pattern, painted nearest-neighbour
// into its box. Composed circles and rounded rects cannot hold a recognisable
// shape at ten pixels; placing the pixels by hand can, and a pattern still
// scales up for emery and inverts with the theme.
static void draw_bits(GContext *ctx, GRect r, const uint16_t *rows,
                      int rw, int rh) {
  for (int y = 0; y < rh; y++) {
    for (int x = 0; x < rw; x++) {
      if (!(rows[y] >> (rw - 1 - x) & 1)) continue;
      // Rounded, not floored: rounding keeps the stretched columns
      // symmetric, so a symmetric glyph stays symmetric at emery's size.
      const int16_t x0 = r.origin.x + (2 * x * r.size.w + rw) / (2 * rw);
      const int16_t x1 = r.origin.x + (2 * (x + 1) * r.size.w + rw) / (2 * rw);
      const int16_t y0 = r.origin.y + (2 * y * r.size.h + rh) / (2 * rh);
      const int16_t y1 = r.origin.y + (2 * (y + 1) * r.size.h + rh) / (2 * rh);
      graphics_fill_rect(ctx, GRect(x0, y0, x1 > x0 ? x1 - x0 : 1,
                                    y1 > y0 ? y1 - y0 : 1), 0, GCornerNone);
    }
  }
}

#ifdef PBL_HEALTH
// A pair of footprints mid-stride: each is a ball with the heel set off
// below it, and the two sit at different heights. The break between ball
// and heel is what makes a print a foot rather than a drop, and the stagger
// is what makes two of them a walk.
static const uint16_t FOOTPRINTS[10] = {
  0x0E0,  // ..###.....
  0x1E0,  // .####.....
  0x1EE,  // .####.###.
  0x1EF,  // .####.####
  0x0CF,  // ..##..####
  0x00F,  // ......####
  0x1C6,  // .###...##.
  0x1C0,  // .###......
  0x00E,  // ......###.
  0x00E,  // ......###.
};

static void icon_steps(GContext *ctx, GRect r) {
  draw_bits(ctx, r, FOOTPRINTS, 10, 10);
}
#endif

static void icon_battery(GContext *ctx, GRect r, int pct, GColor tint) {
  const int16_t h = r.size.h * 3 / 4;
  const int16_t y = r.origin.y + (r.size.h - h) / 2;
  const int16_t bw = r.size.w - 2;
  graphics_draw_rect(ctx, GRect(r.origin.x, y, bw, h));
  graphics_fill_rect(ctx, GRect(r.origin.x + bw, y + h / 3, 2, h / 3), 0, GCornerNone);
  // Inset by two so the outline still reads at a full charge, and never let a
  // non-empty battery draw as empty.
  const int16_t inner = bw - 4;
  int16_t fill = (inner * pct + 50) / 100;
  if (fill <= 0 && pct > 0) fill = 1;
  graphics_context_set_fill_color(ctx, tint);
  if (fill > 0) graphics_fill_rect(ctx, GRect(r.origin.x + 2, y + 2, fill, h - 4), 0, GCornerNone);
}

// A lightning bolt, set beside the battery while it charges; the battery
// itself keeps its fill and the number stays.
static const uint16_t BOLT[10] = {
  0x003,  // ...##
  0x006,  // ..##.
  0x006,  // ..##.
  0x00C,  // .##..
  0x01F,  // #####
  0x006,  // ..##.
  0x00C,  // .##..
  0x00C,  // .##..
  0x018,  // ##...
  0x010,  // #....
};

#ifdef PBL_HEALTH
static const uint16_t HEART[10] = {
  0x000,  // ..........
  0x186,  // .##....##.
  0x3CF,  // ####..####
  0x3FF,  // ##########
  0x3FF,  // ##########
  0x1FE,  // .########.
  0x0FC,  // ..######..
  0x078,  // ...####...
  0x030,  // ....##....
  0x000,  // ..........
};

static void icon_heart(GContext *ctx, GRect r) {
  draw_bits(ctx, r, HEART, 10, 10);
}
#endif

#define WX_SUN    0
#define WX_PARTLY 1
#define WX_CLOUD  2
#define WX_FOG    3
#define WX_RAIN   4
#define WX_SNOW   5
#define WX_STORM  6

// WMO codes, as Open-Meteo reports them. Overcast is a cloud and nothing
// more: adding precipitation to it would make it indistinguishable from rain.
static int wx_kind(int code) {
  if (code <= 1) return WX_SUN;
  if (code == 2) return WX_PARTLY;
  if (code == 3) return WX_CLOUD;
  if (code == 45 || code == 48) return WX_FOG;
  if (code >= 95) return WX_STORM;
  if ((code >= 71 && code <= 77) || code == 85 || code == 86) return WX_SNOW;
  if ((code >= 51 && code <= 67) || (code >= 80 && code <= 82)) return WX_RAIN;
  return WX_CLOUD;
}

// The sky, one pattern per kind. Every cloud is the same silhouette — a
// raised lump beside a lower shoulder on a flat base — so the family reads
// as one; what falls from it is what changes.
#if !defined(PBL_PLATFORM_APLITE) && !defined(LARGE)
#define SKY_144 1   // the 144 px colour and Pebble 2 watches: the 10 and the 21
#endif
// ---- the skies, drawn at the sizes the face draws them: the module icon
// (10 px on the 144 px watches, 14 on emery) and the large weather (21, 29).
// One geometry, a cloud of two lumps on a flat base and a sun of disc and
// eight rays, rasterised to each size with its own stroke and a ground gap
// where the cloud crosses the sun, so nothing is stretched; the 10 px set is
// the hand-placed one. Two bits a pixel, row by row: 0 ground, 1 the sky's
// grey, 2 its tint (the sun, the bolt, what falls). Each watch keeps only the
// sizes it draws; the Classic keeps the 10.
static const uint8_t SKY_10[7][25] = {
  { // sun
    0x00, 0x05, 0x40, 0x00, 0x10, 0x40, 0x15, 0x00, 0x55, 0x05, 0x51, 0x55, 0x14, 0x55, 0x45, 0x50,
    0x55, 0x00, 0x54, 0x01, 0x04, 0x00, 0x01, 0x50, 0x00,
  },
  { // partly
    0x00, 0xA2, 0x08, 0x80, 0x2A, 0x00, 0xAA, 0x02, 0x54, 0x05, 0x50, 0x55, 0x40, 0x55, 0x55, 0x55,
    0x55, 0x55, 0x55, 0x55, 0x54, 0x55, 0x01, 0x00, 0x00,
  },
  { // cloudy
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x54, 0x00, 0x50, 0x15, 0x14, 0x55, 0x41, 0x55, 0x55, 0x55,
    0x55, 0x55, 0x55, 0x55, 0x54, 0x55, 0x01, 0x00, 0x00,
  },
  { // fog
    0x00, 0x00, 0x00, 0x00, 0x00, 0x50, 0x55, 0x05, 0x00, 0x00, 0x00, 0x00, 0x50, 0x55, 0x05, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x50, 0x55, 0x05, 0x00, 0x00,
  },
  { // rain
    0x00, 0x54, 0x00, 0x50, 0x15, 0x14, 0x55, 0x41, 0x55, 0x55, 0x55, 0x55, 0x45, 0x55, 0x15, 0x00,
    0x00, 0x00, 0x82, 0x20, 0x08, 0x82, 0x00, 0x00, 0x00,
  },
  { // snow
    0x00, 0x54, 0x00, 0x50, 0x15, 0x14, 0x55, 0x41, 0x55, 0x55, 0x55, 0x55, 0x45, 0x55, 0x15, 0x00,
    0x00, 0x80, 0x80, 0x80, 0x80, 0x80, 0x00, 0x00, 0x00,
  },
  { // storm
    0x00, 0x54, 0x40, 0x51, 0x15, 0x54, 0x55, 0x55, 0x55, 0x55, 0x54, 0x55, 0x01, 0x80, 0x02, 0x00,
    0x0A, 0x00, 0xA8, 0x02, 0x00, 0x0A, 0x00, 0x28, 0x00,
  },
};
#if defined(LARGE)
static const uint8_t SKY_14[7][49] = {
  { // sun
    0x00, 0x20, 0x00, 0x00, 0x00, 0x02, 0x00, 0x20, 0x00, 0x80, 0x00, 0x08, 0x00, 0x02, 0x00, 0xA8,
    0x02, 0x00, 0xA0, 0xAA, 0x00, 0x00, 0xAA, 0x0A, 0xA0, 0xA0, 0xAA, 0xA0, 0x00, 0xAA, 0x0A, 0x00,
    0x80, 0x2A, 0x00, 0x80, 0x00, 0x20, 0x00, 0x02, 0x00, 0x08, 0x00, 0x80, 0x00, 0x00, 0x00, 0x08,
    0x00,
  },
  { // partly
    0x00, 0x08, 0x08, 0x08, 0x00, 0x02, 0x20, 0x00, 0x00, 0x2A, 0x00, 0x00, 0xA8, 0x0A, 0x00, 0x00,
    0xA0, 0x08, 0x40, 0x15, 0x08, 0x00, 0x55, 0x05, 0x00, 0x55, 0x55, 0x00, 0x54, 0x55, 0x05, 0x40,
    0x55, 0x55, 0x00, 0x54, 0x55, 0x15, 0x40, 0x55, 0x55, 0x01, 0x54, 0x55, 0x05, 0x00, 0x00, 0x00,
    0x00,
  },
  { // cloudy
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x55, 0x01, 0x00, 0x50,
    0x55, 0x00, 0x54, 0x55, 0x05, 0x50, 0x55, 0x55, 0x01, 0x55, 0x55, 0x05, 0x50, 0x55, 0x55, 0x40,
    0x55, 0x55, 0x15, 0x54, 0x55, 0x55, 0x41, 0x55, 0x55, 0x15, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00,
  },
  { // fog
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x54, 0x55, 0x15, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x54, 0x55, 0x15, 0x40, 0x55, 0x55, 0x01, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x40, 0x55, 0x55, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00,
  },
  { // rain
    0x00, 0x40, 0x15, 0x00, 0x00, 0x55, 0x01, 0x40, 0x55, 0x55, 0x00, 0x54, 0x55, 0x05, 0x50, 0x55,
    0x55, 0x00, 0x55, 0x55, 0x05, 0x54, 0x55, 0x55, 0x01, 0x55, 0x55, 0x05, 0x40, 0x55, 0x15, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x82, 0x20, 0x00, 0x08, 0x08, 0x02, 0x80, 0x20, 0x08, 0x00, 0x02, 0x82,
    0x00,
  },
  { // snow
    0x00, 0x40, 0x15, 0x00, 0x00, 0x55, 0x01, 0x40, 0x55, 0x55, 0x00, 0x54, 0x55, 0x05, 0x50, 0x55,
    0x55, 0x00, 0x55, 0x55, 0x05, 0x54, 0x55, 0x55, 0x01, 0x55, 0x55, 0x05, 0x40, 0x55, 0x15, 0x00,
    0x00, 0x00, 0x00, 0x80, 0x80, 0x80, 0x00, 0x08, 0x08, 0x08, 0x00, 0x08, 0x08, 0x00, 0x80, 0x80,
    0x00,
  },
  { // storm
    0x00, 0x50, 0x15, 0x00, 0x00, 0x55, 0x05, 0x40, 0x55, 0x55, 0x00, 0x55, 0x55, 0x05, 0x50, 0x55,
    0x55, 0x00, 0x55, 0x55, 0x05, 0x54, 0x05, 0x50, 0x01, 0x55, 0x28, 0x05, 0x00, 0x81, 0x02, 0x00,
    0x00, 0x2A, 0x00, 0x00, 0xA8, 0x02, 0x00, 0x00, 0x08, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00,
    0x00,
  },
};
#endif
#if defined(SKY_144)
static const uint8_t SKY_21[7][111] = {
  { // sun
    0x00, 0x00, 0xA8, 0x00, 0x00, 0x00, 0x00, 0xA0, 0x02, 0x00, 0x00, 0x08, 0x80, 0x0A, 0x80, 0x00,
    0xA8, 0x00, 0x08, 0x80, 0x0A, 0x80, 0x0A, 0x00, 0x80, 0x0A, 0x00, 0x28, 0x80, 0x00, 0x0A, 0x00,
    0x00, 0xA0, 0x2A, 0x00, 0x00, 0x00, 0xA0, 0xAA, 0x02, 0x00, 0x00, 0xA0, 0xAA, 0x2A, 0x00, 0xA8,
    0x80, 0xAA, 0xAA, 0x80, 0xAA, 0x8A, 0xAA, 0xAA, 0x8A, 0xAA, 0x0A, 0xA8, 0xAA, 0x0A, 0xA8, 0x00,
    0xA0, 0xAA, 0x2A, 0x00, 0x00, 0x00, 0xAA, 0x2A, 0x00, 0x00, 0x00, 0xA0, 0x2A, 0x00, 0x00, 0x80,
    0x02, 0x08, 0xA0, 0x00, 0x80, 0x0A, 0x00, 0x80, 0x0A, 0x80, 0x0A, 0x80, 0x00, 0xA8, 0x00, 0x08,
    0x80, 0x0A, 0x80, 0x00, 0x00, 0x00, 0x2A, 0x00, 0x00, 0x00, 0x00, 0xA8, 0x00, 0x00, 0x00,
  },
  { // partly
    0x00, 0x00, 0x02, 0x28, 0x80, 0x02, 0x00, 0x28, 0xA0, 0x80, 0x0A, 0x00, 0x80, 0x02, 0x80, 0x0A,
    0x00, 0x00, 0x88, 0x2A, 0x08, 0x00, 0x00, 0x80, 0xAA, 0x02, 0x00, 0x00, 0x00, 0x80, 0x2A, 0x00,
    0x80, 0x00, 0x00, 0xA8, 0x28, 0x00, 0x00, 0x55, 0x80, 0xA2, 0x00, 0x40, 0x55, 0x05, 0x08, 0x00,
    0x00, 0x55, 0x55, 0x00, 0x00, 0x54, 0x55, 0x55, 0x01, 0x00, 0x54, 0x55, 0x55, 0x05, 0x00, 0x50,
    0x55, 0x55, 0x15, 0x00, 0x40, 0x55, 0x55, 0x55, 0x00, 0x00, 0x55, 0x55, 0x55, 0x01, 0x00, 0x55,
    0x55, 0x55, 0x15, 0x00, 0x54, 0x55, 0x55, 0x55, 0x00, 0x50, 0x55, 0x55, 0x55, 0x01, 0x00, 0x55,
    0x55, 0x55, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  },
  { // cloudy
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x50, 0x55, 0x00, 0x00, 0x00, 0x50, 0x55, 0x05, 0x00,
    0x00, 0x50, 0x55, 0x55, 0x00, 0x00, 0x44, 0x55, 0x55, 0x01, 0x00, 0x55, 0x55, 0x55, 0x15, 0x00,
    0x55, 0x55, 0x55, 0x55, 0x00, 0x54, 0x55, 0x55, 0x55, 0x01, 0x50, 0x55, 0x55, 0x55, 0x01, 0x40,
    0x55, 0x55, 0x55, 0x05, 0x40, 0x55, 0x55, 0x55, 0x55, 0x40, 0x55, 0x55, 0x55, 0x55, 0x05, 0x55,
    0x55, 0x55, 0x55, 0x15, 0x50, 0x55, 0x55, 0x55, 0x15, 0x40, 0x55, 0x55, 0x55, 0x55, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  },
  { // fog
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x50, 0x55, 0x55, 0x55, 0x01,
    0x40, 0x55, 0x55, 0x55, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40,
    0x55, 0x55, 0x55, 0x00, 0x40, 0x55, 0x55, 0x55, 0x05, 0x00, 0x54, 0x55, 0x55, 0x05, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0x55, 0x55, 0x55, 0x01, 0x00,
    0x55, 0x55, 0x55, 0x15, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  },
  { // rain
    0x00, 0x00, 0x50, 0x15, 0x00, 0x00, 0x00, 0x50, 0x55, 0x05, 0x00, 0x00, 0x40, 0x55, 0x15, 0x00,
    0x00, 0x54, 0x55, 0x55, 0x01, 0x00, 0x55, 0x55, 0x55, 0x05, 0x00, 0x54, 0x55, 0x55, 0x15, 0x00,
    0x54, 0x55, 0x55, 0x55, 0x00, 0x50, 0x55, 0x55, 0x55, 0x00, 0x40, 0x55, 0x55, 0x55, 0x05, 0x40,
    0x55, 0x55, 0x55, 0x55, 0x00, 0x55, 0x55, 0x55, 0x55, 0x01, 0x50, 0x55, 0x55, 0x55, 0x01, 0x00,
    0x55, 0x55, 0x55, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x28, 0x28, 0xA0, 0x00, 0x00, 0x28, 0xA0, 0xA0, 0x02, 0x00, 0xA0, 0xA0, 0x82, 0x02, 0x00, 0xA0,
    0x80, 0x82, 0x0A, 0x00, 0x80, 0x82, 0x02, 0x0A, 0x00, 0x00, 0x02, 0x0A, 0x08, 0x00, 0x00,
  },
  { // snow
    0x00, 0x00, 0x50, 0x15, 0x00, 0x00, 0x00, 0x50, 0x55, 0x05, 0x00, 0x00, 0x40, 0x55, 0x15, 0x00,
    0x00, 0x54, 0x55, 0x55, 0x01, 0x00, 0x55, 0x55, 0x55, 0x05, 0x00, 0x54, 0x55, 0x55, 0x15, 0x00,
    0x54, 0x55, 0x55, 0x55, 0x00, 0x50, 0x55, 0x55, 0x55, 0x00, 0x40, 0x55, 0x55, 0x55, 0x05, 0x40,
    0x55, 0x55, 0x55, 0x55, 0x00, 0x55, 0x55, 0x55, 0x55, 0x01, 0x50, 0x55, 0x55, 0x55, 0x01, 0x00,
    0x55, 0x55, 0x55, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80,
    0x02, 0x28, 0x80, 0x02, 0x00, 0x2A, 0xA0, 0x00, 0x0A, 0x00, 0x20, 0x00, 0x02, 0x28, 0x00, 0x00,
    0x28, 0x80, 0x02, 0x00, 0x00, 0xA0, 0x02, 0x0A, 0x00, 0x00, 0x80, 0x02, 0x28, 0x00, 0x00,
  },
  { // storm
    0x00, 0x00, 0x50, 0x55, 0x00, 0x00, 0x00, 0x50, 0x55, 0x05, 0x00, 0x00, 0x50, 0x55, 0x55, 0x00,
    0x00, 0x55, 0x55, 0x55, 0x01, 0x00, 0x55, 0x55, 0x55, 0x05, 0x00, 0x54, 0x55, 0x55, 0x15, 0x00,
    0x54, 0x55, 0x55, 0x15, 0x00, 0x50, 0x55, 0x55, 0x55, 0x01, 0x40, 0x55, 0x15, 0x50, 0x05, 0x40,
    0x55, 0x15, 0x00, 0x55, 0x00, 0x55, 0x15, 0x20, 0x50, 0x01, 0x50, 0x15, 0xA0, 0x42, 0x01, 0x00,
    0x15, 0xA0, 0x02, 0x01, 0x00, 0x00, 0xA0, 0x02, 0x00, 0x00, 0x00, 0x80, 0xAA, 0x00, 0x00, 0x00,
    0x80, 0xAA, 0x02, 0x00, 0x00, 0x00, 0xA0, 0x02, 0x00, 0x00, 0x00, 0x80, 0x02, 0x00, 0x00, 0x00,
    0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  },
};
#endif
#if defined(LARGE)
static const uint8_t SKY_29[7][211] = {
  { // sun
    0x00, 0x00, 0x00, 0xA8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xA0, 0x02, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x80, 0x0A, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x2A, 0x00, 0x00, 0x00, 0x00, 0x0A, 0x00,
    0x20, 0x00, 0x80, 0x02, 0x00, 0xA8, 0x00, 0x00, 0x00, 0x80, 0x0A, 0x00, 0x80, 0x0A, 0x00, 0x00,
    0x80, 0x0A, 0x00, 0x00, 0x28, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x00, 0x00, 0x80, 0xAA, 0x0A, 0x00,
    0x00, 0x00, 0x00, 0x80, 0xAA, 0xAA, 0x00, 0x00, 0x00, 0x00, 0x80, 0xAA, 0xAA, 0x0A, 0x00, 0x00,
    0x00, 0x80, 0xAA, 0xAA, 0xAA, 0x00, 0x00, 0x00, 0x00, 0xAA, 0xAA, 0xAA, 0x02, 0x00, 0xA8, 0x02,
    0xA8, 0xAA, 0xAA, 0x0A, 0xA0, 0xAA, 0x2A, 0xA0, 0xAA, 0xAA, 0x2A, 0xA0, 0xAA, 0x2A, 0x80, 0xAA,
    0xAA, 0xAA, 0x00, 0xAA, 0x00, 0x00, 0xAA, 0xAA, 0xAA, 0x02, 0x00, 0x00, 0x00, 0xA8, 0xAA, 0xAA,
    0x0A, 0x00, 0x00, 0x00, 0x80, 0xAA, 0xAA, 0x0A, 0x00, 0x00, 0x00, 0x00, 0xA8, 0xAA, 0x0A, 0x00,
    0x00, 0x00, 0x00, 0x80, 0xAA, 0x0A, 0x00, 0x00, 0x00, 0x80, 0x02, 0x00, 0x00, 0xA0, 0x00, 0x00,
    0x80, 0x0A, 0x00, 0x00, 0x80, 0x0A, 0x00, 0x80, 0x0A, 0x00, 0x00, 0x00, 0xA8, 0x00, 0x00, 0x0A,
    0x00, 0x20, 0x00, 0x80, 0x02, 0x00, 0x00, 0x00, 0xA0, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80,
    0x0A, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x2A, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xA8, 0x00,
    0x00, 0x00, 0x00,
  },
  { // partly
    0x00, 0x00, 0x80, 0x00, 0x80, 0x02, 0x80, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x0A, 0x80, 0x0A, 0x00,
    0x00, 0xA0, 0x00, 0x00, 0x80, 0x0A, 0x00, 0x00, 0x00, 0x0A, 0x00, 0x80, 0x0A, 0x00, 0x00, 0x00,
    0x20, 0xA0, 0x0A, 0x08, 0x00, 0x00, 0x00, 0x00, 0xA8, 0xAA, 0x00, 0x00, 0x00, 0x00, 0x00, 0xA8,
    0xAA, 0x0A, 0x00, 0x00, 0x00, 0x00, 0xA0, 0xAA, 0xAA, 0x00, 0x00, 0x00, 0x2A, 0x00, 0x80, 0xAA,
    0x82, 0x02, 0x00, 0x0A, 0x00, 0x00, 0xA8, 0x0A, 0x0A, 0x00, 0x00, 0x50, 0x55, 0x80, 0x2A, 0x00,
    0x00, 0x00, 0x54, 0x55, 0x05, 0x28, 0x00, 0x00, 0x00, 0x54, 0x55, 0x55, 0x80, 0x00, 0x00, 0x00,
    0x50, 0x55, 0x55, 0x05, 0x00, 0x00, 0x40, 0x55, 0x55, 0x55, 0x15, 0x00, 0x00, 0x40, 0x55, 0x55,
    0x55, 0x55, 0x00, 0x00, 0x40, 0x55, 0x55, 0x55, 0x55, 0x01, 0x00, 0x00, 0x55, 0x55, 0x55, 0x55,
    0x05, 0x00, 0x00, 0x54, 0x55, 0x55, 0x55, 0x15, 0x00, 0x00, 0x50, 0x55, 0x55, 0x55, 0x15, 0x00,
    0x00, 0x50, 0x55, 0x55, 0x55, 0x55, 0x01, 0x00, 0x50, 0x55, 0x55, 0x55, 0x55, 0x15, 0x00, 0x40,
    0x55, 0x55, 0x55, 0x55, 0x55, 0x00, 0x00, 0x55, 0x55, 0x55, 0x55, 0x55, 0x01, 0x00, 0x54, 0x55,
    0x55, 0x55, 0x55, 0x05, 0x00, 0x40, 0x55, 0x55, 0x55, 0x55, 0x05, 0x00, 0x00, 0x50, 0x55, 0x55,
    0x55, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00,
  },
  { // cloudy
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x54, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x55,
    0x55, 0x01, 0x00, 0x00, 0x00, 0x00, 0x55, 0x55, 0x15, 0x00, 0x00, 0x00, 0x00, 0x55, 0x55, 0x55,
    0x01, 0x00, 0x00, 0x00, 0x55, 0x55, 0x55, 0x05, 0x00, 0x00, 0x50, 0x54, 0x55, 0x55, 0x15, 0x00,
    0x00, 0x54, 0x55, 0x55, 0x55, 0x55, 0x01, 0x00, 0x54, 0x55, 0x55, 0x55, 0x55, 0x05, 0x00, 0x54,
    0x55, 0x55, 0x55, 0x55, 0x15, 0x00, 0x50, 0x55, 0x55, 0x55, 0x55, 0x55, 0x00, 0x40, 0x55, 0x55,
    0x55, 0x55, 0x55, 0x00, 0x00, 0x55, 0x55, 0x55, 0x55, 0x55, 0x01, 0x00, 0x55, 0x55, 0x55, 0x55,
    0x55, 0x15, 0x00, 0x54, 0x55, 0x55, 0x55, 0x55, 0x55, 0x00, 0x54, 0x55, 0x55, 0x55, 0x55, 0x55,
    0x05, 0x50, 0x55, 0x55, 0x55, 0x55, 0x55, 0x15, 0x40, 0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x00,
    0x55, 0x55, 0x55, 0x55, 0x55, 0x55, 0x01, 0x50, 0x55, 0x55, 0x55, 0x55, 0x55, 0x01, 0x00, 0x55,
    0x55, 0x55, 0x55, 0x55, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00,
  },
  { // fog
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x54, 0x55, 0x55,
    0x55, 0x55, 0x00, 0x00, 0x54, 0x55, 0x55, 0x55, 0x55, 0x05, 0x00, 0x40, 0x55, 0x55, 0x55, 0x55,
    0x15, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0x55,
    0x55, 0x55, 0x55, 0x15, 0x00, 0x00, 0x55, 0x55, 0x55, 0x55, 0x55, 0x01, 0x00, 0x54, 0x55, 0x55,
    0x55, 0x55, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x40, 0x55, 0x55, 0x55, 0x55, 0x15, 0x00, 0x40, 0x55, 0x55, 0x55, 0x55, 0x55, 0x00,
    0x00, 0x54, 0x55, 0x55, 0x55, 0x55, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00,
  },
  { // rain
    0x00, 0x00, 0x00, 0x40, 0x55, 0x01, 0x00, 0x00, 0x00, 0x00, 0x50, 0x55, 0x15, 0x00, 0x00, 0x00,
    0x00, 0x50, 0x55, 0x55, 0x01, 0x00, 0x00, 0x00, 0x40, 0x55, 0x55, 0x15, 0x00, 0x00, 0x00, 0x44,
    0x55, 0x55, 0x55, 0x00, 0x00, 0x40, 0x55, 0x55, 0x55, 0x55, 0x05, 0x00, 0x00, 0x55, 0x55, 0x55,
    0x55, 0x15, 0x00, 0x00, 0x55, 0x55, 0x55, 0x55, 0x55, 0x00, 0x00, 0x54, 0x55, 0x55, 0x55, 0x55,
    0x00, 0x00, 0x50, 0x55, 0x55, 0x55, 0x55, 0x01, 0x00, 0x40, 0x55, 0x55, 0x55, 0x55, 0x05, 0x00,
    0x40, 0x55, 0x55, 0x55, 0x55, 0x55, 0x00, 0x40, 0x55, 0x55, 0x55, 0x55, 0x55, 0x05, 0x00, 0x55,
    0x55, 0x55, 0x55, 0x55, 0x15, 0x00, 0x54, 0x55, 0x55, 0x55, 0x55, 0x55, 0x00, 0x50, 0x55, 0x55,
    0x55, 0x55, 0x55, 0x01, 0x00, 0x55, 0x55, 0x55, 0x55, 0x55, 0x01, 0x00, 0x50, 0x55, 0x55, 0x55,
    0x55, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x28, 0x80, 0x0A, 0xA0, 0x00, 0x00,
    0x00, 0xA0, 0x00, 0x0A, 0xA0, 0x02, 0x00, 0x00, 0xA0, 0x00, 0x2A, 0x80, 0x02, 0x00, 0x00, 0xA0,
    0x02, 0x28, 0x80, 0x0A, 0x00, 0x00, 0x80, 0x02, 0xA8, 0x00, 0x0A, 0x00, 0x00, 0x80, 0x0A, 0xA0,
    0x00, 0x2A, 0x00, 0x00, 0x00, 0x0A, 0xA0, 0x02, 0x28, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00,
    0x00, 0x00, 0x00,
  },
  { // snow
    0x00, 0x00, 0x00, 0x40, 0x55, 0x01, 0x00, 0x00, 0x00, 0x00, 0x50, 0x55, 0x15, 0x00, 0x00, 0x00,
    0x00, 0x50, 0x55, 0x55, 0x01, 0x00, 0x00, 0x00, 0x40, 0x55, 0x55, 0x15, 0x00, 0x00, 0x00, 0x44,
    0x55, 0x55, 0x55, 0x00, 0x00, 0x40, 0x55, 0x55, 0x55, 0x55, 0x05, 0x00, 0x00, 0x55, 0x55, 0x55,
    0x55, 0x15, 0x00, 0x00, 0x55, 0x55, 0x55, 0x55, 0x55, 0x00, 0x00, 0x54, 0x55, 0x55, 0x55, 0x55,
    0x00, 0x00, 0x50, 0x55, 0x55, 0x55, 0x55, 0x01, 0x00, 0x40, 0x55, 0x55, 0x55, 0x55, 0x05, 0x00,
    0x40, 0x55, 0x55, 0x55, 0x55, 0x55, 0x00, 0x40, 0x55, 0x55, 0x55, 0x55, 0x55, 0x05, 0x00, 0x55,
    0x55, 0x55, 0x55, 0x55, 0x15, 0x00, 0x54, 0x55, 0x55, 0x55, 0x55, 0x55, 0x00, 0x50, 0x55, 0x55,
    0x55, 0x55, 0x55, 0x01, 0x00, 0x55, 0x55, 0x55, 0x55, 0x55, 0x01, 0x00, 0x50, 0x55, 0x55, 0x55,
    0x55, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x0A, 0x80, 0x0A, 0x80, 0x0A, 0x00,
    0x80, 0x2A, 0x00, 0x2A, 0x00, 0x2A, 0x00, 0x00, 0xA8, 0x00, 0xA8, 0x00, 0xA8, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x02, 0x80, 0x02, 0x00, 0x00, 0x00, 0x00, 0x2A,
    0x00, 0x2A, 0x00, 0x00, 0x00, 0x00, 0xA8, 0x00, 0xA8, 0x00, 0x00, 0x00, 0x00, 0xA0, 0x00, 0x80,
    0x00, 0x00, 0x00,
  },
  { // storm
    0x00, 0x00, 0x00, 0x50, 0x55, 0x05, 0x00, 0x00, 0x00, 0x00, 0x50, 0x55, 0x55, 0x00, 0x00, 0x00,
    0x00, 0x50, 0x55, 0x55, 0x05, 0x00, 0x00, 0x00, 0x40, 0x55, 0x55, 0x15, 0x00, 0x00, 0x40, 0x55,
    0x55, 0x55, 0x55, 0x01, 0x00, 0x40, 0x55, 0x55, 0x55, 0x55, 0x05, 0x00, 0x40, 0x55, 0x55, 0x55,
    0x55, 0x15, 0x00, 0x00, 0x55, 0x55, 0x55, 0x55, 0x55, 0x00, 0x00, 0x54, 0x55, 0x55, 0x55, 0x55,
    0x00, 0x00, 0x50, 0x55, 0x55, 0x55, 0x55, 0x01, 0x00, 0x50, 0x55, 0x55, 0x55, 0x55, 0x15, 0x00,
    0x40, 0x55, 0x55, 0x55, 0x55, 0x55, 0x00, 0x40, 0x55, 0x55, 0x55, 0x00, 0x55, 0x05, 0x00, 0x55,
    0x55, 0x15, 0x00, 0x50, 0x15, 0x00, 0x54, 0x55, 0x15, 0x80, 0x42, 0x55, 0x00, 0x40, 0x55, 0x55,
    0xA0, 0x0A, 0x55, 0x00, 0x00, 0x54, 0x55, 0x80, 0x0A, 0x54, 0x00, 0x00, 0x00, 0x55, 0x80, 0x2A,
    0x14, 0x00, 0x00, 0x00, 0x00, 0x80, 0x2A, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0xAA, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0xAA, 0xAA, 0x00, 0x00, 0x00, 0x00, 0x00, 0xAA, 0xAA, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0xAA, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xA8, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0xA0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xA0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00,
  },
};
#endif

// Whole-sky kinds take the tint entire; a cloud is never coloured, so
// partly and storm colour only what is marked: the sun, the bolt.
// The pixels of one value in an n-square set, into box r: a run along a row
// is one rectangle. 1:1 when r is n square, stretched as draw_bits does
// otherwise (rounded, so a symmetric sky stays symmetric).
static void draw_sky(GContext *ctx, GRect r, const uint8_t *p, int n, int v) {
  for (int y = 0; y < n; y++) {
    const int y0 = r.origin.y + (2 * y * r.size.h + n) / (2 * n);
    const int y1 = r.origin.y + (2 * (y + 1) * r.size.h + n) / (2 * n);
    for (int x = 0; x < n;) {
      const int i = y * n + x;
      if (((p[i >> 2] >> ((i & 3) * 2)) & 3) != v) { x++; continue; }
      int e = x + 1;
      while (e < n && ((p[(y * n + e) >> 2] >> (((y * n + e) & 3) * 2)) & 3) == v) e++;
      const int x0 = r.origin.x + (2 * x * r.size.w + n) / (2 * n);
      const int x1 = r.origin.x + (2 * e * r.size.w + n) / (2 * n);
      graphics_fill_rect(ctx, GRect(x0, y0, x1 > x0 ? x1 - x0 : 1, y1 > y0 ? y1 - y0 : 1), 0, GCornerNone);
      x = e;
    }
  }
}

// The largest set no bigger than the box, centred in it, so it lands 1:1; a
// box smaller than every set stretches the smallest. The sun is tinted whole;
// every other sky keeps its grey and tints only its sun, bolt or what falls.
static void icon_weather(GContext *ctx, GRect r, int code, GColor base, GColor tint) {
  const int k = wx_kind(code);
  const int box = r.size.w < r.size.h ? r.size.w : r.size.h;
  const uint8_t *p = SKY_10[k];
  int n = 10;
#if defined(LARGE)
  if (box >= 29) { p = SKY_29[k]; n = 29; } else if (box >= 14) { p = SKY_14[k]; n = 14; }
#elif defined(SKY_144)
  if (box >= 21) { p = SKY_21[k]; n = 21; }
#endif
  const GRect g = n <= box ? GRect(r.origin.x + (r.size.w - n) / 2, r.origin.y + (r.size.h - n) / 2, n, n) : r;
  graphics_context_set_fill_color(ctx, k == WX_SUN ? tint : base);
  draw_sky(ctx, g, p, n, 1);
  graphics_context_set_fill_color(ctx, tint);
  draw_sky(ctx, g, p, n, 2);
}

// The caption for the same sky, when the modules are captioned.
static const char *wx_caption(int code) {
  static const char *const words[7] = {
    "SUNNY", "PARTLY", "CLOUDY", "FOG", "RAIN", "SNOW", "STORM" };
  return words[wx_kind(code)];
}

// --------------------------------------------------------------- schedule

typedef struct {
  int remaining;      // minutes until the next departure
  int secs;           // seconds until it, within the final minute
  int next_h, next_m; // clock time of that departure
  int period;         // minutes from the departure before it, for the rail
  bool is_now, is_boarding, is_final;
} Schedule;

// A departure remaining minutes off, at at_min past midnight.
static Schedule schedule_in(int remaining, int at_min, int second, int period) {
  Schedule s;
  s.remaining = remaining;
  s.secs = 60 - second;
  s.next_h = (at_min / 60) % 24;
  s.next_m = at_min % 60;
  s.period = period;
  s.is_now = (remaining == 0);
  s.is_boarding = (remaining > 0 && remaining <= THRESHOLD);
  // The last minute, counted in seconds — the one place the face moves.
  s.is_final = s_set.final_seconds && remaining == 1;
  return s;
}

// The countdown everywhere: a departure every headway, from the offset.
static Schedule schedule_for(int hour, int minute, int second) {
  const int hw = s_set.headway;
  const int remaining = ((s_set.offset - minute) % hw + hw) % hw;
  return schedule_in(remaining, hour * 60 + minute + remaining, second, hw);
}

// The same, counted to one departure at epoch `at` rather than the headway.
static Schedule schedule_until(const struct tm *t, time_t now, time_t at) {
  const time_t midnight = now - (t->tm_hour * 3600 + t->tm_min * 60 + t->tm_sec);
  const int at_min = (int)((at - midnight) / 60), now_min = t->tm_hour * 60 + t->tm_min;
  return schedule_in(at_min > now_min ? at_min - now_min : 0, at_min, t->tm_sec, s_set.headway);
}

// What the countdown counts to now. At the hub, the timetable's next pulse
// as the phone said it, the rail draining from the one before; a stop's
// departure after a flick there, away from the hub; else the headway, as
// set for the countdown everywhere, or at the hub when the phone has said
// no pulse. One copy for its three callers: none of them is under the text
// engine, so its frame costs nothing there.
static Schedule schedule_now(const struct tm *t, time_t now) __attribute__((noinline));
static Schedule schedule_now(const struct tm *t, time_t now) {
  const int now_min = t->tm_hour * 60 + t->tm_min;
  if (transit_fresh(now) && s_tr.state == 1) {
    const int next = transit_next(s_tr.h, H_MAX, now_min);
    if (next >= 0) {
      const int ago = transit_ago(s_tr.h, H_MAX, now_min, 24 * 60);
      return schedule_in(next, now_min + next, t->tm_sec, ago > 0 ? ago + next : s_set.headway);
    }
  } else {
    const int i = cd_current(now);
    if (i >= 0) return schedule_until(t, now, s_cd.d[i].at);
  }
  return schedule_for(t->tm_hour, t->tm_min, t->tm_sec);
}

static bool use_24h(void) {
  switch (s_set.time_fmt) {
    case TIME_FMT_12H: return false;
    case TIME_FMT_24H: return true;
    default: return clock_is_24h_style();
  }
}

static int display_hour(int h) {
  if (use_24h()) return h;
  int r = h % 12;
  return r == 0 ? 12 : r;
}

// ------------------------------------------------------------------ render

// Theme: the face is inverted by default. Auto follows the night window.
static bool is_night(int hour) {
  const int a = s_set.night_start, b = s_set.night_end;
  return (a <= b) ? (hour >= a && hour < b) : (hour >= a || hour < b);
}

static bool dark_now(int hour) {
  switch (s_set.theme) {
    case THEME_LIGHT: return false;
    case THEME_AUTO:  return is_night(hour);
    default:          return true;
  }
}

static GColor s_ground, s_ink, s_dim;

static void theme_apply(int hour) {
  if (dark_now(hour)) {
    s_ground = GColorBlack;
    s_ink = GColorWhite;
    s_dim = PBL_IF_COLOR_ELSE(GColorLightGray, GColorWhite);
  } else {
    s_ground = GColorWhite;
    s_ink = GColorBlack;
    s_dim = PBL_IF_COLOR_ELSE(GColorDarkGray, GColorBlack);
  }
}

// The accent is a user colour, snapped to the Pebble 64. One-bit builds have
// no accent to give, so it becomes ink, as the design's mono note asks.
static GColor accent(void) {
#ifdef PBL_COLOR
  return GColorFromHEX(s_set.accent);
#else
  return s_ink;
#endif
}

// Text laid over a filled block: pick whichever of ink/ground reads on it.
static GColor on_fill(GColor fill) {
#ifdef PBL_COLOR
  const int lum = fill.r * 77 + fill.g * 151 + fill.b * 28;   // channels are 0..3
  return lum > (3 * 256) / 2 ? GColorBlack : GColorWhite;
#else
  return gcolor_equal(fill, GColorWhite) ? GColorBlack : GColorWhite;
#endif
}

#ifndef PBL_ROUND
// The 7 1/2 and 22 1/2 minute ticks read lighter than the half-hour tick.
static void draw_soft_tick(GContext *ctx, int16_t x0, int16_t x1, int16_t y) {
#ifdef PBL_COLOR
  graphics_context_set_stroke_color(ctx, s_dim);
  graphics_draw_line(ctx, GPoint(x0, y), GPoint(x1, y));
#else
  graphics_context_set_stroke_color(ctx, s_ink);
  for (int16_t x = x0; x <= x1; x += 2) {
    graphics_draw_pixel(ctx, GPoint(x, y));
  }
#endif
}
#endif

#ifdef PBL_ROUND
// On the round screen the edge is an arc: the half of the rim away from the
// wrist, from the top of the screen round to its foot. Angles are in degrees
// from the top along that arc, whichever way the wrist turns it.
#define ARC_W 13        // the rail; its inner hairline is a further ARC_LINE
#define ARC_LINE 2
static void draw_arc(GContext *ctx, GColor c, int inset, int width, int32_t from, int32_t to) {
  if (to <= from) return;
  graphics_context_set_fill_color(ctx, c);
  graphics_fill_radial(ctx, GRect(inset, inset, s_w - 2 * inset, s_w - 2 * inset), GOvalScaleModeFitCircle, width,
                       s_set.wrist_right ? TRIG_MAX_ANGLE - to : from, s_set.wrist_right ? TRIG_MAX_ANGLE - from : to);
}
#define ARC_DEG(d) (TRIG_MAX_ANGLE * (d) / 360)
static void draw_rail(GContext *ctx, const Schedule *sch, int16_t h) {
  (void)h;
  const int32_t half = TRIG_MAX_ANGLE / 2;
  draw_arc(ctx, s_ink, ARC_W, ARC_LINE, 0, half);
  // Drains as the headway runs out: full just after a departure, empty at zero.
  int32_t fill = half * sch->remaining / sch->period;
  if (fill > half) fill = half;
  draw_arc(ctx, accent(), 0, ARC_W, half - fill, half);
  draw_arc(ctx, s_dim, 0, ARC_W, ARC_DEG(45) - ARC_DEG(1) / 2, ARC_DEG(45) + ARC_DEG(1) / 2);
  draw_arc(ctx, s_ink, 0, ARC_W, ARC_DEG(90) - ARC_DEG(1) / 2, ARC_DEG(90) + ARC_DEG(1) / 2);
  draw_arc(ctx, s_dim, 0, ARC_W, ARC_DEG(135) - ARC_DEG(1) / 2, ARC_DEG(135) + ARC_DEG(1) / 2);
}
#else
static void draw_rail(GContext *ctx, const Schedule *sch, int16_t h) {
  const int rail_w = sc(RAIL_W), border = sc(RAIL_BORDER);
  const int16_t rx = mapx(s_w - rail_w, rail_w);           // rail column
  const int16_t bx = mapx(s_w - rail_w - border, border);  // its inner hairline

  graphics_context_set_fill_color(ctx, s_ink);
  graphics_fill_rect(ctx, GRect(bx, 0, border, h), 0, GCornerNone);

  // Drains as the headway runs out: full just after a departure, empty at zero.
  int fill = (sch->remaining * h + sch->period / 2) / sch->period;
  if (fill > h) fill = h;
  if (fill > 0) {
    graphics_context_set_fill_color(ctx, accent());
    graphics_fill_rect(ctx, GRect(rx, h - fill, rail_w, fill), 0, GCornerNone);
  }

  const int16_t x0 = rx, x1 = rx + rail_w - 1;
  draw_soft_tick(ctx, x0, x1, h / 4);
  graphics_context_set_fill_color(ctx, s_ink);
  graphics_fill_rect(ctx, GRect(x0, h / 2, rail_w, sc(RAIL_BORDER)), 0, GCornerNone);
  draw_soft_tick(ctx, x0, x1, (h * 3) / 4);
}

#endif

// Away from the hub the rail is only a hairline, and only through a flick.
static bool s_quiet_face;   // the plain face is up, so its hairline shows
// Milliseconds since the flick.
static int32_t since_flick(void) {
  time_t now_s; uint16_t now_ms;
  time_ms(&now_s, &now_ms);
  return (int32_t)(now_s - s_sv.t0_s) * 1000 + now_ms - s_sv.t0_ms;
}
// How much of the hairline is left, in ten-thousandths, or -1 with no flick.
static int32_t line_left(void) {
  if (!s_sv.lit || !s_sv.draining) return -1;
  const int32_t t = since_flick();
  if (t >= s_sv.end_at) return 0;
  if (t <= s_sv.seg_at) return s_sv.seg_f;
  return (int32_t)s_sv.seg_f * (s_sv.end_at - t) / (s_sv.end_at - s_sv.seg_at);
}
#ifndef PBL_PLATFORM_APLITE
static void draw_hairline(GContext *ctx, int16_t h) {
  const int border = sc(RAIL_BORDER);
  graphics_context_set_fill_color(ctx, s_ink);
  // Only a flick draws it: the line is the answer's time, full at the
  // flick, shortening from the foot, gone as the answer goes. At rest the
  // edge is bare; a line there with nothing to count reads as a gap. It runs
  // down the rail's column, near its outer end, clear of the centred face.
  const int32_t left = line_left();
  if (left <= 0) return;
#ifdef PBL_ROUND
  draw_arc(ctx, s_ink, 3, 2, 0, TRIG_MAX_ANGLE / 2 * left / 10000);
  (void)h; (void)border;
  return;
#endif
  h = (int16_t)((int32_t)h * left / 10000);
  graphics_fill_rect(ctx, GRect(mapx(s_w - border - sc(2), border), 0, border, h), 0, GCornerNone);
}
#endif

// A module is a caption over a value, as the design draws them — BPM 72,
// STEPS 4.8K, BATT 64%. Weather captions with the sky itself — CLOUDY 12° —
// since the condition says more than the unit. The captions can be swapped
// for icons.
typedef struct {
  bool present;
  char value[8];
  const char *caption;
  uint8_t kind;
  int extra;            // battery percent / weather code
  bool charging;        // a battery on the charger: a bolt beside the icon
  bool big;             // weather as a large icon and temperature, no caption
  char hl[2][6];        // the high and low module's figures, "18" and "6"
  int16_t hl_dx;        // where its L column starts
} Module;

static bool module_read(uint8_t kind, Module *m) {
  m->big = kind == MODULE_WEATHER_BIG;
  if (m->big || kind == MODULE_WEATHER_WIDE) kind = MODULE_WEATHER;
  // Today's high and low, once the phone has said: H over L, no caption.
  if (kind == MODULE_HILO) {
    if (!s_wx.valid || s_wx.hi == WX_NOHL) return false;
    m->kind = kind;
    m->value[0] = 0;
    snprintf(m->hl[0], sizeof(m->hl[0]), "%d", s_wx.hi);
    snprintf(m->hl[1], sizeof(m->hl[1]), "%d", s_wx.lo);
    return true;
  }
  m->kind = kind;
  m->extra = 0;
  switch (kind) {
    case MODULE_HR: {
#ifdef PBL_HEALTH
      const HealthServiceAccessibilityMask ok =
          health_service_metric_accessible(HealthMetricHeartRateBPM,
                                           time(NULL) - 60 * 60, time(NULL));
      if (ok & HealthServiceAccessibilityMaskAvailable) {
        const int bpm = (int)health_service_peek_current_value(HealthMetricHeartRateBPM);
        if (bpm > 0) {
          snprintf(m->value, sizeof(m->value), "%d", bpm);
          m->caption = "BPM";
          return true;
        }
      }
#endif
      return false;
    }
    case MODULE_STEPS: {
#ifdef PBL_HEALTH
      const HealthServiceAccessibilityMask ok =
          health_service_metric_accessible(HealthMetricStepCount,
                                           time_start_of_today(), time(NULL));
      if (ok & HealthServiceAccessibilityMaskAvailable) {
        const int st = (int)health_service_sum_today(HealthMetricStepCount);
        if (st >= 1000) snprintf(m->value, sizeof(m->value), "%d.%dK", st / 1000, (st % 1000) / 100);
        else snprintf(m->value, sizeof(m->value), "%d", st);
        m->caption = "STEPS";
        return true;
      }
#endif
      return false;
    }
    case MODULE_BATTERY: {
      const BatteryChargeState b = battery_state_service_peek();
      snprintf(m->value, sizeof(m->value), "%d%%", b.charge_percent);
      m->caption = (b.is_charging || b.is_plugged) ? "CHG" : "BATT";
      m->extra = b.charge_percent;
      return true;
    }
    case MODULE_WEATHER: {
      if (!s_wx.valid) return false;
      snprintf(m->value, sizeof(m->value), m->big ? "%d" : "%d\u00B0", s_wx.temp);
      m->caption = wx_caption(s_wx.code);
      m->extra = s_wx.code;
      return true;
    }
    default: return false;
  }
}

static bool module_uses_icon(const Module *m) {
  (void)m;
  return s_set.mod_icons != MOD_ICONS_OFF;
}

static int module_icon_w(const Module *m, int icon) {
  switch (m->kind) {
    case MODULE_BATTERY: return icon * 8 / 5 + (m->charging ? icon / 2 + sc(2) : 0);
    case MODULE_STEPS:   return icon;
    default:             return icon;
  }
}

// Colour where it says something: the heart red, the battery by its charge,
// the sky in its own colour. Steps stay in the caption grey, and so does
// every cloud. One-bit watches have only the grey.
static GColor module_tint(const Module *m) {
#ifdef PBL_COLOR
  if (s_set.mod_icons != MOD_ICONS_COLOUR) return s_dim;
  switch (m->kind) {
    case MODULE_HR:      return GColorFromHEX(0xFF0055);
#ifdef LARGE
    // The Time 2's fuel gauge counts single percents: amber at a tenth, red
    // at a twentieth.
    case MODULE_BATTERY: return GColorFromHEX(m->extra > 10 ? 0x00AA55 : m->extra > 5 ? 0xFFAA00 : 0xFF0000);
#else
    // The Time counts in tens, so there is no 5 to see: red at a tenth.
    case MODULE_BATTERY: return GColorFromHEX(m->extra > 10 ? 0x00AA55 : 0xFF0000);
#endif
    case MODULE_WEATHER:
      switch (wx_kind(m->extra)) {
        // Yellow on the dark ground, where it glows; orange on the light,
        // where yellow would vanish into the white.
        case WX_SUN: case WX_PARTLY: case WX_STORM:
          return gcolor_equal(s_ground, GColorBlack) ? GColorFromHEX(0xFFFF00) : GColorFromHEX(0xFF5500);
        case WX_RAIN: return GColorFromHEX(0x55AAFF);
        case WX_SNOW: return GColorFromHEX(0x00AAFF);
        default: return s_dim;
      }
    default: return s_dim;
  }
#else
  (void)m;
  return s_dim;
#endif
}

static void module_draw_icon(GContext *ctx, const Module *m, GRect box) {
  const GColor tint = module_tint(m);
  switch (m->kind) {
#ifdef PBL_HEALTH
    case MODULE_HR:      graphics_context_set_fill_color(ctx, tint); icon_heart(ctx, box); break;
    case MODULE_STEPS:   icon_steps(ctx, box); break;
#endif
    case MODULE_BATTERY:
      if (m->charging) {
        // The battery as ever, then the bolt after its nub: yellow on the
        // dark ground and orange on the light, as the sun is, grey where the
        // icons are.
        const int bw = box.size.h * 8 / 5, lw = box.size.h / 2;
        icon_battery(ctx, GRect(box.origin.x, box.origin.y, bw, box.size.h), m->extra, tint);
        graphics_context_set_fill_color(ctx, s_set.mod_icons == MOD_ICONS_COLOUR
            ? PBL_IF_COLOR_ELSE(gcolor_equal(s_ground, GColorWhite) ? GColorFromHEX(0xFF5500) : GColorFromHEX(0xFFFF00), s_dim) : s_dim);
        draw_bits(ctx, GRect(box.origin.x + bw + sc(2), box.origin.y, lw, box.size.h), BOLT, 5, 10);
      } else {
        icon_battery(ctx, box, m->extra, tint);
      }
      break;
    case MODULE_WEATHER: icon_weather(ctx, box, m->extra, s_dim, tint); break;
    default: break;
  }
}

// The row sits on the wrist side of the band the design leaves open, so a
// sleeve covers it before the countdown or the rail. Laid out into static
// storage, then painted from it.
static struct {
  Module m[MODULE_COUNT];
  int n, widths[MODULE_COUNT], x0, y, label_h, lgap, gap, icon, total;
  Metrics m_cap, m_val, m_big;
  GFont f_val, f_cap;
  int big_s, big_ring, big_nw, big_uw, big_cw;   // the large weather's icon square, degree ring, figures', unit's and ring column's widths
} s_md;

static void layout_modules(GFont f_val, GFont f_cap, int c_start, int avail_w,
                           int band_top, int band_bot) __attribute__((noinline));
static void layout_modules(GFont f_val, GFont f_cap, int c_start, int avail_w,
                           int band_top, int band_bot) {
  s_md.n = 0;
  // The battery shows itself only when it's worth a glance: on the charger,
  // or at BATT_LOW percent or less, the same on every watch. It takes the
  // slot of heart rate, then steps, then an empty slot, unless a slot already
  // shows it. Weather keeps its place. Otherwise the slot is the wearer's.
  int charger = -1;
  const BatteryChargeState bs = battery_state_service_peek();
  if (bs.is_plugged || bs.is_charging || bs.charge_percent <= BATT_LOW) {
    static const uint8_t give[] = { MODULE_HR, MODULE_STEPS, MODULE_NONE };
    bool shown = false;
    for (int j = 0; j < MODULE_COUNT; j++) if (s_set.mod[j] == MODULE_BATTERY) shown = true;
    for (int g = 0; !shown && charger < 0 && g < 3; g++)
      for (int j = 0; charger < 0 && j < MODULE_COUNT; j++) if (s_set.mod[j] == give[g]) charger = j;
  }
  for (int i = 0; i < MODULE_COUNT; i++) {
    uint8_t kind = i == charger ? MODULE_BATTERY : s_set.mod[i];
    if (kind == MODULE_NONE) continue;
    if (module_read(kind, &s_md.m[s_md.n])) {
      s_md.m[s_md.n].charging = kind == MODULE_BATTERY && (bs.is_plugged || bs.is_charging);
      s_md.n++;
      continue;
    }
    // No heart-rate sensor, or no reading yet: the slot shows steps, unless
    // they have a slot of their own. Never the battery at whatever charge
    // it has: a battery that appears reads as a warning, and is one only low.
    if (kind != MODULE_HR) continue;
    bool steps = false;
    for (int j = 0; j < MODULE_COUNT; j++) if (s_set.mod[j] == MODULE_STEPS) steps = true;
    if (!steps && module_read(MODULE_STEPS, &s_md.m[s_md.n])) s_md.n++;
  }
  if (s_md.n == 0) return;

  s_md.f_val = f_val; s_md.f_cap = f_cap;
  s_md.m_val = barlow_metrics(measure("88", f_val).h);
  s_md.icon = s_md.m_val.cap;                 // an icon reads as one cap tall
  // Captions are laid out from the measured box, not an estimated cap: the
  // box bounds the glyph whatever the font's metrics turn out to be. An icon
  // fills its box where a caption's box carries slack, so it gets a wider
  // gap to the value.
  const bool icons = s_set.mod_icons != MOD_ICONS_OFF;
  s_md.m_cap = barlow_metrics(measure("BPM", f_cap).h);
  // The value line sits where the captions put it whichever labels are on:
  // an icon is taller than a caption and stands up into the band's air
  // rather than push the numbers down.
  s_md.label_h = s_md.m_cap.cap;
  s_md.lgap = icons ? sc(MOD_ICON_GAP) : sc(MOD_LABEL_GAP);
  s_md.gap = sc(MOD_GAP);

  // The large weather: an icon as tall as the countdown's smaller figures,
  // then the figures, then a ring for the degree, which those figures lack.
  s_md.m_big = barlow_metrics(measure("88", s_f_count_s).h);
  s_md.big_s = s_md.m_big.cap;
  s_md.big_ring = s_md.m_big.cap / 4;
  int tallest = 0;

  // Widths first: the row is dropped whole if it cannot fit the band.
  int total = 0;
  for (int i = 0; i < s_md.n; i++) {
    if (s_md.m[i].big) {
      s_md.big_nw = run_w(s_md.m[i].value, s_f_count_s, true, 0);
      // Under the ring, small, the unit: F or C.
      s_md.big_uw = run_w(s_set.imperial ? "F" : "C", f_cap, false, 0);
      s_md.big_cw = s_md.big_ring > s_md.big_uw ? s_md.big_ring : s_md.big_uw;
      const int w = s_md.big_s + sc(MOD_BIG_GAP) + s_md.big_nw + sc(2) + s_md.big_cw;
      s_md.widths[i] = w;
      total += w + (i ? s_md.gap : 0);
      tallest = s_md.m_big.cap;
      continue;
    }
    if (s_md.m[i].kind == MODULE_HILO) {
      // Two columns in the modules' own grammar: H over the high, L over the low.
      int c0 = run_w(s_md.m[i].hl[0], f_val, true, 0), c1 = run_w(s_md.m[i].hl[1], f_val, true, 0);
      const int ch = run_w("H", f_cap, false, TRACK), cl = run_w("L", f_cap, false, TRACK);
      if (ch > c0) c0 = ch;
      if (cl > c1) c1 = cl;
      s_md.m[i].hl_dx = (int16_t)(c0 + s_md.gap);   // as far apart as two modules
      s_md.widths[i] = s_md.m[i].hl_dx + c1;
      total += s_md.widths[i] + (i ? s_md.gap : 0);
      continue;
    }
    int w = run_w(s_md.m[i].value, f_val, true, 0);
    if (module_uses_icon(&s_md.m[i])) {
      const int iw = module_icon_w(&s_md.m[i], s_md.icon);
      if (iw > w) w = iw;
    } else {
      const int cw = run_w(s_md.m[i].caption, f_cap, false, TRACK);
      if (cw > w) w = cw;
    }
    s_md.widths[i] = w;
    total += w + (i ? s_md.gap : 0);
  }
  while (s_md.n > 1 && total > avail_w) { s_md.n--; total -= s_md.widths[s_md.n] + s_md.gap; }
  if (total > avail_w) { s_md.n = 0; return; }

  const int row_h = s_md.label_h + s_md.lgap + s_md.m_val.cap;
  // A timeline peek squeezes the band to nothing. The modules are the lowest
  // zone in the design's ranking, so they go first rather than crowd the
  // countdown — the same order a sleeve would take them in.
  if (band_bot - band_top < (row_h > tallest ? row_h : tallest)) { s_md.n = 0; return; }
  // Centred, then the design's 4px padding-top nudges it down by half that.
  s_md.y = (band_top + band_bot) / 2 - row_h / 2 + sc(1);
  s_md.x0 = c_start;
  s_md.total = total;
}

// How far the row may run past the outer edge: a degree sign ending it hangs
// there, as a mark in a margin does, since it's air to the eye and the 12
// would otherwise read as set in from the date and time beside it. Only on
// the left wrist, where the value's end is the outer edge.
static int modules_hang(void) __attribute__((noinline));
static int modules_hang(void) {
  if (s_set.wrist_right || !s_md.n) return 0;
  const Module *m = &s_md.m[s_md.n - 1];
  if (m->kind != MODULE_WEATHER || m->big || !module_uses_icon(m)) return 0;   // a caption (PARTLY) may be the wider
  return measure("\u00B0", s_md.f_val).w;
}

static void paint_modules(void) __attribute__((noinline));
static void paint_modules(void) {
  int x = s_md.x0;
  const int base = s_md.y + s_md.label_h + s_md.lgap + s_md.m_val.cap;   // the values' baseline
  for (int i = 0; i < s_md.n; i++) {
    const Module *m = &s_md.m[i];
    if (m->kind == MODULE_HILO) {
      const int cy = s_md.y + s_md.label_h - s_md.m_cap.cap - s_md.m_cap.bearing, vy = s_md.y + s_md.label_h + s_md.lgap - s_md.m_val.bearing;
      graphics_context_set_text_color(s_ctx, s_dim);
      draw_run("H", s_md.f_cap, x, cy, false, TRACK);
      draw_run("L", s_md.f_cap, x + m->hl_dx, cy, false, TRACK);
      graphics_context_set_text_color(s_ctx, s_ink);
      draw_run(m->hl[0], s_md.f_val, x, vy, true, 0);
      draw_run(m->hl[1], s_md.f_val, x + m->hl_dx, vy, true, 0);
      x += s_md.widths[i] + s_md.gap;
      continue;
    }
    if (m->big) {
      // Icon, figures and ring all stand on the values' baseline.
      const int S = s_md.big_s, tx = x + S + sc(MOD_BIG_GAP), nw = s_md.big_nw;
      graphics_context_set_fill_color(s_ctx, s_dim);
      graphics_context_set_stroke_color(s_ctx, s_dim);
      module_draw_icon(s_ctx, m, GRect(mapx(x, S), base - S, S, S));
      // The ring follows the figures on screen whichever wrist: mirrored, the
      // figures move left by its width so it fits between them and the icon.
      const int d = s_md.big_ring, cw = s_md.big_cw, sx = mapx(tx, nw) - (s_set.wrist_right ? sc(2) + cw : 0);
      const int cx = sx + nw + sc(2), rx = cx + (cw - d) / 2;
      graphics_context_set_text_color(s_ctx, s_ink);
      draw_run_s(m->value, s_f_count_s, sx, base - s_md.m_big.cap - s_md.m_big.bearing, true, 0);
      graphics_context_set_stroke_color(s_ctx, s_ink);
      graphics_context_set_stroke_width(s_ctx, d >= 6 ? 2 : 1);
      graphics_draw_circle(s_ctx, GPoint(rx + d / 2, base - s_md.m_big.cap + d / 2), d / 2);
      graphics_context_set_stroke_width(s_ctx, 1);
      graphics_context_set_text_color(s_ctx, s_dim);
      draw_run_s(s_set.imperial ? "F" : "C", s_md.f_cap, cx + (cw - s_md.big_uw) / 2,
                 base - s_md.m_big.cap + d + sc(3) - s_md.m_cap.bearing, false, 0);
      x += s_md.widths[i] + s_md.gap;
      continue;
    }
    if (module_uses_icon(m)) {
      graphics_context_set_fill_color(s_ctx, s_dim);
      graphics_context_set_stroke_color(s_ctx, s_dim);
      const int iw = module_icon_w(m, s_md.icon);
      module_draw_icon(s_ctx, m, GRect(mapx(x, iw), s_md.y + s_md.label_h - s_md.icon, iw, s_md.icon));
    } else {
      graphics_context_set_text_color(s_ctx, s_dim);
      draw_run(m->caption, s_md.f_cap, x, s_md.y + s_md.label_h - s_md.m_cap.cap - s_md.m_cap.bearing, false, TRACK);
    }
    graphics_context_set_text_color(s_ctx, s_ink);
    draw_run(m->value, s_md.f_val, x, s_md.y + s_md.label_h + s_md.lgap - s_md.m_val.bearing, true, 0);
    x += s_md.widths[i] + s_md.gap;
  }
}

typedef struct { int start, end, top, bot; } Frame;   // the content box, in logical x
#ifdef PBL_ROUND
// A circle is a different width at every height, so each row has a box of its
// own: the time's, the band's, and the foot's for the countdown and the date.
// Set by face_update, clear of the arc where there is one.
static Frame s_fr_band, s_fr_foot;
// Where a line at y, h tall, ends at the outer edge: just inside the arc.
static int row_end(const Frame *fr, int y, int h) {
  (void)fr;
  const int d = y + h / 2 - s_w / 2, q = 112 * 112 - d * d;
  int r = 0;
  while ((r + 1) * (r + 1) <= q) r++;
  const int x = s_w / 2 + r - 6;
  return x < 231 ? x : 231;
}
#else
#define row_end(fr, y, h) ((fr)->end)
#endif

// ---- the lines over the countdown, at a stop and at the hub. Text right to
// the outer edge, a badge for each route; laid out into storage, painted from
// it, so little sits beneath the text renderer.
#ifdef LARGE
#define BADGE_H 19
#define BADGE_MIN 18
#define BADGE_PAD 6
#define BADGE_GAP 4     // 2 and 5, not 25
#define TO_GAP 2        // a badge row to the block below it
#define LINE_GAP 8      // between the lines of small text
#else
#define BADGE_H 14
#define BADGE_MIN 12
#define BADGE_PAD 4
#define BADGE_GAP 4
#define TO_GAP 1
#define LINE_GAP 6
#endif
#ifdef PBL_PLATFORM_APLITE
#define LN_MAX 7
#define BD_MAX 4
#else
#define LN_MAX 8
#define BD_MAX 6
#endif
static struct {
  int n, nb;
  struct { const char *t; GFont f; int16_t x, y; bool dim; } l[LN_MAX];   // x, y on the screen
  struct { char t[10]; int16_t x, y, w, gx, gy; uint8_t col; } b[BD_MAX];
  char to[2][25], num[2][8], name[24], note[16], alt[28], day[10], clock[10];
} s_ln;
static int cap_of(GFont f) { return barlow_metrics(measure("8", f).h).cap; }
// A line of text ending at the logical x end, its capitals' top at y.
static int line_put(const char *t, GFont f, int end, int y, bool dim) __attribute__((noinline));
static int line_put(const char *t, GFont f, int end, int y, bool dim) {
  const int w = run_w(t, f, false, 0);
  if (s_ln.n < LN_MAX && t[0]) {
    s_ln.l[s_ln.n].t = t; s_ln.l[s_ln.n].f = f; s_ln.l[s_ln.n].dim = dim;
    s_ln.l[s_ln.n].x = mapx(end - w, w);
    s_ln.l[s_ln.n].y = y - barlow_metrics(measure("8", f).h).bearing;
    s_ln.n++;
  }
  return end - w;
}
// A route's badge ending at end; returns where it starts.
static int badge_put(const char *t, int len, uint8_t col, int end, int y) __attribute__((noinline));
static int badge_put(const char *t, int len, uint8_t col, int end, int y) {
  if (s_ln.nb >= BD_MAX) return end;
  const int k = s_ln.nb++;
  if (len > (int)sizeof(s_ln.b[k].t) - 1) len = sizeof(s_ln.b[k].t) - 1;
  memcpy(s_ln.b[k].t, t, len); s_ln.b[k].t[len] = 0;
  const Metrics m = barlow_metrics(measure("8", s_f_badge).h);
  const int gw = run_w(s_ln.b[k].t, s_f_badge, false, 0), w = gw + BADGE_PAD > BADGE_MIN ? gw + BADGE_PAD : BADGE_MIN;
  s_ln.b[k].w = w; s_ln.b[k].y = y; s_ln.b[k].col = col;
  s_ln.b[k].x = mapx(end - w, w);
  s_ln.b[k].gx = s_ln.b[k].x + (w - gw + 1) / 2;
  s_ln.b[k].gy = y + (BADGE_H - m.cap) / 2 - m.bearing;
  return end - w;
}
static void paint_lines(void) __attribute__((noinline));
static void paint_lines(void) {
  for (int i = 0; i < s_ln.nb; i++) {
    const GColor fill = PBL_IF_COLOR_ELSE((GColor){ .argb = s_ln.b[i].col }, s_ink);
    graphics_context_set_fill_color(s_ctx, fill);
    graphics_fill_rect(s_ctx, GRect(s_ln.b[i].x, s_ln.b[i].y, s_ln.b[i].w, BADGE_H), 0, GCornerNone);
    graphics_context_set_text_color(s_ctx, on_fill(fill));
    draw_run_s(s_ln.b[i].t, s_f_badge, s_ln.b[i].gx, s_ln.b[i].gy, false, 0);
  }
  for (int i = 0; i < s_ln.n; i++) {
    graphics_context_set_text_color(s_ctx, s_ln.l[i].dim ? s_dim : s_ink);
    draw_run_s(s_ln.l[i].t, s_ln.l[i].f, s_ln.l[i].x, s_ln.l[i].y, false, 0);
  }
}
// Cut to the room a word at a time from the end, never within a word unless
// it's the only one.
static void fit(char *s, GFont f, int room) __attribute__((noinline));
static void fit(char *s, GFont f, int room) {
  while (s[0] && run_w(s, f, false, 0) > room) {
    char *e = find_last(s, ' ');
    if (!e) e = s + strlen(s) - 1;
    *e = 0;
    while (e > s && (e[-1] == ' ' || e[-1] == '&' || e[-1] == ',' || e[-1] == '-')) *--e = 0;
  }
}

// ---- the second countdown: routes that leave the hub together on their own
// timetable, at the outer end of the band the modules share.
#define CHIP 10
static struct {
  bool show; int w, gap;
  bool late;                // a loop is still at its bay past its time
  char min[12], at[12];
} s_gb;
#ifndef PBL_PLATFORM_APLITE   // short of room: always without
static bool s_gb_short;     // LATE without its time, which would cost a module
#endif

// The loops the phone last saw at their bay past their time: the minute each
// was due, TR_NONE for none. Good for a minute and a half, so with no news
// the row goes back to the next departure.
#define LATE_HOLD 90
static struct { uint16_t due[2]; time_t at; } s_lt = { { TR_NONE, TR_NONE }, 0 };
static int late_by(int i, int now_min) {   // minutes, or -1
  return time(NULL) - s_lt.at < LATE_HOLD ? transit_ago(&s_lt.due[i], 1, now_min, BOARD_WAIT) : -1;
}

// The departure's clock time, without its A or P: the next half hour needs
// no telling which.
static void gb_clock(char *out, size_t n, int minute) {
  const int h = (minute / 60) % 24, mm = minute % 60;
  snprintf(out, n, "%d:%02d", use_24h() ? h : display_hour(h), mm);
}

// At the outer end: the departure's clock time and the two badges, and under
// them its minutes, in the modules' figures. val_y is the figures' top.
static void layout_gb(int c_start, int avail_w, int val_y, int now_min, int now_sec) __attribute__((noinline));
static void layout_gb(int c_start, int avail_w, int val_y, int now_min, int now_sec) {
  s_gb.show = false;
  s_ln.n = s_ln.nb = 0;
  const int g = transit_next(s_tr.g, TR_MAX, now_min), b = transit_next(s_tr.b, TR_MAX, now_min);
  const int lg = late_by(0, now_min), lb = late_by(1, now_min);
  s_gb.late = lg > 0 || lb > 0;
  if (g < 0 && b < 0 && !s_gb.late) return;
  const int next = g < 0 ? b : b < 0 ? g : g < b ? g : b;
  // A minute apart they leave together; further, only the sooner is this time's.
  bool has_g = g >= 0 && g <= next + 1, has_b = b >= 0 && b <= next + 1;
  s_gb.at[0] = 0;
  if (s_gb.late) {
    // Past its time and still at its bay: that, not the next one, is the
    // bus the wearer sees. Two that were due apart share no time.
    has_g = lg > 0; has_b = lb > 0;
#ifndef PBL_PLATFORM_APLITE
    const int ago = lg > lb ? lg : lb, apart = has_g && has_b ? lg - lb : 0;
    if (!s_gb_short && apart >= -1 && apart <= 1) {
      gb_clock(s_gb.at, sizeof(s_gb.at), now_min - ago + 1440);
      strcat(s_gb.at, " ");
    }
#endif
    strcat(s_gb.at, "LATE");
    strcpy(s_gb.min, "STILL HERE");
  } else {
    if (next == 0) strcpy(s_gb.min, "NOW");
    else if (next == 1 && s_set.final_seconds) snprintf(s_gb.min, sizeof(s_gb.min), "%d SEC", 60 - now_sec);   // the last minute, in seconds
    else snprintf(s_gb.min, sizeof(s_gb.min), "%d MIN", next);
    if (next) gb_clock(s_gb.at, sizeof(s_gb.at), now_min + next);
  }
  const Frame fr = { c_start, c_start + avail_w, 0, 0 };
  (void)fr;
  const int y = val_y - sc(4) - BADGE_H;
  int x = row_end(&fr, y, BADGE_H);
  const int end = x;
  if (has_b) x = badge_put("B", 1, GColorFromHEX(0x5BB6EB).argb, x, y) - sc(2);
  if (has_g) x = badge_put("G", 1, GColorFromHEX(0x94CB49).argb, x, y) - sc(2);
  x -= sc(1);
  const int ty = y + (BADGE_H - cap_of(s_f_to)) / 2;
  if (s_gb.at[0]) x = line_put(s_gb.at, s_f_to, x, ty, true);
  const int vx = line_put(s_gb.min, s_f_mod, row_end(&fr, val_y, 11), val_y, false);
  if (vx < x) x = vx;
  s_gb.w = end - x;
  s_gb.gap = sc(MOD_GAP);
  if (s_gb.w > avail_w) { s_ln.n = s_ln.nb = 0; return; }
  s_gb.show = true;
}

// The band's row: the second countdown at the hub, then the modules beside
// it. A late loop's time gives way before a module does.
static void layout_mods(const Frame *fr, int band_top, int band_bot) __attribute__((noinline));
static void layout_mods(const Frame *fr, int band_top, int band_bot) {
  layout_modules(s_f_mod, s_f_cap, fr->start, fr->end - fr->start - (s_gb.show ? s_gb.w + s_gb.gap : 0), band_top, band_bot);
}
static void layout_band(const Frame *fr, bool at_hub, int band_top, int band_bot, const struct tm *t) __attribute__((noinline));
static void layout_band(const Frame *fr, bool at_hub, int band_top, int band_bot, const struct tm *t) {
  s_gb.show = false;
  if (!at_hub) { layout_mods(fr, band_top, band_bot); return; }
  const int now_min = t->tm_hour * 60 + t->tm_min, w = fr->end - fr->start;
  const int val_y = band_bot - sc(3) - cap_of(s_f_mod);
  if (val_y - sc(4) - BADGE_H < band_top - sc(2)) { s_ln.n = s_ln.nb = 0; layout_mods(fr, band_top, band_bot); return; }
#ifdef PBL_PLATFORM_APLITE
  layout_gb(fr->start, w, val_y, now_min, t->tm_sec);
  layout_mods(fr, band_top, band_bot);
#else
  int most = -1;
  for (int pass = 0; pass < 3; pass++) {   // short, then in full, then short again if that cost a module
    s_gb_short = pass != 1;
    layout_gb(fr->start, w, val_y, now_min, t->tm_sec);
    layout_mods(fr, band_top, band_bot);
    if (!s_gb.late) break;
    if (pass == 0) most = s_md.n;
    else if (s_gb.show && s_md.n >= most) break;
  }
#endif
  // The modules' figures stand on one line with the second countdown's.
  if (s_md.n && s_gb.show) s_md.y = val_y - s_md.label_h - s_md.lgap;
}

// ---- the quiet face: away from the hub, or outside its hours, there is
// nothing to count down to, so the block goes and the date grows into the
// room it leaves. Still on the wrist side: it is the part you already know.
#define IDLE_DOW_GAP 6
static struct { char dow[8], date[12]; int dow_x, date_x, dow_y, date_y, top; Metrics m; } s_id;
static void layout_idle(const struct tm *t, const Frame *fr) __attribute__((noinline));
static void layout_idle(const struct tm *t, const Frame *fr) {
  // Hung from the outer edge, the number takes the edge: SEP 22, where the
  // normal face's 22 SEP puts it on the wrist edge it hangs from.
  strftime(s_id.dow, sizeof(s_id.dow), "%a", t);
  strftime(s_id.date, sizeof(s_id.date), "%b %d", t);
  for (char *p = s_id.dow; *p; p++) *p = UPPER(*p);
  for (char *p = s_id.date; *p; p++) *p = UPPER(*p);
  s_id.m = barlow_metrics(measure("22 SEP", s_f_bigdate).h);
  s_id.date_y = fr->bot - sc(DATE_PAD_BOT) - s_id.m.cap;
  s_id.dow_y = s_id.date_y - sc(IDLE_DOW_GAP) - s_id.m.cap;
  s_id.top = s_id.dow_y - sc(IDLE_DOW_GAP);   // where the band above ends
  // With no countdown to hold the outer end, the date takes it: the face
  // is read past a sleeve, and the sleeve comes from the wrist side.
  s_id.dow_x = fr->end - run_w(s_id.dow, s_f_bigdate, false, TRACK);
  s_id.date_x = fr->end - run_w(s_id.date, s_f_bigdate, false, TRACK);
}
static void paint_idle(void) __attribute__((noinline));
static void paint_idle(void) {
  graphics_context_set_text_color(s_ctx, s_ink);
  draw_run(s_id.dow, s_f_bigdate, s_id.dow_x, s_id.dow_y - s_id.m.bearing, false, TRACK);
  graphics_context_set_text_color(s_ctx, s_dim);
  draw_run(s_id.date, s_f_bigdate, s_id.date_x, s_id.date_y - s_id.m.bearing, false, TRACK);
}

// ---- what the hub's answer is written with: the way a departure is
// written, and the line for the stop, hung from the outer edge.
#define SV_ROW_H 15
#define SV_LINE_GAP 3      // the stop line's air below the time
#define SV_ROWS_GAP 5      // between the stop line and the first row
// A departure comes as minutes past midnight and is written the way the
// watch tells time: 5:13P, or 17:13 on a 24-hour watch.
#ifdef HAS_WAVE
static int s_now_min;   // set each frame, so a board can tell a due bus
static void sv_clock(char *out, size_t n, const char *tok) {
  const int m = atoi(tok), h = (m / 60) % 24, mm = m % 60;
  // The minute a bus is due, and the minute after, read NOW: a bus that
  // should be here is the one thing a board must not hide.
  if (m <= s_now_min && m >= s_now_min - 1) { strncpy(out, "NOW", n); out[n - 1] = 0; return; }
  // The minute before reads 1 MIN, as the countdown says it: the bus isn't
  // here yet, and a clock time a minute off takes working out.
  if (m == s_now_min + 1) { strncpy(out, "1 MIN", n); out[n - 1] = 0; return; }
  if (use_24h()) snprintf(out, n, "%d:%02d", h, mm);
  else snprintf(out, n, "%d:%02d%c", display_hour(h), mm, h < 12 ? 'A' : 'P');
}
// NOW, or 1 MIN: words, not a clock time.
static bool sv_is_now(const char *t) { return t[0] == 'N' || t[1] == ' '; }
// NOW is set in the label font, which has the letters; a time in the board's.
static GFont sv_font(const char *t) { return sv_is_now(t) ? s_f_label : s_f_board; }
#endif

// On the light theme grey text at this size loses its strokes, so the stop
// line is ink with a hairline of light grey beneath it; on one-bit watches
// the hairline is dotted. On the dark theme light grey reads as it is.
#ifdef HAS_WAVE
static void draw_stop_rule(int x0, int x1, int y) {
  if (x1 <= x0) return;
#ifdef PBL_COLOR
  graphics_context_set_fill_color(s_ctx, GColorLightGray);
  graphics_fill_rect(s_ctx, GRect(x0, y, x1 - x0, 1), 0, GCornerNone);
#else
  graphics_context_set_fill_color(s_ctx, s_ink);
  for (int x = x0; x < x1; x += 2) graphics_fill_rect(s_ctx, GRect(x, y, 1, 1), 0, GCornerNone);
#endif
}
static struct {
  int head_y, dist_w, stop_x, rule_y;
  char dist[10], stop[24];
  Metrics m_lab, m_val, m_bad;
} s_svl;
#endif
#if defined(HAS_WAVE) || defined(PBL_COLOR)
static bool light_theme(void) { return gcolor_equal(s_ground, GColorWhite); }
#endif

// AWAY, since 60 M or 0.2 MI alone reads as minutes.
static void format_dist(char *out, size_t n, int metres) {
  if (s_set.imperial) {
    const int ft = metres * 328 / 100;
    if (ft < 1000) snprintf(out, n, "%d FT AWAY", ft);
    else snprintf(out, n, "%d.%d MI AWAY", ft / 5280, (ft % 5280) * 10 / 5280);
  } else {
    if (metres < 1000) snprintf(out, n, "%d M AWAY", metres);
    else snprintf(out, n, "%d.%d KM AWAY", metres / 1000, (metres % 1000) / 100);
  }
}

// A stop's name cut down to the room there is: a word at a time from the
// end, so it never stops mid-word, and a glyph at a time only when one word
// alone is too wide. Inlined, so the text renderer is no deeper for it.
#ifdef HAS_WAVE
static inline __attribute__((always_inline)) void fit_name(char *s, GFont f, int room) {
  while (s[0] && run_w(s, f, false, TRACK) > room) {
    char *e = find_last(s, ' ');
    if (!e) e = s + strlen(s) - 1;
    *e = 0;
    while (e > s && e[-1] == ' ') *--e = 0;
  }
}
#endif

#define SV_BADGE_GAP 5     // badge to the first time
// A live time's mark: a small broadcast arc in the accent, the sign transit
// apps give a predicted time, beside the time or above a hub badge. A time
// without it is the timetable's. Fills only, so no deeper than its caller.
static const char *const LIVE_ARC[5] = { "XXX..", "...X.", "XX..X", "..X.X", "X.X.X" };
#define LIVE_W 5
static void paint_live_mark(int x, int y) __attribute__((noinline));
static void paint_live_mark(int x, int y) {
  graphics_context_set_fill_color(s_ctx, accent());
  for (int j = 0; j < 5; j++)
    for (int i = 0; i < 5; i++)
      if (LIVE_ARC[j][i] == 'X') graphics_fill_rect(s_ctx, GRect(x + i, y + j, 1, 1), 0, GCornerNone);
}

#ifdef HAS_WAVE
// The hub's stop line: its name hung from the outer edge and, after the
// day's last bus, the day at the wrist end. Inlined into the layout.
static inline __attribute__((always_inline)) void layout_board_head(const Frame *fr) {
  s_svl.m_lab = s_m_cap;
  s_svl.m_val = barlow_metrics(measure("8", s_f_board).h);
  s_svl.m_bad = barlow_metrics(measure("8", s_f_label).h);
  s_svl.dist_w = 0;
  const char *word = find(s_wave[0].when, ' ');
  if (word && word[1]) {
    strncpy(s_svl.dist, word + 1, sizeof(s_svl.dist) - 1); s_svl.dist[sizeof(s_svl.dist) - 1] = 0;
    s_svl.dist_w = run_w(s_svl.dist, s_f_cap, false, TRACK);
  }
  // The stop's name gives way to the day, a word at a time.
  strncpy(s_svl.stop, s_sv.stop, sizeof(s_svl.stop) - 1); s_svl.stop[sizeof(s_svl.stop) - 1] = 0;
  fit_name(s_svl.stop, s_f_cap, fr->end - fr->start - (s_svl.dist_w ? s_svl.dist_w + sc(6) : 0));
  s_svl.stop_x = fr->end - run_w(s_svl.stop, s_f_cap, false, TRACK);
}

static inline __attribute__((always_inline)) void paint_board_head(int fr_start) {
  graphics_context_set_text_color(s_ctx, light_theme() ? s_ink : s_dim);
  draw_run(s_svl.stop, s_f_cap, s_svl.stop_x, s_svl.head_y, false, TRACK);
  if (light_theme()) {
    const int w = run_w(s_svl.stop, s_f_cap, false, TRACK);
    draw_stop_rule(mapx(s_svl.stop_x, w), mapx(s_svl.stop_x, w) + w, s_svl.rule_y);
  }
  if (s_svl.dist_w) {
    graphics_context_set_text_color(s_ctx, s_ink);
    draw_run(s_svl.dist, s_f_cap, fr_start, s_svl.head_y, false, TRACK);
  }
}
#endif

#ifdef HAS_WAVE
// ---- the hub's answer: departures by time. At the transit centre a dozen
// routes leave on the same minute, so a row a route would show three of them
// and repeat the countdown. Instead a line a departure minute, hung from the
// outer edge: the time in the board's column there, and every route leaving
// then as a badge beside it, in route order, wrapping under the badges when
// a wave is wider than the line. Each line mirrors as one unit. The small
// date gives its room to a fourth line: the :30 wave wraps to two, and the
// bus after it, or a late one, still shows.
#define WV_GAP 2     // between badges
#define WV_LINES 4
static struct {
  int n, t_x;
  struct { int y, x, w, glyph_y, text_y, wave, first, count; char t[8]; } l[WV_LINES];
  int16_t bx[WV_LINES][WV_MAX];   // logical x of each badge on its line
  uint8_t bw[WV_LINES][WV_MAX], gdx[WV_LINES][WV_MAX];
} s_wl;

static void layout_wave(const Frame *fr, int band_top) __attribute__((noinline));
static void layout_wave(const Frame *fr, int band_top) {
  layout_board_head(fr);
  const int band_bot = fr->bot - sc(DATE_PAD_BOT);
  const int badge_h = sc(CHIP), pad = sc(2), gap = sc(WV_GAP);
  const int line_h = s_svl.m_lab.cap + sc(SV_ROWS_GAP);
  int rows = WV_LINES;
  while (rows > 0 && sc(SV_LINE_GAP) + line_h + (rows - 1) * sc(SV_ROW_H) + badge_h > band_bot - band_top - sc(2)) rows--;
  // One time column for every line, as the board's.
  char tb[8];
  int W = 0;
  for (int i = 0; i < s_sv.n; i++) {
    if (!IS_DIGIT((int)s_wave[i].when[0])) continue;
    sv_clock(tb, sizeof(tb), s_wave[i].when);
    const int w = run_w(tb, sv_font(tb), false, 0);
    if (w > W) W = w;
  }
  s_wl.t_x = fr->end - W;
  s_wl.n = 0;
  for (int i = 0; i < s_sv.n && s_wl.n < rows; i++) {
    const WaveLine *w = &s_wave[i];
    // A line with no time has the time's column too.
    const bool timed = IS_DIGIT((int)w->when[0]);
    const int bend = timed ? s_wl.t_x - sc(SV_BADGE_GAP) : fr->end, room = bend - fr->start;
    for (int j = 0; j < w->n && s_wl.n < rows;) {
      const int k = s_wl.n;
      s_wl.l[k].wave = i; s_wl.l[k].first = j; s_wl.l[k].count = 0; s_wl.l[k].t[0] = 0;
      if (j == 0 && timed) sv_clock(s_wl.l[k].t, sizeof(s_wl.l[k].t), w->when);
      int used = 0;
      for (int c = j; c < w->n; c++) {
        // A badge as the board sizes it: square for one glyph, growing past.
        const int gw = run_w(w->lab[c], s_f_label, false, 0);
        const int bw = gw + 2 * pad < badge_h ? badge_h : gw + 2 * pad + 1;
        const int need = used + (used ? gap : 0) + bw;
        if (need > room && s_wl.l[k].count) break;
        s_wl.bw[k][s_wl.l[k].count] = bw;
        s_wl.gdx[k][s_wl.l[k].count] = (bw - gw + 1) / 2;
        s_wl.bx[k][s_wl.l[k].count] = used + (used ? gap : 0);   // from the line's start, set below
        used = need;
        s_wl.l[k].count++;
      }
      // The badges end at one x before the times, the line's start is its first badge.
      s_wl.l[k].x = bend - used;
      s_wl.l[k].w = fr->end - s_wl.l[k].x;
      for (int c = 0; c < s_wl.l[k].count; c++) s_wl.bx[k][c] += s_wl.l[k].x;
      j += s_wl.l[k].count;
      s_wl.n++;
    }
  }
  const int used = sc(SV_LINE_GAP) + line_h + (s_wl.n ? (s_wl.n - 1) * sc(SV_ROW_H) + badge_h : 0);
  const int top = band_top + (band_bot - band_top - used) / 2;
  s_svl.head_y = top + sc(SV_LINE_GAP) - s_svl.m_lab.bearing;
  s_svl.rule_y = top + sc(SV_LINE_GAP) + s_svl.m_lab.cap + sc(2);
  int y = top + sc(SV_LINE_GAP) + line_h;
  for (int k = 0; k < s_wl.n; k++) {
    s_wl.l[k].y = y;
    s_wl.l[k].glyph_y = y + (badge_h - s_svl.m_bad.cap) / 2 - s_svl.m_bad.bearing;
    s_wl.l[k].text_y = y + (badge_h + s_svl.m_bad.cap) / 2 - s_svl.m_val.cap - s_svl.m_val.bearing;
    y += sc(SV_ROW_H);
  }
}

static void paint_wave(int fr_start) __attribute__((noinline));
static void paint_wave(int fr_start) {
  paint_board_head(fr_start);
  const int badge_h = sc(CHIP);
  for (int k = 0; k < s_wl.n; k++) {
    const WaveLine *w = &s_wave[s_wl.l[k].wave];
    const int rx = mapx(s_wl.l[k].x, s_wl.l[k].w);   // the line, placed once, read rightwards
    for (int c = 0; c < s_wl.l[k].count; c++) {
      const int b = s_wl.l[k].first + c;
      const bool live = (w->live >> b) & 1;
      const int x = rx + (s_wl.bx[k][c] - s_wl.l[k].x);
      const GColor fill = PBL_IF_COLOR_ELSE(GColorFromHEX(w->col[b]), s_ink);
      if ((w->away >> b) & 1) {
        // Its bus isn't in at its bay yet: the badge hollow and grey, the
        // route grey too. Colour is kept for the buses that are here, so a
        // board in colour reads as buses at their bays and nothing else.
        graphics_context_set_stroke_color(s_ctx, s_dim);
        graphics_draw_round_rect(s_ctx, GRect(x, s_wl.l[k].y, s_wl.bw[k][c], badge_h), sc(2));
        graphics_context_set_text_color(s_ctx, s_dim);
      } else {
        graphics_context_set_fill_color(s_ctx, fill);
        graphics_fill_rect(s_ctx, GRect(x, s_wl.l[k].y, s_wl.bw[k][c], badge_h), sc(2), GCornersAll);
        graphics_context_set_text_color(s_ctx, on_fill(fill));
      }
      draw_run_s(w->lab[b], s_f_label, x + s_wl.gdx[k][c], s_wl.l[k].glyph_y, false, 0);
      // The mark sits in the air above the badge's outer corner.
      if (live) paint_live_mark(x + s_wl.bw[k][c] - LIVE_W, s_wl.l[k].y - 5);
    }
    if (s_wl.l[k].t[0]) {
      graphics_context_set_text_color(s_ctx, s_ink);
      draw_run_s(s_wl.l[k].t, sv_font(s_wl.l[k].t), rx + (s_wl.t_x - s_wl.l[k].x), s_wl.l[k].text_y, false, 0);
    }
  }
}
#endif

// ---- rain on its way: within the hour, the quiet face gives it the whole
// band on the wrist side of the modules: RAIN IN over a big 20 MIN, in the
// largest figures that fit, to the nearest five minutes up since the forecast
// comes by the quarter hour. Only when rain is coming; a flick's answer
// takes the place first.
#define SB_GAP 3
#ifdef HAS_RAIN
static struct { bool show; char num[4]; GFont f; int x, y_lab, y_num, x_min, y_min; } s_rn;
static void layout_rain(int band_top, int band_bot, int left, int right) __attribute__((noinline));
static void layout_rain(int band_top, int band_bot, int left, int right) {
  s_rn.show = false;
  const int32_t ahead = s_wx.valid && s_wx.rain_at ? s_wx.rain_at - (int32_t)time(NULL) : -1;
  if (ahead <= 0 || ahead > 60 * 60) return;
  snprintf(s_rn.num, sizeof(s_rn.num), "%d", (int)(((ahead + 59) / 60 + 4) / 5 * 5));
  const Metrics ml = barlow_metrics(measure("RAIN IN", s_f_label).h);
  const int lab_w = run_w("RAIN IN", s_f_label, false, TRACK), min_w = run_w("MIN", s_f_label, false, TRACK);
  const int room_w = right - left - sc(8), room_h = band_bot - band_top;
  const GFont fonts[3] = { s_f_count, s_f_count_s, s_f_bigdate };
  // Each size with MIN on the figures' baseline, then with MIN under them.
  for (int k = 0; k < 6; k++) {
    const GFont f = fonts[k / 2];
    const bool under = k & 1;
    const Metrics mn = barlow_metrics(measure(s_rn.num, f).h);
    const int num_w = run_w(s_rn.num, f, true, 0), gap = sc(SB_GAP) * 2;
    const int row_w = under ? (num_w > min_w ? num_w : min_w) : num_w + sc(LABEL_GAP) + min_w;
    const int h = ml.cap + gap + mn.cap + (under ? gap + ml.cap : 0);
    if ((row_w > lab_w ? row_w : lab_w) > room_w || h > room_h) continue;
    const int top = band_top + (room_h - h) / 2;
    s_rn.f = f;
    s_rn.x = left + sc(8);
    s_rn.y_lab = top - ml.bearing;
    const int num_top = top + ml.cap + gap;
    s_rn.y_num = num_top - mn.bearing;
    s_rn.x_min = under ? s_rn.x : s_rn.x + num_w + sc(LABEL_GAP);
    s_rn.y_min = (under ? num_top + mn.cap + gap : num_top + mn.cap - ml.cap) - ml.bearing;
    s_rn.show = true;
    return;
  }
}
static void paint_rain(void) __attribute__((noinline));
static void paint_rain(void) {
  graphics_context_set_text_color(s_ctx, s_dim);
  draw_run("RAIN IN", s_f_label, s_rn.x, s_rn.y_lab, false, TRACK);
  graphics_context_set_text_color(s_ctx, s_ink);
  draw_run(s_rn.num, s_rn.f, s_rn.x, s_rn.y_num, true, 0);
  draw_run("MIN", s_f_label, s_rn.x_min, s_rn.y_min, false, TRACK);
}
#endif

// ---- zone 03/04: the time, flush to the outer edge so the minute survives
// a cuff that hides the hour.
static struct {
  char hh[4], mm[4];
  int x, y, w, hh_w, colon_w, cgap, band_top;
  GSize z_colon;
  GFont f;
  // Through a flick the seconds stand in the colon's place.
  bool secs;
  char ss[3];
  int ss_dx, s1_y, s2_y;
} s_tm;

// ---- the seconds through a flick: two digits stacked in the colon's place,
// in the accent, a step brighter on the dark ground. The larger date's
// digits are as wide as a colon dot and stand as tall as the pair, so the
// time keeps its width and nothing beneath it moves. A board read against a
// timetable wants to know where in the minute it is.
static void layout_secs(const struct tm *t) __attribute__((noinline));
static void layout_secs(const struct tm *t) {
  snprintf(s_tm.ss, sizeof(s_tm.ss), "%02d", t->tm_sec);
  const Metrics mf = barlow_metrics(measure("0", s_tm.f).h);
  const Metrics ml = barlow_metrics(measure("8", s_f_bigdate).h);
  const int dw = run_w("0", s_f_bigdate, true, 0);
  s_tm.ss_dx = s_tm.hh_w + (s_tm.colon_w - dw + 1) / 2;
  const int mid = s_tm.y + mf.bearing + mf.cap / 2, gap = sc(3);
  s_tm.s1_y = mid - gap / 2 - ml.cap - ml.bearing;
  s_tm.s2_y = mid + (gap + 1) / 2 - ml.bearing;
  s_tm.secs = true;
}

// The content box, inside the rail and the paddings, in logical x.

// Each zone is laid out into static storage by one function and painted by
// another. The painters are what sit beneath the firmware's text renderer,
// and with their numbers in memory rather than in locals their frames stay
// small enough to leave it the stack it needs.


static void layout_time(const struct tm *t, const Frame *fr, GFont f, int margin_top) __attribute__((noinline));
static void layout_time(const struct tm *t, const Frame *fr, GFont f, int margin_top) {
  snprintf(s_tm.hh, sizeof(s_tm.hh), "%02d", display_hour(t->tm_hour));
  snprintf(s_tm.mm, sizeof(s_tm.mm), "%02d", t->tm_min);
  s_tm.f = f;
  const Metrics m = barlow_metrics(measure("0", f).h);
  s_tm.z_colon = measure(":", f);
  s_tm.cgap = sc(COLON_GAP);
  s_tm.hh_w = run_w(s_tm.hh, f, true, 0);
  s_tm.colon_w = s_tm.z_colon.w + 2 * s_tm.cgap;
  s_tm.w = s_tm.hh_w + s_tm.colon_w + run_w(s_tm.mm, f, true, 0);
  s_tm.x = fr->end - s_tm.w;
  // The design's line box sits its digits well below the padding: the cap
  // top lands 18px down at this scale.
  s_tm.y = fr->top + sc(margin_top) - m.bearing;
  // The band the design leaves empty runs from the time's line box down to
  // the top of the countdown block.
  s_tm.band_top = s_tm.y + m.bearing + m.cap + sc(3);
  s_tm.secs = false;
}

// The accent a step brighter on the dark ground, where small digits in the
// cobalt itself sink into the black: each colour channel up one of Pebble's
// four levels. The light ground takes the accent as it is.
static GColor secs_color(void) {
#ifdef PBL_COLOR
  GColor c = accent();
  if (!light_theme()) {
    if (c.r < 3) c.r++;
    if (c.g < 3) c.g++;
    if (c.b < 3) c.b++;
  }
  return c;
#else
  return s_ink;
#endif
}

// The plain face keeps no room for a rail: its time sits centred as it's
// seen, and everything else hangs from the time's outer edge as ever. The
// digits each take a zero's width, drawn from its start, so a narrow last
// digit (10:11) leaves the end of its cell empty: that part isn't counted,
// and the face moves a few pixels as such a minute comes and goes.
static void centre_time(Frame *fr) __attribute__((noinline));
static void centre_time(Frame *fr) {
  if (!s_quiet_face) return;
  const char last[2] = { s_tm.mm[1], 0 };
  const int seen = s_tm.w - (measure("0", s_tm.f).w - measure(last, s_tm.f).w);
  const int px = (s_w - seen) / 2;   // where the time starts on the screen
  s_tm.x = s_set.wrist_right ? s_w - s_tm.w - px : px;
  fr->end = s_set.wrist_right ? s_tm.x + s_tm.w : s_tm.x + seen;
}

static void paint_time(void) __attribute__((noinline));
static void paint_time(void) {
  // The row is mirrored as a whole; hour, colon and minute keep their order.
  const int x = mapx(s_tm.x, s_tm.w);
  graphics_context_set_text_color(s_ctx, s_ink);
  draw_run_s(s_tm.hh, s_tm.f, x, s_tm.y, true, 0);
  draw_run_s(s_tm.mm, s_tm.f, x + s_tm.hh_w + s_tm.colon_w, s_tm.y, true, 0);
  if (s_tm.secs) {
    graphics_context_set_text_color(s_ctx, secs_color());
    char d[2] = { s_tm.ss[0], 0 };
    draw_run_s(d, s_f_bigdate, x + s_tm.ss_dx, s_tm.s1_y, true, 0);
    d[0] = s_tm.ss[1];
    draw_run_s(d, s_f_bigdate, x + s_tm.ss_dx, s_tm.s2_y, true, 0);
    return;
  }
  // The one accent in the time: the design's colon.
  graphics_context_set_text_color(s_ctx, accent());
  s_tx.t = ":"; s_tx.f = s_tm.f; s_tx.mode = GTextOverflowModeWordWrap;
  s_tx.r = GRect(x + s_tm.hh_w + s_tm.cgap, s_tm.y, s_tm.z_colon.w, s_tm.z_colon.h);
  tx_draw();
}

// ---- zone 02: the countdown, and zone 04: weekday and date.
static struct {
  char dow[8], date[12], num[8];
  const char *unit;
  const char *label;          // over the block, at the yard; none elsewhere
  bool bare_block;            // the date alone: the stop's own lines stand where the block would
  int ahead, date_w;          // days to the bus counted to; the date column's width
  bool now, solid, bare;
  GSize z_num;
  Metrics m_min, m_num, m_dow, m_date;
  int num_w, num_row_w, inner_w, inner_x, num_y, label_x, label_y;
  int block_x, block_y, block_w, block_h, date_y, dow_y, top;   // top: where the band above ends
  GFont f_num;
  bool show_date;
} s_bk;

// ---- a stop's lines: its name, a note where there's something to know, and
// for each bus shown where it's going and its badges.
// TO TRANSIT CENTER and its badges, ending at the outer edge, in the room
// from start.
// True when the place lost a word to the room it had.
static bool layout_to(int k, int i, const Frame *fr, int start, int y) __attribute__((noinline));
static bool layout_to(int k, int i, const Frame *fr, int start, int y) {
  const CdRow *d = &s_cd.d[i];
  int x = row_end(fr, y, BADGE_H), nb = 0;
  // The last badge is the outermost, so from the end of the list.
  int at[3];
  const int len = strlen(d->routes);
  at[nb++] = 0;
  for (int c = 0; c < len && nb < 3; c++) if (d->routes[c] == ',') at[nb++] = c + 1;
  for (int b = nb - 1; b >= 0; b--) {
    const int stop = b == nb - 1 ? len : at[b + 1] - 1;
    x = badge_put(d->routes + at[b], stop - at[b], d->col[b], x, y) - (b ? BADGE_GAP : 0);
#ifndef PBL_COLOR
    // Two black badges side by side read as one number: 2 & 5, not 25.
    if (b) x = line_put("&", s_f_to, x + 2, y + (BADGE_H - cap_of(s_f_to)) / 2, false) - 1;
#endif
  }
  x -= sc(2);
  char *to = s_ln.to[k];
  if (!d->to[0]) return false;
  snprintf(to, sizeof(s_ln.to[k]), "TO %s", d->to);
  if (run_w(to, s_f_to, false, 0) > x - start) {
    char *c = find_last(to, ' ');   // no strstr: newlib's costs the Classic a kilobyte
    if (!strcmp(c, " CENTER")) strcpy(c, " CTR");
  }
  if (run_w(to, s_f_to, false, 0) > x - start) memmove(to, to + 3, strlen(to + 3) + 1);   // the TO goes before a word of the place does
  const size_t had = strlen(to);
  fit(to, s_f_to, x - start);
  line_put(to, s_f_to, x, y + (BADGE_H - cap_of(s_f_to)) / 2, false);
  return strlen(to) < had;
}

static const char *const DAYS[7] = { "SUNDAY", "MONDAY", "TUESDAY", "WEDNESDAY", "THURSDAY", "FRIDAY", "SATURDAY" };
// Everything a stop's face has but the modules and, for one bus, the big
// minutes, which are the block's. foot is the content's last row.
static void layout_stop(const struct tm *t, const Frame *fr, const Frame *band, int band_top, int foot) __attribute__((noinline));
static void layout_stop(const struct tm *t, const Frame *fr, const Frame *band, int band_top, int foot) {
  s_ln.n = s_ln.nb = 0;
  // Over the block, and over the date where the block is the shorter: an
  // hour off, the Classic's clock time is.
  const int to_y = (s_bk.show_date && s_bk.dow_y < s_bk.block_y ? s_bk.dow_y - 1 : s_bk.block_y) - TO_GAP - BADGE_H;
  const int cl = cap_of(s_f_label), big = cap_of(s_f_bigdate), note_y = to_y - LINE_GAP - cl, name_y = note_y - LINE_GAP - cl - 1;
  const int date_end = s_bk.show_date ? fr->start + s_bk.date_w + sc(1) : fr->start;
  // The modules: their figures on the note's line, their icons on the name's.
  layout_band(band, false, band_top, to_y, t);
  if (s_md.n) s_md.y = note_y + cl - s_md.m_val.cap + (s_md.m_val.cap - cl) - s_md.label_h - s_md.lgap;
  const int mod_end = s_md.n ? band->start + s_md.total + sc(4) : fr->start;
  // Beside the icons, which are narrower than the figures under them.
  int icons_end = fr->start;
  if (s_md.n && s_set.mod_icons != MOD_ICONS_OFF && !s_md.m[s_md.n - 1].big && s_md.m[s_md.n - 1].kind != MODULE_HILO)
    icons_end = band->start + s_md.total - s_md.widths[s_md.n - 1] + module_icon_w(&s_md.m[s_md.n - 1], s_md.icon) + sc(4);
  else if (s_md.n) icons_end = mod_end;
  // Both ways' rows stand higher: under a timeline peek they take the name's place.
  const int tall = BADGE_H + sc(3) + big, pair_y = foot - 2 * tall - LINE_GAP - 1;
  if (name_y >= band_top - 1 && (s_cd_two < 0 || s_cd.shut || pair_y >= name_y + cl)) {
    memcpy(s_ln.name, s_cd.stop, sizeof(s_ln.name));
    const int end = row_end(fr, name_y, cl);
    fit(s_ln.name, s_f_label, end - icons_end);
    line_put(s_ln.name, s_f_label, end, name_y, true);
  }
  if (s_cd.shut) {
    // Closed, and where to go instead.
    const int y = to_y + sc(2), y2 = y + big + 2 * LINE_GAP + 1;
    line_put("STOP CLOSED", s_f_bigdate, row_end(fr, y, big), y, false);
    if (!s_cd.alt[0] || y2 + cap_of(s_f_to) > foot) return;
    snprintf(s_ln.alt, sizeof(s_ln.alt), "TRY %s", s_cd.alt);
    const int end = row_end(fr, y2, cap_of(s_f_to));
    // Where to go comes before the date, which gives way if it's in its road.
    if (run_w(s_ln.alt, s_f_to, false, 0) > end - date_end) s_bk.show_date = false;
    fit(s_ln.alt, s_f_to, end - (s_bk.show_date ? date_end : fr->start));
    line_put(s_ln.alt, s_f_to, end, y2, false);
    format_dist(s_ln.note, sizeof(s_ln.note), s_cd.dist);
    const int y3 = y2 + cap_of(s_f_to) + LINE_GAP;
    if (y3 + cap_of(s_f_to) > foot + sc(PAD_BOTTOM)) return;
    line_put(s_ln.note, s_f_to, row_end(fr, y3, cap_of(s_f_to)), y3, false);
    return;
  }
  const CdRow *d = &s_cd.d[s_cd_cur];
  if (s_cd_two >= 0) {
    // Both ways, a row and its minutes each.
    for (int k = 0; k < 2; k++) {
      const int i = k ? s_cd_two : s_cd_cur;
      const int y = foot - tall - (k ? 0 : tall + LINE_GAP + 1), ny = y + BADGE_H + sc(3);
      const int n = s_ln.n, nb = s_ln.nb;
      if (layout_to(k, i, fr, k ? date_end : mod_end, y)) {
        // Where it's going comes before the date or the modules beside it.
        if (k) s_bk.show_date = false; else s_md.n = 0;
        s_ln.n = n; s_ln.nb = nb;
        layout_to(k, i, fr, fr->start, y);
      }
      const int m = (int)((s_cd.d[i].at - (s_now - t->tm_sec)) / 60);
      if (m <= 0) strcpy(s_ln.num[k], "NOW"); else snprintf(s_ln.num[k], sizeof(s_ln.num[k]), "%d MIN", m);
      const int x = line_put(s_ln.num[k], s_f_bigdate, row_end(fr, ny, big), ny, false) - sc(4);
      if (!(s_cd.d[i].flags & ROW_LAST)) continue;
      // LAST BUS before its minutes, on their baseline. The lower one is
      // beside the date, which gives way.
      const int lx = line_put(LAST_WORD(&s_cd.d[i]), s_f_to, x, ny + big - cap_of(s_f_to), false);
      if (k && lx < date_end + sc(4)) s_bk.show_date = false;
    }
    return;
  }
  layout_to(0, s_cd_cur, fr, fr->start, to_y);
  // One note, and only when it's news: the last bus, a time that's only the
  // timetable's, how far the stop is.
  s_ln.note[0] = 0;
  if (d->flags & ROW_LAST) strcpy(s_ln.note, LAST_WORD(d));
  else if ((d->flags & ROW_TIMETABLE) && d->at - s_now < 30 * 60) strcpy(s_ln.note, "SCHEDULED");
  else if (s_cd.dist > 0) format_dist(s_ln.note, sizeof(s_ln.note), s_cd.dist);
  if (note_y >= band_top) line_put(s_ln.note, s_f_to, row_end(fr, note_y, cl), note_y - 1, false);
  // Another day's: the day, then the time.
  if (s_bk.bare_block) {
    const time_t at = d->at;
    const int wd = s_bk.ahead == 1 ? -1 : (t->tm_wday + s_bk.ahead) % 7;
    strcpy(s_ln.day, wd < 0 ? "TOMORROW" : DAYS[wd]);
    const struct tm *a = localtime(&at);
    snprintf(s_ln.clock, sizeof(s_ln.clock), use_24h() ? "%d:%02d" : a->tm_hour < 12 ? "%d:%02d AM" : "%d:%02d PM", display_hour(a->tm_hour), a->tm_min);
    const int y2 = foot - big, y1 = y2 - LINE_GAP - big;
    line_put(s_ln.day, s_f_bigdate, row_end(fr, y1, big), y1, false);
    line_put(s_ln.clock, s_f_bigdate, row_end(fr, y2, big), y2, false);
  }
}


static void layout_block(const struct tm *t, const Schedule *sch, const Frame *fr, GFont f_num, int row_gap, bool date) __attribute__((noinline));
static void layout_block(const struct tm *t, const Schedule *sch, const Frame *fr, GFont f_num, int row_gap, bool date) {
  strftime(s_bk.dow, sizeof(s_bk.dow), "%a", t);
  strftime(s_bk.date, sizeof(s_bk.date), "%d %b", t);
  for (char *p = s_bk.dow; *p; p++) *p = UPPER(*p);
  for (char *p = s_bk.date; *p; p++) *p = UPPER(*p);

  s_bk.now = sch->is_now;
  s_bk.solid = sch->is_now || sch->is_boarding;
  s_bk.unit = "MIN";
  // The block is the number and its unit; the departure's clock time is
  // the chips' to say, and the face at the hub is busy enough.
  s_bk.label = NULL;
  if (sch->is_now) {
    strncpy(s_bk.num, "NOW", sizeof(s_bk.num));
  } else {
    if (sch->is_final) {
      snprintf(s_bk.num, sizeof(s_bk.num), "%d", sch->secs);
      s_bk.unit = "SEC";
    } else {
      snprintf(s_bk.num, sizeof(s_bk.num), "%d", sch->remaining);
    }
  }
  s_bk.bare_block = false; s_bk.ahead = 0;
  if (s_cd_shown) {
    if (s_cd.shut || s_cd_cur < 0) s_bk.bare_block = true;
    else {
      const time_t midnight = s_now - (t->tm_hour * 3600 + t->tm_min * 60 + t->tm_sec);
      s_bk.ahead = (int)((s_cd.d[s_cd_cur].at - midnight) / 86400);
      s_bk.bare_block = s_cd_two >= 0 || (s_bk.ahead >= 1 && sch->remaining > CD_CLOCK_MIN);
      // Past the hour the block reads the departure's clock time, a size
      // down, with its AM or PM where the watch says so.
      if (!sch->is_now && sch->remaining > CD_CLOCK_MIN) {
        snprintf(s_bk.num, sizeof(s_bk.num), "%d:%02d", display_hour(sch->next_h), sch->next_m);
        s_bk.unit = use_24h() ? "" : sch->next_h < 12 ? "AM" : "PM";
        if (!s_bk.bare_block) f_num = s_f_count_s;
      }
      if (s_bk.bare_block) { strcpy(s_bk.num, "0"); s_bk.unit = ""; }
    }
    if (s_cd.shut) { strcpy(s_bk.num, "0"); s_bk.unit = ""; }
    if (s_bk.bare_block) s_bk.now = s_bk.solid = false;
  } else if (transit_fresh(s_now) && s_tr.state == 1) {
    // At the hub, who leaves: ROUTES 1-15.
    const int now_min = t->tm_hour * 60 + t->tm_min;
    for (int i = 0; i < H_MAX; i++) {
      if (s_tr.h[i] == TR_NONE || (int)s_tr.h[i] < now_min) continue;
      if (s_tr.which[i] < 2) s_bk.label = s_tr.who[s_tr.which[i]];
      break;
    }
  }

  // At the yard the block is the buses still moving, a label over it; once
  // none are, the minutes since the last stopped, and at fifteen the block
  // goes solid: close the gates.
#ifdef HAS_YARD
  const int out = yard_out();
  if (out >= 0) {
    s_bk.now = s_bk.solid = false;
    if (out == 0) {
      const int32_t since = (int32_t)(s_now - s_yd.end);
      const int ago = (int)(since / 60);
      snprintf(s_bk.num, sizeof(s_bk.num), "%d", ago < 0 ? 0 : ago);
      s_bk.unit = "MIN AGO";
      s_bk.label = "LAST BUS STOPPED";
      s_bk.solid = since >= YARD_GATES;
    } else {
      snprintf(s_bk.num, sizeof(s_bk.num), "%d", out);
      s_bk.unit = out == 1 ? "BUS" : "BUSES";
      s_bk.label = "STILL MOVING";
    }
  }
#endif

  // NOW is set in the countdown face itself, as the design draws it.
  const GFont f_label = s_f_label, f_date = s_f_date;
  s_bk.f_num = f_num; s_bk.show_date = date;
  s_bk.z_num = measure(s_bk.num, f_num);
  // NOW carries no unit, nor a 24-hour clock time.
  const bool bare = s_bk.now || !s_bk.unit[0];
  const int min_w = bare ? 0 : run_w(s_bk.unit, f_label, false, TRACK);
  s_bk.m_min = barlow_metrics(bare ? 0 : measure("8", f_label).h);
  s_bk.m_num = barlow_metrics(s_bk.z_num.h);
  s_bk.m_dow = barlow_metrics(measure(s_bk.dow, f_date).h);
  s_bk.m_date = barlow_metrics(measure(s_bk.date, f_date).h);
  const int dow_w = run_w(s_bk.dow, f_date, false, TRACK);
  const int date_w2 = run_w(s_bk.date, f_date, false, TRACK);

  s_bk.num_w = s_bk.now ? s_bk.z_num.w : run_w(s_bk.num, f_num, true, 0);
  s_bk.num_row_w = s_bk.num_w + (bare ? 0 : sc(LABEL_GAP) + min_w);
  s_bk.bare = bare;
  int inner_w = s_bk.num_row_w;
  const int min_inner = sc(BLOCK_MIN_W) - sc(BLOCK_PAD_IN) - sc(BLOCK_PAD_OUT);
  if (inner_w < min_inner) inner_w = min_inner;

  // The bottom row is a space-between pair and the block must not grow into
  // the weekday/date column. Should a label outgrow the row, the block's own
  // padding gives way first and the normal state keeps the design's spacing.
  int date_w = date ? (dow_w > date_w2 ? dow_w : date_w2) : 0;
  s_bk.date_w = date_w;
  int pad_in, pad_out, over;
  for (int pass = 0;; pass++) {
    const int avail = fr->end - fr->start - date_w - sc(ROW_GAP);
    pad_in = sc(BLOCK_PAD_IN); pad_out = sc(BLOCK_PAD_OUT);
    over = inner_w + pad_in + pad_out - avail;
    if (over > 0) {
      int give = pad_in - sc(BLOCK_PAD_MIN);
      if (give > over) give = over;
      if (give > 0) { pad_in -= give; over -= give; }
    }
    if (over > 0) {
      int give = pad_out - sc(BLOCK_PAD_MIN);
      if (give > over) give = over;
      if (give > 0) { pad_out -= give; over -= give; }
    }
    // A clock time wider than the row takes the date's column: the date is
    // the one thing the block may cover, and only then.
    if (over > 0 && s_bk.show_date && !pass) { s_bk.show_date = false; date_w = 0; continue; }
    break;
  }
  if (over > 0) inner_w -= over;   // last resort: the label overruns

  s_bk.inner_w = inner_w;
  s_bk.block_w = inner_w + pad_in + pad_out;
  (void)row_gap;
  s_bk.block_h = s_bk.m_num.cap + sc(BLOCK_PAD_T) + sc(BLOCK_PAD_B);
  s_bk.block_x = fr->end - s_bk.block_w;
  s_bk.block_y = fr->bot - s_bk.block_h;
  // Label and number are end-aligned within the block. The design puts a
  // full line of air between them: measured with its own font, 15px from
  // the label's baseline to the top of the digits at 288 wide, so seven
  // here. The estimated cap of the label runs a pixel long, hence eight in
  // the constant.
  s_bk.inner_x = s_bk.block_x + pad_in;
  s_bk.num_y = s_bk.block_y + sc(BLOCK_PAD_T);
  // Weekday and date sit on the wrist side: first to disappear.
  s_bk.date_y = fr->bot - sc(DATE_PAD_BOT) - s_bk.m_date.cap;
  s_bk.dow_y = s_bk.date_y - sc(DOW_GAP) - s_bk.m_dow.cap;
  // A label stands over the block, and the band above ends there.
  s_bk.top = s_bk.block_y;
  if (s_bk.label && !s_quiet_face) {
    // Over the block at the outer edge, where a stop's has where it's going.
    const int c = cap_of(s_f_to);
    s_bk.top = s_bk.block_y - TO_GAP - (BADGE_H + c) / 2;
    s_bk.label_y = s_bk.top;
    s_bk.top -= sc(2);
  }
#ifdef HAS_YARD
  else if (s_bk.label) {
    s_bk.label_y = s_bk.num_y - sc(YARD_GAP) - s_m_cap.cap - s_m_cap.bearing;
    s_bk.label_x = fr->end - run_w(s_bk.label, s_f_cap, false, TRACK);
    s_bk.top = s_bk.label_y + s_m_cap.bearing - sc(4);
  }
#endif
}

static void paint_block(int fr_start) __attribute__((noinline));
static void paint_block(int fr_start) {
  if (s_bk.bare_block) goto date;
  if (s_bk.solid) {
    const GColor fill = s_bk.now ? s_ink : accent();
    graphics_context_set_fill_color(s_ctx, fill);
    graphics_fill_rect(s_ctx, GRect(mapx(s_bk.block_x, s_bk.block_w), s_bk.block_y, s_bk.block_w, s_bk.block_h),
                       0, GCornerNone);
    graphics_context_set_text_color(s_ctx, on_fill(fill));
  } else {
    graphics_context_set_text_color(s_ctx, s_ink);
  }
  const int num_x = s_bk.inner_x + s_bk.inner_w - s_bk.num_row_w;
  if (s_bk.now) {
    draw_at(s_bk.num, s_bk.f_num, num_x, s_bk.num_y - s_bk.m_num.bearing, s_bk.z_num);
  } else {
    // One row, mirrored as a whole: the number, then MIN on its baseline.
    const int x = mapx(num_x, s_bk.num_row_w);
    draw_run_s(s_bk.num, s_bk.f_num, x, s_bk.num_y - s_bk.m_num.bearing, true, 0);
    const int unit_y = s_bk.num_y + s_bk.m_num.cap - s_bk.m_min.cap - s_bk.m_min.bearing;
    if (!s_bk.bare && s_bk.unit[0])
      draw_run_s(s_bk.unit, s_f_label, x + s_bk.num_w + sc(LABEL_GAP), unit_y, false, TRACK);
  }
#ifdef HAS_YARD
  if (s_bk.label && s_quiet_face) {
    graphics_context_set_text_color(s_ctx, s_ink);
    draw_run(s_bk.label, s_f_cap, s_bk.label_x, s_bk.label_y, false, TRACK);
  }
#endif
date:
  if (!s_bk.show_date) return;
  graphics_context_set_text_color(s_ctx, s_ink);
  draw_run(s_bk.dow, s_f_date, fr_start, s_bk.dow_y - s_bk.m_dow.bearing, false, TRACK);
  graphics_context_set_text_color(s_ctx, s_dim);
  draw_run(s_bk.date, s_f_date, fr_start, s_bk.date_y - s_bk.m_date.bearing, false, TRACK);
}

// The frame's clock: the README's screenshots pin it at build time.
static time_t face_now(void) { return time(NULL); }

#ifdef PBL_ROUND
// Where each row sits in the circle, measured on it: the arc and its hairline
// keep to the outer 15 pixels, and the plain face, with neither, runs wider.
static void round_frames(Frame *fr, bool peek, bool idle) {
  if (peek) {
    // A timeline peek leaves a dome, 161 px tall and widest at its foot.
    *fr = (Frame){ 60, 180, (idle ? 22 : 32) - sc(TIME_MARGIN_TOP_P), 0 };
    s_fr_band = (Frame){ 26, 222, 0, 0 };
    s_fr_foot = (Frame){ 26, 226, 0, idle ? 156 + sc(DATE_PAD_BOT) : 154 };
  } else {
    *fr = (Frame){ 30, 203, 46 - sc(TIME_MARGIN_TOP), 208 + sc(DATE_PAD_BOT) };   // and the hub's board, under it
    s_fr_band = (Frame){ 24, 231, 0, 0 };
    s_fr_foot = (Frame){ 40, 196, 0, idle ? 214 + sc(DATE_PAD_BOT) : 217 };
  }
}
#define FR_BAND s_fr_band
#define FR_FOOT s_fr_foot
#else
#define FR_BAND fr
#define FR_FOOT fr
#endif

static void face_update(Layer *layer, GContext *ctx) {
  // A timeline peek slides up over the bottom of the watchface — precisely
  // where the countdown and the date sit. Laying out against the
  // unobstructed area keeps the second-most important zone on screen
  // instead of letting the peek bury it.
  static GRect full, b;
  static Schedule sch;
  static struct tm *t;
  static Frame fr;
  static bool at_hub, peek, yard, idle, wave;
  s_ctx = ctx;
  full = layer_get_bounds(layer);
  b = layer_get_unobstructed_bounds(layer);
  s_w = b.size.w;
  peek = b.size.h < full.size.h - sc(8);

  s_now = face_now();
  const time_t now = s_now;
  t = localtime(&now);
  sch = schedule_now(t, now);
#ifdef HAS_WAVE
  s_now_min = t->tm_hour * 60 + t->tm_min;
#endif
  // With the hub known, the countdown is for the hub: at it in its hours the
  // face runs as ever, with the second countdown; anywhere else it is quiet.
  at_hub = transit_fresh(now) && s_tr.state == 1;
  // The countdown is earned by being at the hub. Anywhere else the face is
  // a plain watch — unless the countdown is asked for everywhere.
  // At the yard a flick's answer takes the countdown's place: the count of
  // buses still out in the block, the stop up the road beside the modules.
  // Either way the edge is the hairline, not the rail.
  yard = YARD_ON();
  // A flick at a stop with a bus soon: the countdown for that bus.
  s_cd_cur = (int8_t)cd_current(now);
  s_cd_two = (int8_t)(s_cd_cur >= 0 ? cd_other(s_cd_cur, now) : -1);
  s_cd_shown = !at_hub && !yard && (s_cd_cur >= 0 || (s_cd.shut && s_sv.lit));
  s_glance = s_cd_shown && (s_cd_cur < 0 || !cd_counts(s_cd_cur, now));
  idle = !at_hub && !AT_STOP() && s_set.transit != TRANSIT_CHIPS && !yard;
  s_quiet_face = idle || yard;

  theme_apply(t->tm_hour);
  graphics_context_set_fill_color(ctx, s_ground);
  graphics_fill_rect(ctx, full, 0, GCornerNone);

  // With nothing counting down the edge is the flick's hairline, draining as its answer goes; else the rail.
#ifdef PBL_PLATFORM_APLITE
  if (!s_quiet_face && !s_glance) draw_rail(ctx, &sch, b.size.h);   // no hairline: the seconds in the colon say the flick was heard
#else
  if (s_quiet_face || s_glance) draw_hairline(ctx, b.size.h);
  else draw_rail(ctx, &sch, b.size.h);
#endif

  fr.start = sc(PAD_WRIST);                                       // logical left
  fr.end = s_w - sc(RAIL_W) - sc(RAIL_BORDER) - sc(PAD_GUTTER);   // logical right
  fr.top = sc(PAD_TOP);
  fr.bot = b.size.h - sc(PAD_BOTTOM);
#ifdef PBL_ROUND
  round_frames(&fr, peek, idle);
#endif

#ifdef HAS_WAVE
  wave = s_sv.valid && s_sv.wave && !yard;
#else
  wave = false;
#endif
  if (!wave) {
    // A timeline peek covers the bottom third. The date goes first, the time
    // and the countdown step down, and the modules and the second countdown
    // keep their band, as the design reflows it.
    layout_time(t, &fr, peek ? s_f_time_p : s_f_time, peek ? TIME_MARGIN_TOP_P : TIME_MARGIN_TOP);
    centre_time(&fr);
#ifdef PBL_ROUND
    // The plain face hangs every row from the time's outer edge.
    if (s_quiet_face && !peek) { s_fr_band.end = s_fr_foot.end = fr.end; s_fr_foot.start = 36; }
    else if (s_quiet_face) s_fr_band.end = s_fr_foot.end = fr.end + 20;
#endif
    if (idle) layout_idle(t, &FR_FOOT);
    else if (peek) layout_block(t, &sch, &FR_FOOT, s_f_count_s, BLOCK_ROW_GAP_P, false);
    else {
#ifdef PBL_ROUND
      // Lines over the countdown: it sits a little lower, and the date stays where the circle has room for it.
      if (!yard) FR_FOOT.bot += 12;
      layout_block(t, &sch, &FR_FOOT, s_f_count, BLOCK_ROW_GAP, true);
      if (!yard) { s_bk.date_y -= 12; s_bk.dow_y -= 12; }
#else
      layout_block(t, &sch, &FR_FOOT, s_f_count, BLOCK_ROW_GAP, true);
#endif
    }
    const int band_bot = idle ? s_id.top : s_bk.top;
    if (AT_STOP()) layout_stop(t, &FR_FOOT, &FR_BAND, s_tm.band_top, FR_FOOT.bot - sc(BLOCK_PAD_B));
    else {
      s_ln.n = s_ln.nb = 0;
      layout_band(&FR_BAND, at_hub, s_tm.band_top, band_bot, t);
      if (s_bk.label && at_hub && !peek) line_put(s_bk.label, s_f_to, row_end(&FR_FOOT, s_bk.label_y, 12), s_bk.label_y, false);
    }
    // The quiet face has nothing at the outer end: the modules go there too,
    // in their order, out from under the sleeve.
    if (idle && s_md.n) s_md.x0 = FR_BAND.end - s_md.total + modules_hang();
#ifdef HAS_RAIN
    s_rn.show = false;
    // The rain takes the whole column the modules and the date leave free,
    // from under the time to the date's foot.
    if (idle) {
      int right = s_md.n ? s_md.x0 : FR_BAND.end;
      if (s_id.dow_x < right) right = s_id.dow_x;
      if (s_id.date_x < right) right = s_id.date_x;
      layout_rain(s_tm.band_top, FR_FOOT.bot - sc(DATE_PAD_BOT), FR_FOOT.start - sc(8), right - sc(8));
    }
#endif
    // A flick: the seconds in the colon, on every face, so the gesture is
    // seen to have landed; the countdown keeps its minutes.
    if (s_sv.lit && !s_tm.secs) layout_secs(t);
    paint_time();
    if (idle) paint_idle();
    else paint_block(FR_FOOT.start);
    paint_modules();
    if (!idle && !yard) paint_lines();
#ifdef HAS_RAIN
    if (s_rn.show) paint_rain();
#endif
  }
#ifdef HAS_WAVE
  else {
    layout_time(t, &fr, s_f_time, TIME_MARGIN_TOP);
    centre_time(&fr);
    layout_secs(t);
    paint_time();
    layout_wave(&fr, s_tm.band_top);
    paint_wave(fr.start);
  }
#endif

  // ---- boarding buzz, once on the transition into the solid block: at the
  // hub by default, or wherever the countdown runs.
  const bool buzz = s_set.buzz == BUZZ_ALWAYS || (s_set.buzz == BUZZ_HUB && (at_hub || AT_STOP()));
  if (!s_quiet_face && !s_glance && buzz && sch.remaining == THRESHOLD && s_last_remaining != THRESHOLD
      && !quiet_time_is_active()) {
    vibes_short_pulse();
  }
  s_last_remaining = sch.remaining;
}

// ------------------------------------------------------------------- wiring

// Once a minute, as the design asks, except through the final minute, where
// the countdown is running in seconds.
static bool s_ticking_seconds = false;

static void tick_handler(struct tm *tick_time, TimeUnits units);
static void cd_let_go(void);

static void retune_tick(void) {
  const time_t now = time(NULL);
  struct tm *t = localtime(&now);
  const Schedule s = schedule_now(t, now);
  const int now_min = t->tm_hour * 60 + t->tm_min;
  const bool at_hub = transit_fresh(now) && s_tr.state == 1;
  const bool gb_final = s_set.final_seconds && at_hub
      && (transit_next(s_tr.g, TR_MAX, now_min) == 1 || transit_next(s_tr.b, TR_MAX, now_min) == 1);
  // The last minute counts in seconds only where a countdown shows it: at
  // the hub, at a stop after a flick, or with the countdown everywhere. The
  // plain face has nothing that moves by the second.
  const bool counting = at_hub || cd_current(now) >= 0 || s_set.transit == TRANSIT_CHIPS;
  const bool want = (s.is_final && counting) || s_sv.lit || gb_final;
  if (want == s_ticking_seconds) return;
  tick_timer_service_unsubscribe();
  tick_timer_service_subscribe(want ? SECOND_UNIT : MINUTE_UNIT, tick_handler);
  s_ticking_seconds = want;
}

// ---- near a hub, or with a stop's countdown up, the watch, not a timer, says when the phone should look:
// after a hundred steps, about seventy metres, since it last did. Sitting at
// home by the transit centre costs nothing; walking to it, the countdown is
// on as you arrive. A watch without a step count asks every five minutes.
#define LOOK_STEPS 100
#define LOOK_EVERY (5 * 60)
static int32_t s_look_steps = -1;   // the day's steps at the last look, -1 none yet
static time_t s_look_at;
static int32_t steps_today(void) {
#ifdef PBL_HEALTH
  const time_t now = time(NULL);
  if (health_service_metric_accessible(HealthMetricStepCount, time_start_of_today(), now) & HealthServiceAccessibilityMaskAvailable)
    return (int32_t)health_service_sum_today(HealthMetricStepCount);
#endif
  return -1;
}
static void looked(void) {   // a fix has just been taken, by whoever asked
  s_look_steps = steps_today();
  s_look_at = time(NULL);
}
// One word to the phone, or two; false when the last is still on its way.
static bool tell(uint32_t key, uint32_t also) __attribute__((noinline));
static bool tell(uint32_t key, uint32_t also) {
  DictionaryIterator *out;
  if (app_message_outbox_begin(&out) != APP_MSG_OK) return false;
  dict_write_uint8(out, key, 1);
  if (also) dict_write_uint8(out, also, 1);
  return app_message_outbox_send() == APP_MSG_OK;
}
static bool look_due(void) {
  if ((!s_tr.near && !(s_cd_shown && !s_glance)) || s_set.transit == TRANSIT_OFF) return false;
  const int32_t steps = steps_today();
  return steps >= 0
      ? (s_look_steps < 0 || steps < s_look_steps || steps - s_look_steps >= LOOK_STEPS)
      : time(NULL) - s_look_at >= LOOK_EVERY;
}

#ifdef HAS_YARD
// Through the yard's hour, while the phone last saw the wearer near it, the
// watch asks the phone to look every two minutes: the phone's own timer can
// be held back in the background, a message from the watch wakes it.
// Through the window, so a bus that starts moving again is seen.
#define YARD_EVERY 120
static void yard_ask(void) {
  const time_t now = time(NULL);
  if (!s_yd.near || now < s_yd.from || now >= s_yd.wuntil || now - s_yd_asked < YARD_EVERY) return;
  if (tell(MESSAGE_KEY_YARD, 0)) s_yd_asked = now;
}
#endif

// At the hub, for the ten minutes after a loop was due out, the phone is asked
// each minute whether its bus is still at the bay.
static bool late_due(const struct tm *t) {
  const int now_min = t->tm_hour * 60 + t->tm_min;
  return transit_fresh(time(NULL)) && s_tr.state == 1
      && (transit_prev(s_tr.g, now_min) >= 0 || transit_prev(s_tr.b, now_min) >= 0);
}
// Both asks in one message: a second would find the first still on its way.
static void minute_asks(const struct tm *t) {
  const bool look = look_due(), late = late_due(t);
  if (look || late)
    if (tell(look ? MESSAGE_KEY_LOOK : MESSAGE_KEY_LATE, look && late ? MESSAGE_KEY_LATE : 0) && look) looked();
}

// Where the stop's system has live times, the phone is asked to look again
// at five minutes and at one, so a late bus moves the countdown before it
// reads NOW on an empty road. Twice a bus, and never within two minutes.
static time_t s_cd_checked;
static void cd_check(void) {
  if (!s_cd_shown || s_glance || !s_cd.live_sys) return;
  const time_t now = face_now();
  if (now - s_cd_checked < 120) return;
  struct tm *t = localtime(&now);
  const Schedule s = schedule_now(t, now);
  if (s.remaining != THRESHOLD && s.remaining != 1) return;
  if (tell(MESSAGE_KEY_CD_CHECK, 0)) s_cd_checked = now;
}

static void tick_handler(struct tm *tick_time, TimeUnits units) {
  retune_tick();
  if (units & MINUTE_UNIT) minute_asks(tick_time);
  if (s_cd.n && !s_sv.lit && cd_current(face_now()) < 0) cd_let_go();   // its bus has gone
  cd_check();
#ifdef HAS_YARD
  yard_ask();
#endif
  layer_mark_dirty(s_face);
}

// A setting from the page arrives as the string it was chosen as, but a
// value can also come back as an int, and reading an int as a string gives
// whatever bytes it holds. Take either.
static int tuple_int(const Tuple *tp) {
  return tp->type == TUPLE_CSTRING ? atoi(tp->value->cstring) : (int)tp->value->int32;
}

// The hairline's own clock, only while it drains on the plain face. It wakes
// exactly when the line has a whole step less to show, so every step is the
// same: a pixel at a time while the light is on and a little past, when the
// face is being read; three at a time after that. None once the answer goes.
#define DRAIN_SMOOTH_MS 3500   // the light's few seconds, and a little past them
#define DRAIN_LATE_PX 3
#ifdef PBL_PLATFORM_APLITE
static void drain_start(void) {}
static uint32_t drain_answer(void) { return SV_SHOW_MS; }
#else
static void drain_tick(void *data) {
  (void)data;
  s_sv.drain = NULL;
  const int32_t left = line_left();
  if (left <= 0 || !(s_quiet_face || s_glance)) return;   // the hairline: the plain face's, or a glance's
  layer_mark_dirty(s_face);
  const int32_t h = layer_get_bounds(s_face).size.h > 0 ? layer_get_bounds(s_face).size.h : 168;
  const int32_t t = since_flick();
  const int32_t px = h * left / 10000;
  const int32_t target = px - (t < DRAIN_SMOOTH_MS ? 1 : DRAIN_LATE_PX);
  // When the line is halfway through the target pixel, on the current
  // segment: waking at the pixel's edge, a millisecond late reads a pixel
  // short and the step comes out one too many.
  int32_t at = s_sv.end_at;
  if (target > 0 && s_sv.seg_f > 0)
    at = s_sv.end_at - (2 * target + 1) * 10000 / (2 * h) * (s_sv.end_at - s_sv.seg_at) / s_sv.seg_f;   // fits 32 bits: 10000 x 15000
  const int32_t wait = at - t;
  s_sv.drain = app_timer_register(wait < 15 ? 15 : (uint32_t)wait, drain_tick, NULL);
}

// A flick starts the line's countdown, twelve seconds from now.
static void drain_start(void) {
  time_ms(&s_sv.t0_s, &s_sv.t0_ms);
  s_sv.draining = true;
  s_sv.seg_at = 0; s_sv.seg_f = 10000; s_sv.end_at = SV_SHOW_MS;
  if (s_sv.drain) app_timer_cancel(s_sv.drain);
  s_sv.drain = app_timer_register(0, drain_tick, NULL);
}
// The answer has landed: the line goes on from where it is, to nothing by
// twelve seconds from the flick, or by SV_MIN_MS from now if that is later.
// Returns how long the answer stays up.
static uint32_t drain_answer(void) {
  if (!s_sv.draining) drain_start();
  const int32_t t = since_flick(), left = line_left();
  const int32_t end = t + SV_MIN_MS > SV_SHOW_MS ? t + SV_MIN_MS : SV_SHOW_MS;
  s_sv.seg_at = t; s_sv.seg_f = (int16_t)(left < 0 ? 10000 : left); s_sv.end_at = end;
  if (s_sv.drain) app_timer_cancel(s_sv.drain);
  s_sv.drain = app_timer_register(0, drain_tick, NULL);
  return (uint32_t)(end - t);
}
#endif

// A stop's countdown let go: its bus gone, or its stop left behind.
static void cd_let_go(void) {
  s_cd.n = 0; s_cd.shut = false; s_cd.stop[0] = 0;
  persist_delete(STOPCD_KEY);
}
static void cd_keep(void) { persist_write_data(STOPCD_KEY, &s_cd, sizeof(s_cd)); }

static void stopview_done(void *data) {
  (void)data;
  s_sv.timer = NULL;
  if (s_sv.drain) { app_timer_cancel(s_sv.drain); s_sv.drain = NULL; }
  s_sv.valid = false;
  s_sv.pending = false;
  s_sv.lit = false;
  s_sv.draining = false;
  // The light gone, a countdown stays; an answer with nothing to count goes,
  // back to the soonest bus where a later one was stepped to.
  s_cd.shut = false;
  if (cd_current(face_now()) < 0) {
    int i = 0;
    while (i < s_cd.n && !cd_counts(i, face_now())) i++;
    if (i < s_cd.n) s_cd.cur = (uint8_t)i; else cd_let_go();
  }
  retune_tick();
  layer_mark_dirty(s_face);
}
static void stopview_hold(uint32_t ms) {
  if (s_sv.timer) app_timer_reschedule(s_sv.timer, ms);
  else s_sv.timer = app_timer_register(ms, stopview_done, NULL);
}

// Whether a flick asks the phone, and so takes a fix. Not with transit
// off. In the chosen modes, always. Automatic: inside a system, or where the
// wearer could have driven into one since the phone last looked, at highway
// speed; nobody drives from the next state into Logan in half an hour, so a
// flick far from every system never takes a fix. With nothing heard yet, ask.
#define DRIVE_KMH 130
static bool flick_asks(void) {
  if (s_set.transit == TRANSIT_OFF || !s_set.flick) return false;
  if (ANY_READY && s_set.anywhere) return true;
  if (s_set.transit != TRANSIT_AUTO && s_set.transit != TRANSIT_NEAR) return true;
  if (s_tr.area || !s_tr.at || !s_tr.km) return true;
  const int32_t gone = (int32_t)(time(NULL) - s_tr.at);
  return gone < 0 || gone / 60 * DRIVE_KMH / 60 + 1 >= s_tr.km;
}

// A flick of the wrist asks the phone for the nearest stop. The light comes
// on with the gesture, and again when the answer lands, so the answer is
// read in the same glance.
// A flick of the wrist is felt as a burst of taps: out, and the snap back a
// few hundred milliseconds later. Taps within TAP_SAME_MS of the last one are
// that same flick and count for nothing, so one flick never reads as two.
#define TAP_SAME_MS 300
static uint32_t s_tapped;
static void tap_handler(AccelAxisType axis, int32_t direction) {
  (void)axis; (void)direction;
  time_t sec; uint16_t ms;
  time_ms(&sec, &ms);
  const uint32_t at = (uint32_t)sec * 1000u + ms;
  const bool same = s_tapped && at - s_tapped < TAP_SAME_MS;
  s_tapped = at;
  if (same) return;
  // Every flick is heard: the light, and the seconds, at once. One made
  // while the phone is still answering an earlier flick (a stray one from
  // the arm swinging, say) lights the face again and waits on that answer.
  // The phone is asked only where the answer could be worth a fix
  // (flick_asks).
  light_enable_interaction();
  // While an answer is lit, a flick steps to the next place the stop's buses
  // go. Once it has settled a flick asks afresh: the wearer may have moved,
  // and an arm swinging doesn't change the bus they're waiting for.
  if (s_sv.lit && s_cd_shown && cd_step(face_now())) {
    s_cd_picked = true;
    cd_keep();
    if (!s_sv.pending) { drain_start(); stopview_hold(SV_SHOW_MS); }
    retune_tick(); layer_mark_dirty(s_face);
    return;
  }
  if (s_sv.pending) return;
  s_sv.lit = true;
  drain_start();
  stopview_hold(SV_SHOW_MS);
  retune_tick();
  layer_mark_dirty(s_face);
  if (!flick_asks()) return;
  DictionaryIterator *out;
  if (app_message_outbox_begin(&out) != APP_MSG_OK) return;
  dict_write_uint8(out, MESSAGE_KEY_FLICK, 1);
  if (app_message_outbox_send() != APP_MSG_OK) return;
  s_sv.pending = true;
  stopview_hold(SV_WAIT_MS);
}

#ifdef HAS_WAVE
// A wave: labels comma-separated (a label may hold a space, "16 AM"), the
// colours three bytes a badge, the live and away bits an int each.
static void take_wave(DictionaryIterator *iter, int i, uint32_t kr, uint32_t kw, uint32_t kk, uint32_t kt, uint32_t ko) {
  Tuple *tr = dict_find(iter, kr), *tw = dict_find(iter, kw), *tk = dict_find(iter, kk), *tt = dict_find(iter, kt);
  Tuple *to = dict_find(iter, ko);
  WaveLine *w = &s_wave[i];
  strncpy(w->when, tw ? tw->value->cstring : "", sizeof(w->when) - 1); w->when[sizeof(w->when) - 1] = 0;
  w->live = tt ? (uint16_t)tt->value->int32 : 0;
  w->away = to ? (uint16_t)to->value->int32 : 0;
  w->n = 0;
  const char *p = tr ? tr->value->cstring : "";
  while (*p && w->n < WV_MAX) {
    const char *e = find(p, ',');
    const int len = e ? e - p : (int)strlen(p);
    const int k = len < (int)sizeof(w->lab[0]) - 1 ? len : (int)sizeof(w->lab[0]) - 1;
    memcpy(w->lab[w->n], p, k); w->lab[w->n][k] = 0;
    const int b = 3 * w->n;
    const uint8_t *d = tk && tk->type == TUPLE_BYTE_ARRAY && b + 2 < tk->length ? tk->value->data : NULL;
    w->col[w->n] = d ? ((uint32_t)d[b] << 16) | ((uint32_t)d[b + 1] << 8) | d[b + 2] : 0x888888;
    w->n++;
    if (!e) break;
    p = e + 1;
  }
}
#endif

// The phone's list, a line a row: epoch seconds|flags|where to|route:colour,route:colour.
static void take_list(const char *p) __attribute__((noinline));
static void take_list(const char *p) {
  s_cd.n = 0;
  while (*p && s_cd.n < CD_MAX) {
    const char *e = find(p, '\n');
    const int len = e ? e - p : (int)strlen(p);
    char line[88], *f[4] = { 0 };
    const int k = len < (int)sizeof(line) - 1 ? len : (int)sizeof(line) - 1;
    memcpy(line, p, k); line[k] = 0;
    int nf = 0;
    for (char *q = line; nf < 4; ) { f[nf++] = q; char *bar = find(q, '|'); if (!bar) break; *bar = 0; q = bar + 1; }
    if (nf == 4) {
      CdRow *d = &s_cd.d[s_cd.n++];
      memset(d, 0, sizeof(*d));
      d->at = atoi(f[0]);
      d->flags = (uint8_t)atoi(f[1]);
      strncpy(d->to, f[2], sizeof(d->to) - 1);
      int c = 0, w = 0;
      for (char *q = f[3]; *q && c < 3; c++) {
        if (c) d->routes[w++] = ',';
        while (*q && *q != ':' && w < (int)sizeof(d->routes) - 1) d->routes[w++] = *q++;
        while (*q && *q != ':') q++;
        d->col[c] = GColorFromHEX(*q ? (uint32_t)atoi(q + 1) : 0x888888).argb;   // decimal: the library's strtol faults on basalt
        q = find(q, ',');
        if (!q || w >= (int)sizeof(d->routes) - 2) break;
        q++;
      }
    }
    p = e ? e + 1 : p + len;
  }
}

// A number from the phone, or els where it said none; and its words, cut to fit.
static int32_t num(DictionaryIterator *iter, uint32_t key, int32_t els) __attribute__((noinline));
static int32_t num(DictionaryIterator *iter, uint32_t key, int32_t els) {
  const Tuple *t = dict_find(iter, key);
  return t ? t->value->int32 : els;
}
static void words(DictionaryIterator *iter, uint32_t key, char *out, size_t n) __attribute__((noinline));
static void words(DictionaryIterator *iter, uint32_t key, char *out, size_t n) {
  const Tuple *t = dict_find(iter, key);
  strncpy(out, t ? t->value->cstring : "", n - 1); out[n - 1] = 0;
}

// n minutes past midnight, two bytes each, low first; TR_NONE for none.
static void take_minutes(DictionaryIterator *iter, uint32_t key, uint16_t *out, int n) {
  const Tuple *t = dict_find(iter, key);
  for (int i = 0; i < n; i++)
    out[i] = (t && t->length >= 2 * n) ? (uint16_t)(t->value->data[2 * i] | (t->value->data[2 * i + 1] << 8)) : TR_NONE;
}

// The hub's word, pushed by the phone: from its background check, or with a
// flick's answer, worked out from the flick's own fix.
static void take_transit(DictionaryIterator *iter) {
  Tuple *tp = dict_find(iter, MESSAGE_KEY_TR_STATE);
  if (!tp) return;
  s_tr.state = (uint8_t)tp->value->int32;
  s_tr.near = num(iter, MESSAGE_KEY_TR_NEAR, 0) != 0;
  looked();
  s_tr.km = (uint16_t)num(iter, MESSAGE_KEY_TR_KM, 0);
  s_tr.area = num(iter, MESSAGE_KEY_TR_AREA, 1) != 0;
  take_minutes(iter, MESSAGE_KEY_TR_G, s_tr.g, TR_MAX);
  take_minutes(iter, MESSAGE_KEY_TR_B, s_tr.b, TR_MAX);
  take_minutes(iter, MESSAGE_KEY_TR_H, s_tr.h, H_MAX);
  Tuple *tl = dict_find(iter, MESSAGE_KEY_TR_L), *tli = dict_find(iter, MESSAGE_KEY_TR_LI);
  memset(s_tr.who, 0, sizeof(s_tr.who));
  if (tl) {
    const char *p = tl->value->cstring, *e = find(p, '\n');
    const size_t k = e ? (size_t)(e - p) : strlen(p);
    strncpy(s_tr.who[0], p, k < sizeof(s_tr.who[0]) - 1 ? k : sizeof(s_tr.who[0]) - 1);
    if (e) strncpy(s_tr.who[1], e + 1, sizeof(s_tr.who[1]) - 1);
  }
  for (int i = 0; i < H_MAX; i++) s_tr.which[i] = tl && tli && tli->length >= H_MAX ? tli->value->data[i] : 9;
  s_tr.at = (time_t)num(iter, MESSAGE_KEY_TR_AT, time(NULL));
  transit_save();
}

// A setting that's one byte: its place in s_set, or left as it was.
static void take_byte(DictionaryIterator *iter, uint32_t key, void *to) __attribute__((noinline));
static void take_byte(DictionaryIterator *iter, uint32_t key, void *to) {
  Tuple *t = dict_find(iter, key);
  if (t) *(uint8_t *)to = (uint8_t)tuple_int(t);
}
static void inbox_received(DictionaryIterator *iter, void *ctx) {
  Tuple *tp;
  take_transit(iter);
#ifdef HAS_YARD
  if ((tp = dict_find(iter, MESSAGE_KEY_YD_FROM))) {
    Tuple *tu = dict_find(iter, MESSAGE_KEY_YD_UNTIL), *tn = dict_find(iter, MESSAGE_KEY_YD_NEAR);
    s_yd.from = tp->value->int32;
    s_yd.wuntil = tu ? tu->value->int32 : 0;
    s_yd.near = tn && tn->value->int32 != 0;
    persist_write_data(YARD_KEY, &s_yd, sizeof(s_yd));
    yard_ask();
  }
  if ((tp = dict_find(iter, MESSAGE_KEY_YD_OUT))) {
    Tuple *te = dict_find(iter, MESSAGE_KEY_YD_END), *tu = dict_find(iter, MESSAGE_KEY_YD_UNTIL);
    s_yd.out = (int8_t)(tp->value->int32 > 99 ? 99 : tp->value->int32 < -1 ? -1 : tp->value->int32);
    s_yd.end = te ? te->value->int32 : 0;
    s_yd.until = tu ? tu->value->int32 : 0;
    persist_write_data(YARD_KEY, &s_yd, sizeof(s_yd));
    layer_mark_dirty(s_face);
  }
#endif
  if (dict_find(iter, MESSAGE_KEY_LATE)) {
    take_minutes(iter, MESSAGE_KEY_LATE, s_lt.due, 2);
    s_lt.at = time(NULL);
    layer_mark_dirty(s_face);
  }
  // The phone's half-hourly look found the wearer gone from the stop.
  if ((tp = dict_find(iter, MESSAGE_KEY_CD_END))) {
    cd_let_go();   // pinned or not
    retune_tick();
    layer_mark_dirty(s_face);
  }
  if ((tp = dict_find(iter, MESSAGE_KEY_SV_N))) {
    const bool keep = dict_find(iter, MESSAGE_KEY_SV_KEEP) != NULL;    // no fix: the last countdown stands
    const bool quiet = dict_find(iter, MESSAGE_KEY_SV_QUIET) != NULL;  // the watch asked, not a flick: nothing lights
    s_sv.n = (int)tp->value->int32;
    if (s_sv.n > SV_ROWS) s_sv.n = SV_ROWS;
    if (s_sv.n < 0) s_sv.n = 0;
    words(iter, MESSAGE_KEY_SV_STOP, s_sv.stop, sizeof(s_sv.stop));
#ifdef HAS_WAVE
    Tuple *tm = dict_find(iter, MESSAGE_KEY_SV_MODE);
    s_sv.wave = tm && tm->value->int32 == 1 && s_sv.n > 0;
    if (s_sv.wave) {
      take_wave(iter, 0, MESSAGE_KEY_SV_R1, MESSAGE_KEY_SV_W1, MESSAGE_KEY_SV_K1, MESSAGE_KEY_SV_T1, MESSAGE_KEY_SV_O1);
      take_wave(iter, 1, MESSAGE_KEY_SV_R2, MESSAGE_KEY_SV_W2, MESSAGE_KEY_SV_K2, MESSAGE_KEY_SV_T2, MESSAGE_KEY_SV_O2);
      take_wave(iter, 2, MESSAGE_KEY_SV_R3, MESSAGE_KEY_SV_W3, MESSAGE_KEY_SV_K3, MESSAGE_KEY_SV_T3, MESSAGE_KEY_SV_O3);
    }
#endif
    // Every other answer is the stop's list, and the countdown is its: an
    // empty one ends the last, unless the phone says to keep it. A quiet one
    // (the watch's own re-check near the end) only while its countdown is up.
    // From the same stop, the row the wearer stepped to stays the one shown.
    // One they didn't choose gives way to the soonest: live times bring back
    // a late bus the timetable had as gone. The watch's own re-check keeps to
    // its bus, and once that has gone doesn't move on to the one after.
    if (!s_sv.wave && !keep && (!quiet || s_cd.n)) {
      Tuple *tl = dict_find(iter, MESSAGE_KEY_SV_LIST);
      static CdRow was;
      const bool same = s_cd.n && !strcmp(s_cd.stop, s_sv.stop);
      const bool held = same && (quiet || s_cd_picked);
      if (same) { was = s_cd.d[s_cd.cur]; char *c = find(was.routes, ','); if (c) *c = 0; }
      strncpy(s_cd.stop, s_sv.stop, sizeof(s_cd.stop) - 1); s_cd.stop[sizeof(s_cd.stop) - 1] = 0;
      s_cd.dist = (int16_t)num(iter, MESSAGE_KEY_SV_DIST, 0);
      s_cd.live_sys = num(iter, MESSAGE_KEY_SV_LIVE, 0) != 0;
      s_cd.shut = dict_find(iter, MESSAGE_KEY_SV_SHUT) != NULL;
      words(iter, MESSAGE_KEY_SV_SHUT, s_cd.alt, sizeof(s_cd.alt));
      take_list(tl ? tl->value->cstring : "");
      s_cd.cur = 0;
      s_cd_picked = held && s_cd_picked;
      if (held) {
        int i = 0;
        while (i < s_cd.n && (strcmp(s_cd.d[i].to, was.to) || strncmp(s_cd.d[i].routes, was.routes, strlen(was.routes)))) i++;
        if (i < s_cd.n) s_cd.cur = (uint8_t)i;
        if (quiet && (i == s_cd.n || s_cd.d[i].at - was.at > 10 * 60)) s_cd.n = 0;   // gone
      }
      if (!held) while (s_cd.cur + 1 < s_cd.n && !cd_ahead(s_cd.cur, face_now())) s_cd.cur++;   // just gone as the answer came
      if (s_cd.n) cd_keep(); else persist_delete(STOPCD_KEY);
    }
    if (quiet) { retune_tick(); layer_mark_dirty(s_face); return; }
    s_sv.pending = false;
    s_sv.valid = s_sv.wave;
    // Nothing to show: the face stays as it was, and the seconds in the
    // colon say the flick was heard. Nothing is taken away to say nothing.
    if (s_sv.valid || s_cd.n || s_cd.shut) light_enable_interaction();
    stopview_hold(drain_answer());
    retune_tick();
    layer_mark_dirty(s_face);
    return;
  }
  // Settings come from the page; the weather, the hub's word and the yard's
  // come far more often, and leave them as they were: written only on change.
  const Settings before = s_set;
  if ((tp = dict_find(iter, MESSAGE_KEY_WRIST))) {
    s_set.wrist_right = (strcmp(tp->value->cstring, "right") == 0);
  }
  take_byte(iter, MESSAGE_KEY_OFFSET, &s_set.offset);
  take_byte(iter, MESSAGE_KEY_HEADWAY, &s_set.headway);
  take_byte(iter, MESSAGE_KEY_BUZZ_AT, &s_set.buzz);
  take_byte(iter, MESSAGE_KEY_H24, &s_set.time_fmt);
  take_byte(iter, MESSAGE_KEY_THEME, &s_set.theme);
  take_byte(iter, MESSAGE_KEY_NIGHT_START, &s_set.night_start);
  take_byte(iter, MESSAGE_KEY_NIGHT_END, &s_set.night_end);
  s_set.accent = (uint32_t)num(iter, MESSAGE_KEY_ACCENT, s_set.accent) & 0xFFFFFF;
  take_byte(iter, MESSAGE_KEY_MOD1, &s_set.mod[0]);
  take_byte(iter, MESSAGE_KEY_MOD2, &s_set.mod[1]);
  take_byte(iter, MESSAGE_KEY_MOD3, &s_set.mod[2]);
  if ((tp = dict_find(iter, MESSAGE_KEY_MOD_ICONS))) {
    s_set.mod_icons = (uint8_t)tuple_int(tp);
    if (s_set.mod_icons > MOD_ICONS_COLOUR) s_set.mod_icons = MOD_ICONS_ON;
  }
  s_set.final_seconds = num(iter, MESSAGE_KEY_SECONDS, s_set.final_seconds) != 0;
  // "auto" is the phone's to resolve: it sends metric or imperial itself.
  if ((tp = dict_find(iter, MESSAGE_KEY_UNITS)) && tp->value->cstring[0] != 'a') {
    const bool imperial = (strcmp(tp->value->cstring, "imperial") == 0);
    // The stored reading is in the old unit. Showing it under the new label
    // would be wrong by 30-odd degrees, so drop it until the next fetch.
    if (imperial != s_set.imperial) s_wx.valid = false;
    s_set.imperial = imperial;
  }

  take_byte(iter, MESSAGE_KEY_TRANSIT, &s_set.transit);
  s_set.flick = num(iter, MESSAGE_KEY_FLICK_ON, s_set.flick) != 0;
  s_set.anywhere = num(iter, MESSAGE_KEY_ANYWHERE, s_set.anywhere) != 0;
  s_set.radius = (uint16_t)num(iter, MESSAGE_KEY_TR_RADIUS, s_set.radius);
  // Weather arrives on the same channel, pushed by the JS side.
  if ((tp = dict_find(iter, MESSAGE_KEY_WOK))) {
    Tuple *tt = dict_find(iter, MESSAGE_KEY_TEMP);
    if (tp->value->int32 && tt) {
      s_wx.temp = (int16_t)tt->value->int32;
      s_wx.code = (uint8_t)num(iter, MESSAGE_KEY_WCODE, 0);
#ifdef HAS_RAIN
      Tuple *tr = dict_find(iter, MESSAGE_KEY_RAIN_AT);
      s_wx.rain_at = tr ? tr->value->int32 : 0;
#endif
      s_wx.hi = (int16_t)num(iter, MESSAGE_KEY_WHI, WX_NOHL);   // sent together or not at all
      s_wx.lo = (int16_t)num(iter, MESSAGE_KEY_WLO, WX_NOHL);
      s_wx.valid = true;
      s_wx.at = time(NULL);
      persist_write_data(WEATHER_KEY, &s_wx, sizeof(s_wx));
    }
  }

  settings_clamp();
  const uint8_t *was = (const uint8_t *)&before, *is = (const uint8_t *)&s_set;
  for (size_t i = 0; i < sizeof(s_set); i++) if (was[i] != is[i]) { settings_save(); break; }
  retune_tick();
  layer_mark_dirty(s_face);
}

// Plugged in or out: the modules change at once, not at the next minute.
static void battery_changed(BatteryChargeState state) {
  (void)state;
  layer_mark_dirty(s_face);
}

#ifndef PBL_PLATFORM_APLITE   // no timeline peek there
static void unobstructed_changing(AnimationProgress progress, void *context) {
  layer_mark_dirty(s_face);
}

static void unobstructed_settled(void *context) {
  layer_mark_dirty(s_face);
}

#endif

static void window_load(Window *window) {
  Layer *root = window_get_root_layer(window);
  s_face = layer_create(layer_get_bounds(root));
  layer_set_update_proc(s_face, face_update);
  layer_add_child(root, s_face);

#ifndef PBL_PLATFORM_APLITE
  const UnobstructedAreaHandlers handlers = {
      .change = unobstructed_changing,
      .did_change = unobstructed_settled,
  };
  unobstructed_area_service_subscribe(handlers, NULL);
#endif
}

static void window_unload(Window *window) {
#ifndef PBL_PLATFORM_APLITE
  unobstructed_area_service_unsubscribe();
#endif
  layer_destroy(s_face);
}

static GFont font(uint32_t id) __attribute__((noinline));
static GFont font(uint32_t id) { return fonts_load_custom_font(resource_get_handle(id)); }

static void init(void) {
  settings_load();
  weather_load();
  if (persist_get_size(STOPCD_KEY) == (int)sizeof(s_cd)) persist_read_data(STOPCD_KEY, &s_cd, sizeof(s_cd));
  s_cd.shut = false;
  transit_load();
#ifdef HAS_YARD
  s_yd.out = -1;
  if (persist_exists(YARD_KEY) && persist_get_size(YARD_KEY) == (int)sizeof(s_yd)) persist_read_data(YARD_KEY, &s_yd, sizeof(s_yd));
#endif
  s_f_time = font(RES_TIME);
  s_f_count = font(RES_COUNT);
  s_f_mod = font(RES_MOD);
  s_f_label = font(RES_LABEL);
#ifdef PBL_PLATFORM_APLITE
  s_f_date = s_f_label;   // a pixel smaller: each font costs the Classic 60 B of its heap
#else
  s_f_date = font(RES_DATE);
#endif
#ifdef HAS_WAVE
  s_f_board = font(RES_BOARD);   // the hub's clock times
#endif
#ifdef PBL_PLATFORM_APLITE
  s_f_cap = s_f_label;
#else
  s_f_cap = font(RES_CAP);
#endif
#ifdef LARGE
  s_f_to = s_f_badge = s_f_date;
#else
  s_f_to = font(RES_GOING);
  s_f_badge = s_f_mod;
#endif
  s_m_cap = barlow_metrics(measure("B", s_f_cap).h);
  s_f_bigdate = font(RES_BIGDATE);
  // The countdown a size down: under a timeline peek, and for a clock time.
#ifdef PBL_PLATFORM_APLITE
  s_f_count_s = s_f_bigdate;
#else
  s_f_count_s = font(RES_COUNT_S);
#endif
#ifdef PBL_PLATFORM_APLITE
  // The Classic has no timeline peek, so the peek's smaller time is never
  // drawn; each custom font costs 60 B of its heap.
  s_f_time_p = s_f_time;
#else
  s_f_time_p = font(RES_TIME_P);
#endif

  s_window = window_create();
  window_set_window_handlers(s_window, (WindowHandlers){
      .load = window_load, .unload = window_unload});
  window_set_background_color(s_window, GColorBlack);
  window_stack_push(s_window, true);

  tick_timer_service_subscribe(MINUTE_UNIT, tick_handler);
  retune_tick();

  app_message_register_inbox_received(inbox_received);
#ifdef PBL_PLATFORM_APLITE
  app_message_open(400, 32);   // three rows at most
#else
  app_message_open(512, 64);
#endif
  accel_tap_service_subscribe(tap_handler);
  battery_state_service_subscribe(battery_changed);
}

static void deinit(void) {
#ifndef PBL_PLATFORM_APLITE   // the system frees them as the face closes; the Classic has no room to say so
  fonts_unload_custom_font(s_f_time);
  fonts_unload_custom_font(s_f_count);
  fonts_unload_custom_font(s_f_mod);
  fonts_unload_custom_font(s_f_label);
  fonts_unload_custom_font(s_f_date);
#ifdef HAS_WAVE
  fonts_unload_custom_font(s_f_board);
#endif
  fonts_unload_custom_font(s_f_cap);
#ifndef LARGE
  fonts_unload_custom_font(s_f_to);
#endif
  fonts_unload_custom_font(s_f_bigdate);
  fonts_unload_custom_font(s_f_count_s);
  fonts_unload_custom_font(s_f_time_p);
#endif
  tick_timer_service_unsubscribe();
  accel_tap_service_unsubscribe();
  battery_state_service_unsubscribe();
  window_destroy(s_window);
}

int main(void) {
  init();
  app_event_loop();
  deinit();
}
