# Contributing

Thanks for looking. EWatch is built by one person, so replies can take a few days.

## Adding an app

An app is a module.

1. Put its sources in `EWatchOS2.1/src/apps/modules/<name>/`.
2. Guard every hook into the OS with `#if EW_APP_<NAME>`: the registry entry and view, and any
   power-manager, console or init hooks.
3. Add its `Screen` id to `model.h`, unguarded. Ids are the same in every build.
4. Tools that run on a computer for the module go in `EWatchOS2.1/companions/<name>/`.
5. Build it: `EW_APPS="<name>" pio run -e ewatch`. Check nothing else broke with `EW_APPS=all pio run`.

`tools/ew_apps.py` turns `EW_APPS` into the build flags. `macropad` is a short module to copy from.

If your app has to change the OS core in a way the main tree should not take, it is a fork: a long-lived
`fork/<name>` branch that merges `main` regularly. See [docs/branches.md](docs/branches.md).

## Before you open a pull request

- It builds for both boards (`-e ewatch` and `-e ewatch_v20`).
- If it can run in the Mac simulator, say which screens you checked (`tools/ewsim_host`).
- No keys, passwords, phone numbers or home-network addresses. Local secrets go in `secrets/*.local.*`,
  which git ignores; the `*.example.h` files show the format.
- Say "side button" in anything a user reads.

## Bugs

Open an issue with the board version (V2.0 or V2.1), what you flashed (commit and `EW_APPS`), what you
did and what happened. Serial logs from `pio device monitor` help a lot.
