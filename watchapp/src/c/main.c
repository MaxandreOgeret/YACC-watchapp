#include <pebble.h>

// Protocol with the YACC Android app, one AppMessage dictionary per line:
//   watch -> phone  {CMD:1}                      request the list
//   watch -> phone  {CMD:2, INDEX:i}             log item i at its last amount
//   watch -> phone  {CMD:2, INDEX:i, AMOUNT:a, PORTION:p}
//                       log a tenths of the food's unit, or a counts of
//                       portion p (a portion row's PORTION id)
//   watch -> phone  {CMD:3, INDEX:i}             request item i's portions
//   watch -> phone  {CMD:4}                      undo the last watch log
//   phone -> watch  {COUNT:n, KIND:k, KCAL:t, MEAL:m}  a list of n follows;
//                       KIND 1 = foods (KCAL = today's total, MEAL = the meal
//                       the time of day suggests), KIND 2 = portions
//   phone -> watch  {INDEX, KIND, NAME, DETAIL, FAV, AMOUNT}    one food row
//   phone -> watch  {INDEX, KIND, NAME, DETAIL, AMOUNT, PORTION} one portion
//   phone -> watch  {RESULT:0|1, NAME, KCAL}     log or undo outcome and total
// CMD 2 also carries MEAL when the user picked one; without it the phone
// falls back to its own time-of-day default.
enum { CMD_GET_RECENT = 1, CMD_LOG = 2, CMD_GET_PORTIONS = 3, CMD_UNDO = 4 };
enum { KIND_FOODS = 1, KIND_PORTIONS = 2 };

#define MAX_ITEMS 20
#define MAX_PORTIONS 12
#define NAME_LEN 32
#define DETAIL_LEN 24
#define HEADER_H 36
#define CELL_H 44
#define VALUE_LEN 8
// A finger travelling further than this is scrolling, not tapping.
#define DRAG_SLOP 8
#define LONG_PRESS_MS 500

static Window *s_menu_window;
static MenuLayer *s_menu;
static TextLayer *s_header;
static char s_header_text[24];

static Window *s_unit_window;
static MenuLayer *s_unit_menu;

static Window *s_keypad_window;
static Layer *s_keypad_layer;

static Window *s_result_window;
static TextLayer *s_result_layer;
static char s_result_text[NAME_LEN + 64];
static AppTimer *s_result_timer;
// A fresh successful log can be undone while its result screen is up.
static bool s_undo_ok;
static bool s_undo_sent;

static char s_names[MAX_ITEMS][NAME_LEN];
static char s_details[MAX_ITEMS][DETAIL_LEN];
static bool s_favs[MAX_ITEMS];
static int s_amounts[MAX_ITEMS];
static int s_count;
static bool s_loaded;
static int s_kcal = -1;
/**
 * Daily calorie target from the phone; 0 means none. It accompanies every
 * KCAL value on the wire, with 0 spelling "cleared", so a plain
 * present-then-store read is enough.
 */
static int s_target;
static char s_status[32] = "Fetching...";

static char s_portion_names[MAX_PORTIONS][NAME_LEN];
static char s_portion_details[MAX_PORTIONS][DETAIL_LEN];
static int s_portion_amounts[MAX_PORTIONS];
static int s_portion_ids[MAX_PORTIONS];
static int s_portion_count;
static bool s_portions_loaded;

// The item being edited and the portion chosen for it; portion -1 means the
// amount is typed straight in the food's own unit.
static int s_edit_index = -1;
static int s_edit_portion = -1;
static char s_value[VALUE_LEN];

// Meal the log lands in. Preset from the list head; -1 until one arrives
// (an old companion), in which case the bar hides and the phone decides.
// Names must match Db.MEALS on the phone.
static int s_meal = -1;
static const char *MEALS[] = {"Breakfast", "Lunch", "Dinner", "Snacks"};

static int16_t s_touch_start_x;
static int16_t s_touch_start_y;
static bool s_touch_dragging;
static bool s_touch_consumed;
static int16_t s_touch_last_step_y;
static AppTimer *s_long_press_timer;

