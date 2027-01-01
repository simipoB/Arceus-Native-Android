# Contributing

- **Never commit anything from a game**: no game files, extracted data, rewritten modules (`*.patched.bin`), shaders or shader packs,
  keys, built packages (`.apk`) or signing keys. `.gitignore` covers the usual names; check `git status` before every commit.
- Work in English: code comments, log messages, documentation.
- Red log lines (something unimplemented or wrong) start with `[RED] `.
- Per-game values belong in the game profile (`dm/games/01001F5010DFA000/game.tsv`), not in code. Addresses inside the game's code are
  valid for one build only: gate them on the build ID (see the `touch_menu_build` key and `dm_main_build()`).
