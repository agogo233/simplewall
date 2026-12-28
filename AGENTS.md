# AGENTS.md — simplewall fork

This file is the canonical, repository-wide instruction set for AI agents
working in this repository. `CLAUDE.md` and `GROK.md` point here.

## What this repository is

A fork of [henrypp/simplewall](https://github.com/henrypp/simplewall)
(v3.9.3) with local hardening and performance fixes, kept mergeable with
upstream:

- `master` tracks upstream plus the fork's local changes;
  `origin` is the fork remote, `upstream` is henrypp/simplewall.
- The `routine` library is **vendored** under `routine/src/` (upstream uses
  submodules; this fork has no `.gitmodules`).

## Layout

- `src/` — application sources (C, plus `uwp.cpp` for CppWinRT).
- `routine/src/` — vendored routine library (single shared codebase).
- `bin/` — shipped data files: `i18n/*.ini` translation sources,
  `simplewall.lng` (compiled, UTF-16LE; regenerate, do not hand-edit),
  `profile_internal.bin/.xml` built-in rules, `Readme.txt`, `History.txt`.
- `VERSION` — upstream download pointers used by the in-app updater.

## Building

- CI (`.github/workflows/build.yml`) builds `Release|x64` and
  `Release|ARM64` with MSBuild (VS2022 / toolset v143) on `windows-latest`.
- `build_locale.py` compiles `bin/i18n/*.ini` into `bin/simplewall.lng`.
- `build.bat` / `build_simplewall_rules.bat` invoke the external sibling
  `builder` checkout; they are optional local tooling, not part of CI.

## Fork-specific behaviour (do not "fix" back to upstream without checking)

- Autostart uses a scheduled task (`SimplewallAutostart`, logon trigger,
  10 s delay, highest privileges) instead of the HKCU Run key.
- The "Encrypted" profile type is deprecated: new saves are compressed,
  old encrypted profiles remain readable.
- Signature verification and network resolution are asynchronous and
  cached; UI updates for them are marshalled to the window thread.
- The tray icon is re-ensured by a timer after boot (issue #1844) —
  startup races are expected, not a sign of a hung process.

## Conventions for changes

- Keep edits minimal and local; match the surrounding style
  (tabs, `ALL_CAPS` macros, `_app_`/`_r_` prefixes).
- New user-visible strings: add the `IDS_` id to `src/resource.h` and
  `src/resource.rc`, then regenerate `bin/simplewall.lng` with
  `build_locale.py` and update `VERSION` to match its timestamp.
- Sync user-facing notes in `CHANGELOG.md` and `bin/History.txt`.
- Do not compile locally in agent sessions; rely on CI for verification.
