# YACC Pebble apps

Two Pebble Time 2 companions for [YACC](https://github.com/MaxandreOgeret/YACC), the Android
calorie counter. Both talk to YACC's `PebbleService` over AppMessage through the Pebble phone
app; the heavy lifting stays on the phone.

- **[watchapp](watchapp/)** — log food from the wrist: favorites and recent foods, a serving
  keypad, meal picker and undo, with today's total (or what is left of the daily target) in the
  header.
- **[termdash](termdash/)** — a terminal-style dashboard watchface: weather, sleep, time, date,
  steps, heart rate, battery, and today's calories from YACC.

Each directory is a self-contained Pebble project with its own README covering the message
protocol and design notes.

## Building

With the [Rebble tool](https://help.rebble.io/sdk/) and SDK installed:

```
cd watchapp   # or termdash
pebble build
pebble install --emulator emery        # or --phone <ip> with the Pebble app's dev connection
```

After editing `package.json`, run `pebble clean` before building — appinfo is cached at
configure time and stale metadata ships otherwise.

CI builds both projects on every push and pull request: grab the `.pbw` files from a tagged
release, or from the workflow run's artifacts for an untagged commit.