static void prv_open_editor(int row);
static void prv_open_keypad(int portion);

// --- Outgoing messages ---

static void prv_send(int cmd, int index, int amount_tenths, int portion_id, int meal) {
  DictionaryIterator *iter;
  if (app_message_outbox_begin(&iter) != APP_MSG_OK) {
    return;
  }
  dict_write_int32(iter, MESSAGE_KEY_CMD, cmd);
  if (cmd == CMD_LOG || cmd == CMD_GET_PORTIONS) {
    dict_write_int32(iter, MESSAGE_KEY_INDEX, index);
  }
  if (amount_tenths > 0) {
    dict_write_int32(iter, MESSAGE_KEY_AMOUNT, amount_tenths);
  }
  if (portion_id > 0) {
    dict_write_int32(iter, MESSAGE_KEY_PORTION, portion_id);
  }
  if (meal >= 0) {
    dict_write_int32(iter, MESSAGE_KEY_MEAL, meal);
  }
  app_message_outbox_send();
}

// --- Value buffer (the keypad's number) ---

static int prv_value_tenths(void) {
  int whole = 0;
  int frac = -1;
  for (const char *p = s_value; *p; p++) {
    if (*p == '.') {
      frac = 0;
    } else if (frac < 0) {
      whole = whole * 10 + (*p - '0');
    } else {
      frac = *p - '0';
    }
  }
  return whole * 10 + (frac < 0 ? 0 : frac);
}

static void prv_value_set_tenths(int tenths) {
  if (tenths < 0) {
    tenths = 0;
  }
  if (tenths > 99999) {
    tenths = 99999;  // Keypad entry stops at 9999.9 too.
  }
  if (tenths % 10 == 0) {
    snprintf(s_value, sizeof(s_value), "%d", tenths / 10);
  } else {
    snprintf(s_value, sizeof(s_value), "%d.%d", tenths / 10, tenths % 10);
  }
}

static void prv_value_key(char key) {
  size_t len = strlen(s_value);
  if (key == '<') {
    if (len > 0) {
      s_value[len - 1] = '\0';
    }
    return;
  }
  if (key == '.') {
    if (strchr(s_value, '.') || len + 2 >= VALUE_LEN) {
      return;
    }
    if (len == 0) {
      strcpy(s_value, "0.");
    } else {
      s_value[len] = '.';
      s_value[len + 1] = '\0';
    }
    return;
  }
  const char *dot = strchr(s_value, '.');
  if (dot && s_value + len - dot > 1) {
    return;  // One decimal is all the protocol carries.
  }
  if (!dot && len >= 4) {
    return;  // 9999 is already an implausible meal.
  }
  if (len + 1 >= VALUE_LEN) {
    return;
  }
  if (len == 1 && s_value[0] == '0') {
    s_value[0] = key;  // "07" was meant as "7".
    return;
  }
  s_value[len] = key;
  s_value[len + 1] = '\0';
}

// --- Main list window ---

// One line of standing: the total, or the distance to the target when one is
// set. Short on purpose: the header is GOTHIC_24_BOLD in 200 px.
static void prv_kcal_line(char *buf, size_t len) {
  if (s_kcal < 0) {
    snprintf(buf, len, "Today: --");
  } else if (s_target <= 0) {
    snprintf(buf, len, "Today: %d kcal", s_kcal);
  } else if (s_kcal <= s_target) {
    snprintf(buf, len, "%d left", s_target - s_kcal);
  } else {
    snprintf(buf, len, "%d over", s_kcal - s_target);
  }
}

static void prv_update_header(void) {
  prv_kcal_line(s_header_text, sizeof(s_header_text));
  text_layer_set_text(s_header, s_header_text);
}

static uint16_t prv_num_rows(MenuLayer *layer, uint16_t section, void *ctx) {
  return s_loaded && s_count > 0 ? s_count : 1;
}

static int16_t prv_cell_height(MenuLayer *layer, MenuIndex *index, void *ctx) {
  return CELL_H;
}

