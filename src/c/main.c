// Terminal-style dashboard watchface: boxed sections for weather, sleep,
// time, date, today's kcal, steps, heart rate and battery. Weather and kcal
// come from the YACC Android app over AppMessage (CMD 1 polls, the phone
// replies with KCAL/TEMP/COND). Deliberately no pkjs: a JS runtime would
// claim the message channel and PebbleKit Android could no longer reach us.
// Everything else is read on-watch.
#include <pebble.h>

enum { CMD_STATUS = 1 };

enum { PERSIST_TARGET = 1 };

static Window *s_window;
static Layer *s_layer;

/**
 * Daily calorie target from the phone; 0 means none. It always accompanies
 * KCAL in the reply, with 0 spelling "cleared", so no absence logic is
 * needed. Persisted because the face relaunches after every wrist log and
 * the KCAL box label would otherwise flicker to LEFT once the reply lands.
 */
static int s_target;
static int s_kcal_total = -1;

static char s_time[6] = "--:--";
static char s_date[20] = "---";
static char s_weather[16] = "--";
static char s_kcal[8] = "--";
static char s_kcal_label[5] = "KCAL";
static bool s_kcal_over;
static char s_sleep[12] = "--";

// With a target the box turns into a countdown: LEFT while under, OVER once
// past it (the label carries the sign, so the number stays positive).
static void prv_update_kcal_box(void) {
  s_kcal_over = false;
  if (s_target <= 0) {
    strcpy(s_kcal_label, "KCAL");
    if (s_kcal_total >= 0) {
      snprintf(s_kcal, sizeof(s_kcal), "%d", s_kcal_total);
    }
    return;
  }
  if (s_kcal_total < 0) {
    strcpy(s_kcal_label, "LEFT");
    return;
  }
  int remaining = s_target - s_kcal_total;
  strcpy(s_kcal_label, remaining >= 0 ? "LEFT" : "OVER");
  s_kcal_over = remaining < 0;
  snprintf(s_kcal, sizeof(s_kcal), "%d", remaining >= 0 ? remaining : -remaining);
}
static char s_steps[8] = "--";
static char s_bpm[8] = "--";
static char s_batt[8] = "--";

// Draws an outlined box with its label punched through the top border,
// terminal-UI style.
static void prv_box(GContext *ctx, GRect frame, const char *label) {
  graphics_context_set_stroke_color(ctx, GColorWhite);
  graphics_draw_rect(ctx, frame);
  GFont font = fonts_get_system_font(FONT_KEY_GOTHIC_14);
  GSize size = graphics_text_layout_get_content_size(
      label, font, GRect(0, 0, frame.size.w, 20),
      GTextOverflowModeWordWrap, GTextAlignmentCenter);
  GRect gap = GRect(frame.origin.x + (frame.size.w - size.w) / 2 - 5,
                    frame.origin.y - 8, size.w + 10, 15);
  graphics_context_set_fill_color(ctx, GColorBlack);
  graphics_fill_rect(ctx, gap, 0, GCornerNone);
  graphics_context_set_text_color(ctx, GColorWhite);
  graphics_draw_text(ctx, label, font,
                     GRect(gap.origin.x, frame.origin.y - 11, gap.size.w, 16),
                     GTextOverflowModeWordWrap, GTextAlignmentCenter, NULL);
}

static GFont s_clock_font;

