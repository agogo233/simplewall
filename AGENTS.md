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
- `VERSION` — build-time record of version/language/rules timestamps plus
  upstream URLs. The in-app updater uses the hardcoded URL in
  `routine/src/rapp.h` (`_r_app_getupdate_url`), not this file; with the
  automatic update check disabled (below) it is purely informational.

## Building

- CI (`.github/workflows/build.yml`) builds `Release|x64` (published) and
  `Release|ARM64` (compile check only) with MSBuild (VS2022 / toolset v143)
  on `windows-latest`.
- `build_locale.py` compiles `bin/i18n/*.ini` into `bin/simplewall.lng`;
  CI stamps it with the `language=` timestamp recorded in `VERSION`
  (via `--timestamp`) instead of the checkout-time mtime.
- `build_simplewall_rules.bat` (with `strip_lznt1_terminator.ps1`) invokes
  the external sibling `builder` checkout and is the only regeneration path
  for `bin/profile_internal.bin`; optional local tooling, not part of CI.

## Fork-specific behaviour (do not "fix" back to upstream without checking)

- Autostart uses a scheduled task (`SimplewallAutostart`, logon trigger,
  10 s delay, highest privileges) instead of the HKCU Run key.
- The "Encrypted" profile type is deprecated: new saves are compressed,
  old encrypted profiles remain readable.
- Signature verification and network resolution are asynchronous and
  cached; UI updates for them are marshalled to the window thread.
- The tray icon is re-ensured by a timer after boot (issue #1844) —
  startup races are expected, not a sign of a hung process.
- The vendored routine contains one local modification: `_r_obj_swapreference`
  (routine.c) with corrected reference semantics (the new value is referenced
  *before* the swap so the caller's input reference is consumed, then the old
  value is released; `log.c` and `notifications.c` rely on that contract).
  If re-syncing routine from upstream, preserve this fix — upstream still has
  the buggy version.
- The automatic update check at startup is disabled (`APP_HAVE_UPDATES`
  removed from the vcxproj); the manual "Check for updates" menu item remains
  and still points at the upstream release page.
- `APP_BETA` is removed: release builds report version type "Release".
- The search bar's regex/case buttons are removed (upstream disabled them;
  the leftover hit-test paths were dead and produced wrong hit rects).
- Log writing is cached per WFP layer id to avoid a WMI round trip per
  netevent (static cache in `log.c`, netevent-thread only).
- UDP traffic measurement (`udp_stats_stop`) joins the consumer thread with
  a 10 s timeout instead of `INFINITE`, mirroring the file monitor stop.

## Conventions for changes

- Keep edits minimal and local; match the surrounding style
  (tabs, `ALL_CAPS` macros, `_app_`/`_r_` prefixes).
- New user-visible strings: add the `IDS_` id to `src/resource.h` and
  `src/resource.rc`, then regenerate `bin/simplewall.lng` with
  `build_locale.py` and update `VERSION` to match its timestamp.
- Sync user-facing notes in `CHANGELOG.md` and `bin/History.txt`.
- Do not compile locally in agent sessions; rely on CI for verification.