static void prv_draw_row(GContext *gctx, const Layer *cell, MenuIndex *index, void *ctx) {
  if (!(s_loaded && s_count > 0)) {
    menu_cell_basic_draw(gctx, cell, s_status, s_loaded ? NULL : "Select to retry", NULL);
    return;
  }
  int row = index->row;
  // menu_cell_basic_draw anchors the subtitle to the bottom of the cell,
  // leaving a visible gap under the name. Draw both lines ourselves so the
  // detail sits right below it; the menu layer has already set the text
  // color for the row's selection state. Negative y offsets swallow the
  // fonts' internal top padding.
  GRect area = layer_get_bounds(cell);
  graphics_draw_text(gctx, s_names[row], fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD),
                     GRect(8, -4, area.size.w - 16, 28),
                     GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
  graphics_draw_text(gctx, s_details[row], fonts_get_system_font(FONT_KEY_GOTHIC_18),
                     GRect(8, 18, area.size.w - 16, 24),
                     GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
  if (s_favs[row]) {
    graphics_context_set_fill_color(gctx, GColorChromeYellow);
    graphics_fill_rect(gctx, GRect(0, 0, 4, area.size.h), 0, GCornerNone);
  }
}

static void prv_select(MenuLayer *layer, MenuIndex *index, void *ctx) {
  if (s_loaded && s_count > 0) {
    prv_open_editor(index->row);
  } else if (!s_loaded) {
    prv_send(CMD_GET_RECENT, 0, 0, 0, -1);
  }
}

// --- Unit / portion picker window ---

static void prv_open_editor(int row) {
  s_edit_index = row;
  s_portion_count = 0;
  s_portions_loaded = false;
  prv_send(CMD_GET_PORTIONS, row, 0, 0, -1);
  window_stack_push(s_unit_window, true);
}

static uint16_t prv_unit_num_rows(MenuLayer *layer, uint16_t section, void *ctx) {
  return 1 + (s_portions_loaded ? s_portion_count : 1);
}

static void prv_unit_draw_row(GContext *gctx, const Layer *cell, MenuIndex *index,
                              void *ctx) {
  if (index->row == 0) {
    menu_cell_basic_draw(gctx, cell, "Type amount",
                         s_edit_index >= 0 ? s_details[s_edit_index] : NULL, NULL);
  } else if (!s_portions_loaded) {
    menu_cell_basic_draw(gctx, cell, "Fetching portions...", NULL, NULL);
  } else {
    menu_cell_basic_draw(gctx, cell, s_portion_names[index->row - 1],
                         s_portion_details[index->row - 1], NULL);
  }
}

static void prv_unit_select(MenuLayer *layer, MenuIndex *index, void *ctx) {
  if (index->row == 0) {
    prv_open_keypad(-1);
  } else if (s_portions_loaded) {
    prv_open_keypad(index->row - 1);
  }
}

// --- Keypad window ---

static const char KEYPAD[4][3] = {
  {'7', '8', '9'},
  {'4', '5', '6'},
  {'1', '2', '3'},
  {'.', '0', '<'},
};

#define KEYPAD_TOP 40
// Meal bar between the value line and the keys; hidden while no default has
// arrived from the phone.
#define MEAL_H 26
#define KEYS_TOP (KEYPAD_TOP + MEAL_H)

static void prv_cycle_meal(void) {
  if (s_meal >= 0) {
    s_meal = (s_meal + 1) % 4;
    layer_mark_dirty(s_keypad_layer);
  }
}

static void prv_open_keypad(int portion) {
  s_edit_portion = portion;
  if (portion >= 0) {
    strcpy(s_value, "1");
  } else if (s_edit_index >= 0 && s_amounts[s_edit_index] > 0) {
    prv_value_set_tenths(s_amounts[s_edit_index]);
  } else {
    s_value[0] = '\0';
  }
  // Straight from long-press when there are no portions: the picker window
  // underneath would only offer the one row the keypad already covers.
  window_stack_remove(s_unit_window, false);
  if (!window_stack_contains_window(s_keypad_window)) {
    window_stack_push(s_keypad_window, true);
  } else {
    layer_mark_dirty(s_keypad_layer);
  }
}

static void prv_keypad_draw(Layer *layer, GContext *gctx) {
  GRect bounds = layer_get_bounds(layer);
  int cell_w = bounds.size.w / 3;
  int cell_h = (bounds.size.h - KEYS_TOP) / 4;

  graphics_context_set_fill_color(gctx, GColorJaegerGreen);
  graphics_fill_rect(gctx, GRect(0, 0, bounds.size.w, KEYPAD_TOP), 0, GCornerNone);
  graphics_context_set_text_color(gctx, GColorWhite);
  char shown[VALUE_LEN + DETAIL_LEN];
  const char *unit = s_edit_portion >= 0
      ? s_portion_names[s_edit_portion] : "";
  snprintf(shown, sizeof(shown), "%s %s", s_value[0] ? s_value : "_", unit);
  graphics_draw_text(gctx, shown, fonts_get_system_font(FONT_KEY_GOTHIC_28_BOLD),
                     GRect(0, 2, bounds.size.w, KEYPAD_TOP - 4),
                     GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);

  if (s_meal >= 0) {
    graphics_context_set_fill_color(gctx, GColorLightGray);
    graphics_fill_rect(gctx, GRect(0, KEYPAD_TOP, bounds.size.w, MEAL_H), 0, GCornerNone);
    graphics_context_set_text_color(gctx, GColorBlack);
    char meal_line[24];
    snprintf(meal_line, sizeof(meal_line), "> %s <", MEALS[s_meal]);
    graphics_draw_text(gctx, meal_line, fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD),
                       GRect(0, KEYPAD_TOP - 1, bounds.size.w, MEAL_H),
                       GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
  }

  graphics_context_set_text_color(gctx, GColorBlack);
  graphics_context_set_stroke_color(gctx, GColorLightGray);
  for (int r = 0; r < 4; r++) {
    for (int c = 0; c < 3; c++) {
      GRect key = GRect(c * cell_w, KEYS_TOP + r * cell_h, cell_w, cell_h);
      graphics_draw_rect(gctx, key);
      char label[2] = {KEYPAD[r][c], '\0'};
      graphics_draw_text(gctx, KEYPAD[r][c] == '<' ? "DEL" : label,
                         fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD),
                         GRect(key.origin.x, key.origin.y + cell_h / 2 - 16,
                               key.size.w, 32),
                         GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
    }
  }
}

static void prv_keypad_confirm(void) {
  int tenths = prv_value_tenths();
  if (tenths <= 0 || s_edit_index < 0) {
    return;
  }
  int portion_id = s_edit_portion >= 0 ? s_portion_ids[s_edit_portion] : 0;
  prv_send(CMD_LOG, s_edit_index, tenths, portion_id, s_meal);
  window_stack_remove(s_keypad_window, true);
  s_edit_index = -1;
  s_edit_portion = -1;
}

static void prv_keypad_step(int direction) {
  int step = s_edit_portion >= 0 ? 10 : 50;
  prv_value_set_tenths(prv_value_tenths() + direction * step);
  layer_mark_dirty(s_keypad_layer);
}

static void prv_keypad_up(ClickRecognizerRef recognizer, void *context) {
  prv_keypad_step(1);
}

static void prv_keypad_down(ClickRecognizerRef recognizer, void *context) {
  prv_keypad_step(-1);
}

static void prv_keypad_ok(ClickRecognizerRef recognizer, void *context) {
  prv_keypad_confirm();
}

static void prv_keypad_meal(ClickRecognizerRef recognizer, void *context) {
  prv_cycle_meal();
}

static void prv_keypad_click_config(void *context) {
  window_single_click_subscribe(BUTTON_ID_UP, prv_keypad_up);
  window_single_repeating_click_subscribe(BUTTON_ID_UP, 150, prv_keypad_up);
  window_single_click_subscribe(BUTTON_ID_DOWN, prv_keypad_down);
  window_single_repeating_click_subscribe(BUTTON_ID_DOWN, 150, prv_keypad_down);
  window_single_click_subscribe(BUTTON_ID_SELECT, prv_keypad_ok);
  // Short select confirms; holding it steps through the meals instead.
  window_long_click_subscribe(BUTTON_ID_SELECT, 400, prv_keypad_meal, NULL);
}

// --- Incoming messages ---

static void prv_pop_result(void *data) {
  s_result_timer = NULL;
  s_undo_ok = false;
  window_stack_remove(s_result_window, true);
}

static void prv_undo(void) {
  if (!s_undo_ok) {
    return;
  }
  s_undo_ok = false;
  s_undo_sent = true;
  if (s_result_timer) {
    app_timer_cancel(s_result_timer);
    s_result_timer = NULL;
  }
  text_layer_set_text(s_result_layer, "Undoing...");
  prv_send(CMD_UNDO, 0, 0, 0, -1);
}

static void prv_result_select(ClickRecognizerRef recognizer, void *context) {
  prv_undo();
}

static void prv_result_click_config(void *context) {
  window_single_click_subscribe(BUTTON_ID_SELECT, prv_result_select);
}

static void prv_inbox(DictionaryIterator *iter, void *ctx) {
  Tuple *kind_t = dict_find(iter, MESSAGE_KEY_KIND);
  int kind = kind_t ? kind_t->value->int32 : KIND_FOODS;

  Tuple *target = dict_find(iter, MESSAGE_KEY_TARGET);
  if (target) {
    s_target = target->value->int32;
  }
  Tuple *kcal = dict_find(iter, MESSAGE_KEY_KCAL);
  if (kcal) {
    s_kcal = kcal->value->int32;
    prv_update_header();
  }

  Tuple *count = dict_find(iter, MESSAGE_KEY_COUNT);
  if (count) {
    if (kind == KIND_PORTIONS) {
      s_portion_count = 0;
      s_portions_loaded = true;
      if (count->value->int32 == 0
          && window_stack_get_top_window() == s_unit_window) {
        prv_open_keypad(-1);
      } else {
        menu_layer_reload_data(s_unit_menu);
      }
    } else {
      s_count = 0;
      s_loaded = true;
      Tuple *meal = dict_find(iter, MESSAGE_KEY_MEAL);
      if (meal) {
        s_meal = meal->value->int32 % 4;
      }
      if (count->value->int32 == 0) {
        strncpy(s_status, "Nothing to log yet", sizeof(s_status));
      }
      menu_layer_reload_data(s_menu);
    }
    return;
  }

  Tuple *result = dict_find(iter, MESSAGE_KEY_RESULT);
  if (result) {
    Tuple *name = dict_find(iter, MESSAGE_KEY_NAME);
    const char *n = name ? name->value->cstring : "";
    bool undone = s_undo_sent;
    s_undo_sent = false;
    if (result->value->int32) {
      // Right after logging is the moment the standing matters most, so the
      // result screen carries the same left/over line as the header.
      char line[24];
      prv_kcal_line(line, sizeof(line));
      if (undone) {
        snprintf(s_result_text, sizeof(s_result_text), "Removed\n%s\n\n%s", n, line);
        s_undo_ok = false;
      } else if (s_kcal >= 0) {
        snprintf(s_result_text, sizeof(s_result_text),
                 "Logged\n%s\n\n%s\nPress to undo", n, line);
        s_undo_ok = true;
      } else {
        snprintf(s_result_text, sizeof(s_result_text), "Logged\n%s\nPress to undo", n);
        s_undo_ok = true;
      }
      vibes_short_pulse();
    } else {
      snprintf(s_result_text, sizeof(s_result_text), "Failed");
      s_undo_ok = false;
    }
    if (!window_stack_contains_window(s_result_window)) {
      window_stack_push(s_result_window, true);
    }
    text_layer_set_text(s_result_layer, s_result_text);
    if (s_result_timer) {
      app_timer_cancel(s_result_timer);
    }
    // The undo offer stays up longer than a plain confirmation.
    s_result_timer = app_timer_register(s_undo_ok ? 3000 : 1500, prv_pop_result, NULL);
    return;
  }

  Tuple *index = dict_find(iter, MESSAGE_KEY_INDEX);
  Tuple *name = dict_find(iter, MESSAGE_KEY_NAME);
  if (!index || !name) {
    return;
  }
  int i = index->value->int32;
  Tuple *detail = dict_find(iter, MESSAGE_KEY_DETAIL);
  Tuple *amount = dict_find(iter, MESSAGE_KEY_AMOUNT);

  if (kind == KIND_PORTIONS) {
    Tuple *portion = dict_find(iter, MESSAGE_KEY_PORTION);
    if (i >= MAX_PORTIONS || !portion) {
      return;
    }
    strncpy(s_portion_names[i], name->value->cstring, NAME_LEN - 1);
    s_portion_names[i][NAME_LEN - 1] = '\0';
    strncpy(s_portion_details[i], detail ? detail->value->cstring : "", DETAIL_LEN - 1);
    s_portion_details[i][DETAIL_LEN - 1] = '\0';
    s_portion_amounts[i] = amount ? amount->value->int32 : 0;
    s_portion_ids[i] = portion->value->int32;
    if (i >= s_portion_count) {
      s_portion_count = i + 1;
    }
    menu_layer_reload_data(s_unit_menu);
    return;
  }

  if (i >= MAX_ITEMS) {
    return;
  }
  strncpy(s_names[i], name->value->cstring, NAME_LEN - 1);
  s_names[i][NAME_LEN - 1] = '\0';
  strncpy(s_details[i], detail ? detail->value->cstring : "", DETAIL_LEN - 1);
  s_details[i][DETAIL_LEN - 1] = '\0';
  Tuple *fav = dict_find(iter, MESSAGE_KEY_FAV);
  s_favs[i] = fav && fav->value->int32;
  s_amounts[i] = amount ? amount->value->int32 : 0;
  if (i >= s_count) {
    s_count = i + 1;
  }
  menu_layer_reload_data(s_menu);
}

static void prv_outbox_failed(DictionaryIterator *iter, AppMessageResult reason, void *ctx) {
  s_loaded = false;
  strncpy(s_status, "Phone not reachable", sizeof(s_status));
  menu_layer_reload_data(s_menu);
}

// --- Touch ---

// Tap selects a row, a second tap on the selected row activates it; two taps
// so a stray touch cannot log anything. Holding still on a row opens the
// amount editor, like a long select press. Vertical drags step the selection.
static void prv_touch_menu(MenuLayer *menu, int origin_y, const TouchEvent *event,
                           void (*activate)(int row), void (*hold)(int row)) {
  if (event->type == TouchEvent_PositionUpdate) {
    if (abs(event->y - s_touch_start_y) > DRAG_SLOP) {
      s_touch_dragging = true;
      if (s_long_press_timer) {
        app_timer_cancel(s_long_press_timer);
        s_long_press_timer = NULL;
      }
    }
    if (s_touch_dragging) {
      int16_t delta = event->y - s_touch_last_step_y;
      while (delta <= -CELL_H / 2) {
        menu_layer_set_selected_next(menu, false, MenuRowAlignCenter, true);
        s_touch_last_step_y -= CELL_H / 2;
        delta = event->y - s_touch_last_step_y;
      }
      while (delta >= CELL_H / 2) {
        menu_layer_set_selected_next(menu, true, MenuRowAlignCenter, true);
        s_touch_last_step_y += CELL_H / 2;
        delta = event->y - s_touch_last_step_y;
      }
    }
    return;
  }
  if (event->type != TouchEvent_Liftoff || s_touch_dragging || s_touch_consumed) {
    return;
  }
  if (event->y < origin_y) {
    return;
  }
  GPoint offset = scroll_layer_get_content_offset(menu_layer_get_scroll_layer(menu));
  int row = (event->y - origin_y - offset.y) / CELL_H;
  uint16_t rows = menu_layer_get_selected_index(menu).section == 0
      ? prv_num_rows(menu, 0, NULL) : 0;
  (void) rows;
  MenuIndex selected = menu_layer_get_selected_index(menu);
  if (row < 0) {
    return;
  }
  if (selected.row == (uint16_t) row) {
    activate(row);
  } else {
    menu_layer_set_selected_index(menu, MenuIndex(0, row), MenuRowAlignCenter, true);
  }
  (void) hold;
}

static void prv_activate_main(int row) {
  if (s_loaded && row < s_count) {
    prv_open_editor(row);
  }
}

static void prv_activate_unit(int row) {
  if (row == 0) {
    prv_open_keypad(-1);
  } else if (s_portions_loaded && row - 1 < s_portion_count) {
    prv_open_keypad(row - 1);
  }
}

static void prv_long_press_fire(void *data) {
  s_long_press_timer = NULL;
  if (window_stack_get_top_window() != s_menu_window
      || s_touch_dragging || !(s_loaded && s_count > 0)) {
    return;
  }
  GPoint offset = scroll_layer_get_content_offset(menu_layer_get_scroll_layer(s_menu));
  int row = (s_touch_start_y - HEADER_H - offset.y) / CELL_H;
  if (row < 0 || row >= s_count) {
    return;
  }
  s_touch_consumed = true;
  menu_layer_set_selected_index(s_menu, MenuIndex(0, row), MenuRowAlignCenter, false);
  prv_open_editor(row);
}

static void prv_touch_keypad(const TouchEvent *event) {
  if (event->type != TouchEvent_Liftoff || s_touch_consumed) {
    return;
  }
  GRect bounds = layer_get_bounds(s_keypad_layer);
  if (event->y < KEYPAD_TOP) {
    prv_keypad_confirm();  // The value line doubles as the OK key.
    return;
  }
  if (event->y < KEYS_TOP) {
    prv_cycle_meal();
    return;
  }
  int cell_w = bounds.size.w / 3;
  int cell_h = (bounds.size.h - KEYS_TOP) / 4;
  int c = event->x / cell_w;
  int r = (event->y - KEYS_TOP) / cell_h;
  if (r >= 0 && r < 4 && c >= 0 && c < 3) {
    prv_value_key(KEYPAD[r][c]);
    layer_mark_dirty(s_keypad_layer);
  }
}

static void prv_touch(const TouchEvent *event, void *context) {
  if (event->type == TouchEvent_Touchdown) {
    s_touch_start_x = event->x;
    s_touch_start_y = event->y;
    s_touch_last_step_y = event->y;
    s_touch_dragging = false;
    s_touch_consumed = false;
    if (window_stack_get_top_window() == s_menu_window) {
      if (s_long_press_timer) {
        app_timer_cancel(s_long_press_timer);
      }
      s_long_press_timer = app_timer_register(LONG_PRESS_MS, prv_long_press_fire, NULL);
    }
    return;
  }
  if (event->type == TouchEvent_Liftoff && s_long_press_timer) {
    app_timer_cancel(s_long_press_timer);
    s_long_press_timer = NULL;
  }

  Window *top = window_stack_get_top_window();
  if (top == s_menu_window && s_loaded && s_count > 0) {
    prv_touch_menu(s_menu, HEADER_H, event, prv_activate_main, NULL);
  } else if (top == s_unit_window) {
    prv_touch_menu(s_unit_menu, 0, event, prv_activate_unit, NULL);
  } else if (top == s_keypad_window) {
    prv_touch_keypad(event);
  } else if (top == s_result_window && event->type == TouchEvent_Liftoff) {
    prv_undo();
  }
}

// --- Windows ---

static void prv_menu_window_load(Window *window) {
  Layer *root = window_get_root_layer(window);
  GRect bounds = layer_get_bounds(root);

  s_header = text_layer_create(GRect(0, 0, bounds.size.w, HEADER_H));
  text_layer_set_background_color(s_header, GColorJaegerGreen);
  text_layer_set_text_color(s_header, GColorWhite);
  text_layer_set_font(s_header, fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD));
  text_layer_set_text_alignment(s_header, GTextAlignmentCenter);
  layer_add_child(root, text_layer_get_layer(s_header));
  prv_update_header();

  s_menu = menu_layer_create(
      GRect(0, HEADER_H, bounds.size.w, bounds.size.h - HEADER_H));
  menu_layer_set_callbacks(s_menu, NULL, (MenuLayerCallbacks) {
    .get_num_rows = prv_num_rows,
    .get_cell_height = prv_cell_height,
    .draw_row = prv_draw_row,
    .select_click = prv_select,
  });
  menu_layer_set_highlight_colors(s_menu, GColorJaegerGreen, GColorWhite);
  menu_layer_set_click_config_onto_window(s_menu, window);
  layer_add_child(root, menu_layer_get_layer(s_menu));
}

