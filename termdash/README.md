# TermDash

A terminal-style dashboard watchface for the Pebble Time 2, built as a companion to
[YACC](https://github.com/MaxandreOgeret/YACC). Boxed sections show the weather, last night's sleep, the time, the date, today's
calorie total from YACC, steps, heart rate and battery.

Time, date, battery, steps, sleep and heart rate are read on the watch. Steps and sleep refresh
on the minute tick; heart rate also refreshes whenever the health service reports a new reading,
falling back to the raw sensor value when the filtered metric has none. The calorie total and the
weather come from the YACC Android app.

## How it talks to the phone

The face polls YACC's `PebbleService` over AppMessage: `{CMD:1}` on launch, every ten minutes,
and again after ten seconds when a send fails. The phone replies with `{KCAL:n}` plus
`{TEMP:t, COND:s}` when it has a weather reading — condition strings are `CLR`, `FEW`, `CLD`,
`FOG`, `RAIN`, `SNOW` or `STRM`, and the temperature is in Celsius. Weather on the phone side
comes from open-meteo at the phone's IP-derived location, so it is city-accurate and needs no
API key or location permission.

Launch-time polling is what keeps the total fresh: logging from the watchapp closes the face,
and returning to it triggers a new request.

Two constraints to keep in mind when changing this app:

- No `src/pkjs`. A bundled JS component claims message routing in the Pebble companion app, and
  AppMessages would no longer reach the Android app.
- `package.json` must keep the `companionApp` block naming `com.mog.yacc`. The companion routes
  watch-to-phone messages only to the package named there; without it they are dropped without
  an error.

The message keys (`CMD`, `KCAL`, `TEMP`, `COND` as 10000-10003) are assigned from the
`messageKeys` order in `package.json` and mirrored as `FACE_` constants in YACC's
`PebbleProtocol`; changing the list or its order breaks the phone side. `appinfo.json` is
generated when the build is configured, not on every build, so after any `package.json` change
run `pebble clean` before `pebble build` or the `.pbw` ships stale metadata.

## Building

Needs the [Pebble SDK](https://developer.repebble.com/sdk/) (`uv tool install pebble-tool`, then
`pebble sdk install latest`).

```
pebble build
pebble install --emulator emery
pebble screenshot --emulator emery shot.png
```

`emery` is the Pebble Time 2 platform and the only build target. To install on a watch, use
`pebble install --phone <phone-ip>` with the developer connection enabled in the Pebble mobile
app. On the emulator the calorie and weather boxes stay at `--` unless the emulator's phone side
has YACC installed; health values are the emulator's fakes.

## Credits

The clock is rendered in Px437 IBM VGA 8x16 from VileR's
[Oldschool PC Font Pack](https://int10h.org/oldschool-pc-fonts/), used under CC BY-SA 4.0.
Any published build of this face must carry that attribution.