// dy nudges the text vertically: measured line heights include ascender and
// descender space the glyphs may not use, so pure arithmetic centering can
// sit a line visibly off middle.
static void prv_content(GContext *ctx, GRect box, const char *text,
                        GFont font, GColor color, int dy) {
  GSize size = graphics_text_layout_get_content_size(
      text, font, GRect(0, 0, box.size.w, box.size.h),
      GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter);
  graphics_context_set_text_color(ctx, color);
  graphics_draw_text(ctx, text, font,
                     GRect(box.origin.x, box.origin.y + (box.size.h - size.h) / 2 - 4 + dy,
                           box.size.w, size.h + 8),
                     GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
}

static void prv_draw(Layer *layer, GContext *ctx) {
  GRect b = layer_get_bounds(layer);
  int w = b.size.w;

  GRect weather = GRect(3, 12, w / 2 - 5, 34);
  GRect sleep = GRect(w / 2 + 2, 12, w / 2 - 5, 34);
  // Unlabeled, so it starts higher: the label band the other rows keep in
  // the 12px gap would read as dead space here.
  GRect time_box = GRect(3, 50, w - 6, 68);
  GRect date = GRect(3, 130, 124, 32);
  GRect kcal = GRect(131, 130, w - 134, 32);
  int cell = (w - 10) / 3;
  GRect steps = GRect(3, 174, cell, 48);
  GRect bpm = GRect(3 + cell + 2, 174, cell, 48);
  GRect batt = GRect(3 + 2 * (cell + 2), 174, cell, 48);

  prv_box(ctx, weather, "WEATHER");
  prv_box(ctx, sleep, "SLEEP");
  graphics_context_set_stroke_color(ctx, GColorWhite);
  graphics_draw_rect(ctx, time_box);
  prv_box(ctx, date, "DATE");
  prv_box(ctx, kcal, s_kcal_label);
  prv_box(ctx, steps, "STEP");
  prv_box(ctx, bpm, "BPM");
  prv_box(ctx, batt, "BATT");

  GFont f18 = fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD);
  GFont f24 = fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD);
  prv_content(ctx, weather, s_weather, f18, GColorWhite, 0);
  prv_content(ctx, sleep, s_sleep, f18, GColorWhite, 0);
  prv_content(ctx, time_box, s_time, s_clock_font, GColorWhite, -7);
  // The date is the widest line on the face; 18 is as big as its box allows.
  prv_content(ctx, date, s_date, f18, GColorWhite, 0);
  prv_content(ctx, kcal, s_kcal, f24,
              s_kcal_over ? PBL_IF_COLOR_ELSE(GColorRed, GColorWhite) : GColorWhite, 0);
  prv_content(ctx, steps, s_steps, f24, GColorWhite, 0);
  prv_content(ctx, bpm, s_bpm, f24, GColorWhite, 0);
  prv_content(ctx, batt, s_batt, f24, GColorWhite, 0);
}

static void prv_update_health(void) {
#if defined(PBL_HEALTH)
  HealthServiceAccessibilityMask steps_ok = health_service_metric_accessible(
      HealthMetricStepCount, time_start_of_today(), time(NULL));
  if (steps_ok & HealthServiceAccessibilityMaskAvailable) {
    snprintf(s_steps, sizeof(s_steps), "%d",
             (int) health_service_sum_today(HealthMetricStepCount));
  }
  HealthServiceAccessibilityMask sleep_ok = health_service_metric_accessible(
      HealthMetricSleepSeconds, time_start_of_today(), time(NULL));
  if (sleep_ok & HealthServiceAccessibilityMaskAvailable) {
    int minutes = (int) (health_service_sum_today(HealthMetricSleepSeconds) / 60);
    snprintf(s_sleep, sizeof(s_sleep), "%dh %02dm", minutes / 60, minutes % 60);
  }
  HealthValue hr = health_service_peek_current_value(HealthMetricHeartRateBPM);
  if (hr <= 0) {
    // The filtered metric lags behind the sensor; fall back to the raw one.
    hr = health_service_peek_current_value(HealthMetricHeartRateRawBPM);
  }
  if (hr > 0) {
    snprintf(s_bpm, sizeof(s_bpm), "%d", (int) hr);
  } else {
    strcpy(s_bpm, "--");
  }
#endif
}

static void prv_update_time(struct tm *now) {
  strftime(s_time, sizeof(s_time), clock_is_24h_style() ? "%H:%M" : "%I:%M", now);
  strftime(s_date, sizeof(s_date), "%a %Y-%m-%d", now);
  for (int i = 0; i < 3; i++) {
    if (s_date[i] >= 'a' && s_date[i] <= 'z') {
      s_date[i] -= 'a' - 'A';
    }
  }
}

static AppTimer *s_retry_timer;