static void prv_menu_window_unload(Window *window) {
  menu_layer_destroy(s_menu);
  text_layer_destroy(s_header);
}

static uint16_t prv_unit_rows_cb(MenuLayer *l, uint16_t s, void *ctx) {
  return prv_unit_num_rows(l, s, ctx);
}

static void prv_unit_window_load(Window *window) {
  Layer *root = window_get_root_layer(window);
  s_unit_menu = menu_layer_create(layer_get_bounds(root));
  menu_layer_set_callbacks(s_unit_menu, NULL, (MenuLayerCallbacks) {
    .get_num_rows = prv_unit_rows_cb,
    .get_cell_height = prv_cell_height,
    .draw_row = prv_unit_draw_row,
    .select_click = prv_unit_select,
  });
  menu_layer_set_highlight_colors(s_unit_menu, GColorJaegerGreen, GColorWhite);
  menu_layer_set_click_config_onto_window(s_unit_menu, window);
  layer_add_child(root, menu_layer_get_layer(s_unit_menu));
}

static void prv_unit_window_unload(Window *window) {
  menu_layer_destroy(s_unit_menu);
}

static void prv_keypad_window_load(Window *window) {
  Layer *root = window_get_root_layer(window);
  s_keypad_layer = layer_create(layer_get_bounds(root));
  layer_set_update_proc(s_keypad_layer, prv_keypad_draw);
  layer_add_child(root, s_keypad_layer);
  window_set_click_config_provider(window, prv_keypad_click_config);
}

