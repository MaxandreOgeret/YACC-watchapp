# YACC watchapp

A Pebble Time 2 companion app for [YACC](../YACC). The main screen shows today's calorie total
and a list of your favorite and recently logged foods; picking one opens a serving picker and an
on-screen keypad, and the entry lands in the phone's diary under the meal the time of day
suggests. The heavy lifting stays on the phone; the watch only shows lists and reports the pick.

The list takes both buttons and touch: up/down or a vertical drag moves the selection, select or
a tap on the selected row opens the editor. On the keypad, digits are tapped (or the value stepped
with up/down), and select or a tap on the value line confirms. Favorites carry a yellow edge bar.

## How it talks to the phone

The watchapp exchanges AppMessage dictionaries with the YACC Android app, one message per line.
Amounts travel as int32 tenths of a unit, so one keypad decimal survives the trip.

| Direction      | Payload                                        | Meaning                       |
| -------------- | ---------------------------------------------- | ----------------------------- |
| watch -> phone | `{CMD:1}`                                      | Request the food list         |
| watch -> phone | `{CMD:2, INDEX:i, AMOUNT:a, PORTION:p}`        | Log item `i`: `a` tenths of its own unit, or `a` tenths of a count of portion `p`; without AMOUNT, the last logged amount |
| watch -> phone | `{CMD:3, INDEX:i}`                             | Request item `i`'s portions   |
| phone -> watch | `{COUNT:n, KIND:k, KCAL:t}`                    | A list of `n` follows; KIND 1 = foods (with today's total), KIND 2 = portions |
| phone -> watch | `{INDEX, KIND:1, NAME, DETAIL, FAV, AMOUNT}`   | One food row                  |
| phone -> watch | `{INDEX, KIND:2, NAME, DETAIL, AMOUNT, PORTION}` | One portion row; PORTION is the phone's portion id, echoed back on log |
| phone -> watch | `{RESULT:0\|1, NAME, KCAL}`                    | Log outcome and the new total |

`PORTION` carries the phone's own portion id rather than a list position, so a pick against a
list that changed in the meantime fails with `RESULT:0` instead of logging the wrong weight.
An empty portion list (recipes, foods without named portions) sends the watch straight to the
keypad.

The Android side is YACC's `PebbleService`, reached through PebbleKit Android 2 via the Pebble
companion app; `package.json` names `com.mog.yacc` as the companion. Do not add a `src/pkjs`
JS component: a bundled JS component takes over message routing in the companion app, cutting
the Android app out.

## Building

Needs the [Pebble SDK](https://developer.repebble.com/sdk/) (`uv tool install pebble-tool`, then
`pebble sdk install latest`).

```
pebble build
pebble install --emulator emery
```

`emery` is the Pebble Time 2 platform and the only build target. Useful while iterating:

```
pebble emu-button --emulator emery click select
pebble emu-button --emulator emery --duration 700 click select
pebble screenshot --emulator emery shot.png
pebble logs --emulator emery
```

Use `--duration` for long presses; separate `push` and `release` commands corrupt the emulator's
button state. Touch cannot be injected into the emulator, so touch paths need a real watch.

To install on a watch, use `pebble install --phone <phone-ip>` with the developer connection
enabled in the Pebble mobile app. When the watch's Wi-Fi route is down but the phone is on USB,
`adb forward tcp:9000 tcp:9000` and install with `--phone localhost`.