static void prv_request(void) {
  DictionaryIterator *out;
  if (app_message_outbox_begin(&out) != APP_MSG_OK) {
    return;
  }
  dict_write_int32(out, MESSAGE_KEY_CMD, CMD_STATUS);
  app_message_outbox_send();
}

static void prv_retry(void *context) {
  s_retry_timer = NULL;
  prv_request();
}

static void prv_outbox_failed(DictionaryIterator *iter, AppMessageResult reason,
                              void *context) {
  // Phone out of reach; try again soon rather than waiting for the next poll.
  if (!s_retry_timer) {
    s_retry_timer = app_timer_register(10000, prv_retry, NULL);
  }
}

static void prv_tick(struct tm *now, TimeUnits changed) {
  prv_update_time(now);
  prv_update_health();
  if (now->tm_min % 10 == 0) {
    prv_request();
  }
  layer_mark_dirty(s_layer);
}

#if defined(PBL_HEALTH)
// HR readings arrive on the sensor's own duty cycle, not on the minute
// tick, so redraw whenever the health service reports fresh data.
static void prv_health_event(HealthEventType event, void *context) {
  prv_update_health();
  if (s_layer) {
    layer_mark_dirty(s_layer);
  }
}
#endif

static void prv_battery(BatteryChargeState state) {
  snprintf(s_batt, sizeof(s_batt), "%d%%", state.charge_percent);
  if (s_layer) {
    layer_mark_dirty(s_layer);
  }
}

static void prv_inbox(DictionaryIterator *iter, void *context) {
  Tuple *kcal = dict_find(iter, MESSAGE_KEY_KCAL);
  Tuple *temp = dict_find(iter, MESSAGE_KEY_TEMP);
  Tuple *cond = dict_find(iter, MESSAGE_KEY_COND);
  Tuple *target = dict_find(iter, MESSAGE_KEY_TARGET);
  if (target && (int) target->value->int32 != s_target) {
    s_target = target->value->int32;
    persist_write_int(PERSIST_TARGET, s_target);
  }
  if (kcal) {
    s_kcal_total = kcal->value->int32;
  }
  if (kcal || target) {
    prv_update_kcal_box();
  }
  if (temp && cond) {
    snprintf(s_weather, sizeof(s_weather), "%s / %dC",
             cond->value->cstring, (int) temp->value->int32);
  }
  if (kcal || target || (temp && cond)) {
    layer_mark_dirty(s_layer);
  }
}

static void prv_window_load(Window *window) {
  Layer *root = window_get_root_layer(window);
  s_layer = layer_create(layer_get_bounds(root));
  layer_set_update_proc(s_layer, prv_draw);
  layer_add_child(root, s_layer);
}

static void prv_window_unload(Window *window) {
  layer_destroy(s_layer);
}

static void prv_init(void) {
  s_target = persist_read_int(PERSIST_TARGET);
  prv_update_kcal_box();
  s_clock_font = fonts_load_custom_font(
      resource_get_handle(RESOURCE_ID_FONT_CLOCK_64));
  s_window = window_create();
  window_set_background_color(s_window, GColorBlack);
  window_set_window_handlers(s_window, (WindowHandlers) {
    .load = prv_window_load,
    .unload = prv_window_unload,
  });

  time_t now = time(NULL);
  prv_update_time(localtime(&now));
  prv_update_health();
  prv_battery(battery_state_service_peek());

  tick_timer_service_subscribe(MINUTE_UNIT, prv_tick);
  battery_state_service_subscribe(prv_battery);
#if defined(PBL_HEALTH)
  health_service_events_subscribe(prv_health_event, NULL);
#endif
  app_message_register_inbox_received(prv_inbox);
  app_message_register_outbox_failed(prv_outbox_failed);
  app_message_open(64, 64);
  prv_request();

  window_stack_push(s_window, true);
}

static void prv_deinit(void) {
  window_destroy(s_window);
  fonts_unload_custom_font(s_clock_font);
}

int main(void) {
  prv_init();
  app_event_loop();
  prv_deinit();
}