static void prv_keypad_window_unload(Window *window) {
  layer_destroy(s_keypad_layer);
}

static void prv_result_window_load(Window *window) {
  Layer *root = window_get_root_layer(window);
  GRect bounds = layer_get_bounds(root);
  // Tall enough for the undo hint line under the kcal total.
  s_result_layer = text_layer_create(
      GRect(0, bounds.size.h / 8, bounds.size.w, bounds.size.h * 3 / 4));
  text_layer_set_font(s_result_layer, fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD));
  text_layer_set_text_alignment(s_result_layer, GTextAlignmentCenter);
  layer_add_child(root, text_layer_get_layer(s_result_layer));
  window_set_click_config_provider(window, prv_result_click_config);
}

static void prv_result_window_unload(Window *window) {
  text_layer_destroy(s_result_layer);
}

static void prv_init(void) {
  s_menu_window = window_create();
  window_set_window_handlers(s_menu_window, (WindowHandlers) {
    .load = prv_menu_window_load,
    .unload = prv_menu_window_unload,
  });
  s_unit_window = window_create();
  window_set_window_handlers(s_unit_window, (WindowHandlers) {
    .load = prv_unit_window_load,
    .unload = prv_unit_window_unload,
  });
  s_keypad_window = window_create();
  window_set_window_handlers(s_keypad_window, (WindowHandlers) {
    .load = prv_keypad_window_load,
    .unload = prv_keypad_window_unload,
  });
  s_result_window = window_create();
  window_set_window_handlers(s_result_window, (WindowHandlers) {
    .load = prv_result_window_load,
    .unload = prv_result_window_unload,
  });

  app_message_register_inbox_received(prv_inbox);
  app_message_register_outbox_failed(prv_outbox_failed);
  app_message_open(256, 64);

  if (touch_service_is_enabled()) {
    touch_service_subscribe(prv_touch, NULL);
  }

  window_stack_push(s_menu_window, true);
  prv_send(CMD_GET_RECENT, 0, 0, 0, -1);
}

static void prv_deinit(void) {
  touch_service_unsubscribe();
  window_destroy(s_result_window);
  window_destroy(s_keypad_window);
  window_destroy(s_unit_window);
  window_destroy(s_menu_window);
}

int main(void) {
  prv_init();
  app_event_loop();
  prv_deinit();
}
