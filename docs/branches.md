# How the branches are organised

- `main`: the OS and its modules. OS fixes land here first.
- `feat/*`: work in progress. Each one is merged into `main` or deleted.
- `fork/<name>`: an app that has to change the OS core in a way `main` should not take. It merges `main`
  regularly. Today: `fork/ewcraft` (a voxel game with a game pad over NimBLE, which cannot link next to the
  OS's Bluedroid).
- `archive/<name>`: frozen earlier projects, each at the root of its branch so it still checks out and
  builds: `firstos`, `firstos-fable`, `baseos`, `ewatchos21-with-old-apps`, `doom-original`, `3d-racer`,
  `3d-watchface`, `basic-analog`, `basic-digital`, `gallery-face`, `head-face`, `tank-face`, `scrubmarine`,
  `spotify-controller`, `starfox-shooter`, `tunnel-racer`, `tamagotchi`, `llm-ondevice`, `shortsapps`,
  `claudeface-standalone`, `live-stream-app` (the May branch, now the `livestream` module).
- `snapshot/2026-10-09`: everything on disk before the repo was reorganised.

A build can pin a set of modules instead of using `EW_APPS`: put `custom_apps = books pet` in an
`[env:...]` that `extends = env:ewatch`.
