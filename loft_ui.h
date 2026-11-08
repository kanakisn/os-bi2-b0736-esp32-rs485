#pragma once
// Screen-side state for olimpia-lcd-loft.yaml's second page: the activity log
// and the room-temperature history drawn as an LVGL line.
//
// This is display bookkeeping only. Nothing here talks to the fan coil, and
// none of it survives a reboot - it is a "what happened recently" view, not a
// record. Home Assistant keeps the real history.

#include <cmath>
#include <deque>
#include <string>

#include "lvgl.h"

#include "esphome/core/hal.h"
#include "esphome/core/log.h"

namespace loft {

// ---- a command in flight ----------------------------------------------------
// Same rule as the basement panel (panel_ui.h): a tap answers at once, and the
// controls lock until the coil reports the asked-for state. olimpia_fancoil
// never publishes optimistically - the state changes only once the registers
// are read back - so without this a tap looked ignored for a poll cycle.
// Modes and fan modes are kept as ints (climate enums), -1 = none pending.

static const uint32_t PENDING_TIMEOUT_MS = 10000;
static const uint32_t FAILED_SHOW_MS = 6000;

struct Pending {
  int mode = -1;
  int fan = -1;
  float sp = NAN;
  uint32_t since = 0;      // millis() of the first pending command, 0 = idle
  uint32_t failed_at = 0;  // millis() of the last timeout, 0 = none
};

inline Pending &pending() {
  static Pending p;
  return p;
}

inline bool busy() { return pending().since != 0; }
inline bool failed() {
  auto &p = pending();
  return p.failed_at != 0 && esphome::millis() - p.failed_at < FAILED_SHOW_MS;
}

inline void begin_() {
  auto &p = pending();
  if (p.since == 0)
    p.since = esphome::millis() | 1;  // never 0, which means idle
  p.failed_at = 0;
}

// False = don't send: busy, or already in that state (the coil would report
// no change, which would only end in a false "No response").
inline bool begin_mode(int want, int now) {
  if (busy() || want == now)
    return false;
  pending().mode = want;
  begin_();
  return true;
}

inline bool begin_fan(int want, int now) {
  if (busy() || want == now)
    return false;
  pending().fan = want;
  begin_();
  return true;
}

// Never refused for busy: -/+ and the dial are locked while busy, so an edit
// that reaches commit began before a mode tap and must still go out.
inline bool begin_setpoint(float want, float now) {
  if (std::isnan(want) || std::fabs(want - now) < 0.05f)
    return false;
  pending().sp = want;
  begin_();
  return true;
}

// On every state the coil publishes: clear what it now confirms.
inline void settle(int mode, int fan, float sp) {
  auto &p = pending();
  if (p.since == 0)
    return;
  if (p.mode >= 0 && mode == p.mode)
    p.mode = -1;
  if (p.fan >= 0 && fan == p.fan)
    p.fan = -1;
  if (!std::isnan(p.sp) && std::fabs(sp - p.sp) < 0.05f)
    p.sp = NAN;
  if (p.mode < 0 && p.fan < 0 && std::isnan(p.sp)) {
    ESP_LOGI("loft", "command confirmed in %u ms", (unsigned) (esphome::millis() - p.since));
    p.since = 0;
  }
}

// Once a second. True when the screen needs a repaint.
inline bool expire(uint32_t now) {
  auto &p = pending();
  if (p.since != 0 && now - p.since >= PENDING_TIMEOUT_MS) {
    ESP_LOGW("loft", "no confirmation after %u ms (mode %d, fan %d, setpoint %.1f)", (unsigned) (now - p.since),
             p.mode, p.fan, p.sp);
    p = Pending{};
    p.failed_at = now | 1;
    return true;
  }
  if (p.failed_at != 0 && now - p.failed_at >= FAILED_SHOW_MS) {
    p.failed_at = 0;
    return true;
  }
  return false;
}

// One control: checked = the coil's real state; greyed out = locked while
// another command is in flight. No outline - the status chip's spinner says
// "sending" (an amber outline was tried and read as clutter).
inline void ctl_btn(lv_obj_t *o, bool on, bool pending_this) {
  if (on) lv_obj_add_state(o, LV_STATE_CHECKED);
  else lv_obj_remove_state(o, LV_STATE_CHECKED);
  if (busy() && !pending_this) lv_obj_add_state(o, LV_STATE_DISABLED);
  else lv_obj_remove_state(o, LV_STATE_DISABLED);
}

inline void lock(lv_obj_t *o) {
  if (busy()) lv_obj_add_state(o, LV_STATE_DISABLED);
  else lv_obj_remove_state(o, LV_STATE_DISABLED);
}

// ---- activity log ----------------------------------------------------------

static const size_t LOG_MAX = 40;

struct Event {
  std::string when;
  std::string what;
};

inline std::deque<Event> &events() {
  static std::deque<Event> e;
  return e;
}

inline void log_event(const std::string &when, const std::string &what) {
  auto &e = events();
  e.push_front({when, what});
  while (e.size() > LOG_MAX)
    e.pop_back();
}

// Newest first, one line per event.
inline std::string events_text() {
  auto &e = events();
  if (e.empty())
    return "Nothing yet";
  std::string out;
  for (size_t i = 0; i < e.size(); i++) {
    if (i)
      out += "\n";
    out += e[i].when;
    out += "   ";
    out += e[i].what;
  }
  return out;
}

// ---- room temperature history ----------------------------------------------
// One sample every 5 min, 72 samples = the last 6 h. Ring buffer; NaN marks a
// sample taken while the coil was offline and is skipped when drawing.

static const int HIST_N = 72;

struct History {
  float room[HIST_N];
  float setpoint[HIST_N];
  int count = 0;  // valid samples, <= HIST_N
  int next = 0;   // write position
};

inline History &history() {
  static History h;
  return h;
}

inline void hist_push(float room, float setpoint) {
  auto &h = history();
  h.room[h.next] = room;
  h.setpoint[h.next] = setpoint;
  h.next = (h.next + 1) % HIST_N;
  if (h.count < HIST_N)
    h.count++;
}

// Redraws both lines inside a w x h box and writes the y-axis range into the
// two labels. The point arrays must outlive the call - LVGL keeps the pointer.
inline void hist_draw(lv_obj_t *line_room, lv_obj_t *line_sp, lv_obj_t *lbl_top, lv_obj_t *lbl_bottom,
                      int w, int h) {
  static lv_point_precise_t pts_room[HIST_N];
  static lv_point_precise_t pts_sp[HIST_N];
  auto &hist = history();

  float lo = INFINITY, hi = -INFINITY;
  for (int i = 0; i < hist.count; i++) {
    for (float v : {hist.room[i], hist.setpoint[i]}) {
      if (std::isnan(v))
        continue;
      lo = std::min(lo, v);
      hi = std::max(hi, v);
    }
  }
  if (!std::isfinite(lo)) {
    lv_line_set_points(line_room, pts_room, 0);
    lv_line_set_points(line_sp, pts_sp, 0);
    lv_label_set_text(lbl_top, "");
    lv_label_set_text(lbl_bottom, "");
    return;
  }
  // Never zoom in closer than 2 degC, or sensor noise looks like weather.
  float mid = (lo + hi) / 2.0f;
  float span = std::max(hi - lo, 2.0f) * 1.15f;
  lo = mid - span / 2.0f;
  hi = mid + span / 2.0f;

  // Oldest sample sits on the left edge of a full 6 h window, so a fresh
  // boot draws a short line on the right rather than stretching 10 minutes
  // across the whole card.
  int start = (hist.next - hist.count + HIST_N) % HIST_N;
  int n_room = 0, n_sp = 0;
  for (int i = 0; i < hist.count; i++) {
    int idx = (start + i) % HIST_N;
    float x = (float) (HIST_N - hist.count + i) * (float) (w - 1) / (float) (HIST_N - 1);
    float r = hist.room[idx], s = hist.setpoint[idx];
    if (!std::isnan(r))
      pts_room[n_room++] = {(lv_value_precise_t) x, (lv_value_precise_t) ((hi - r) / (hi - lo) * (float) (h - 1))};
    if (!std::isnan(s))
      pts_sp[n_sp++] = {(lv_value_precise_t) x, (lv_value_precise_t) ((hi - s) / (hi - lo) * (float) (h - 1))};
  }
  lv_line_set_points(line_room, pts_room, n_room);
  lv_line_set_points(line_sp, pts_sp, n_sp);

  char buf[16];
  snprintf(buf, sizeof(buf), "%.1f°", hi);
  lv_label_set_text(lbl_top, buf);
  snprintf(buf, sizeof(buf), "%.1f°", lo);
  lv_label_set_text(lbl_bottom, buf);
}

}  // namespace loft
