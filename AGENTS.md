# Working on Grabber Woo Edit

Notes for AI coding agents and other contributors. Using Grabber (not changing it) is covered by
`src/dist/common/agent-skill/grabber-cli/SKILL.md`, which ships inside every package.

## Layout

| path | what |
|---|---|
| `src/lib` | core: sources, pages, images, downloads, Library (SQLite), backups, updater |
| `src/gui` | Qt Widgets desktop app (Discover, Library, viewer, AI story) |
| `src/cli` | `Grabber-cli`: legacy flag parser (`cli.cpp`) and command-style `source …` / `source-registry …` |
| `src/sites` | per-site TypeScript models compiled to `model.js`; shared helpers in `helper.ts` |
| `src/dist` | files copied into the package (defaults, themes, the agent skill) |
| `scripts` | build, package, update and test scripts (PowerShell) |
| `docs` | user documentation (mkdocs) |

## Build and test

- Windows: `scripts/build-local.ps1` configures, builds, runs CTest, the site tests and site lint, then stages
  a portable package in `release/`. It needs Qt (`QT_ROOT_DIR`), OpenSSL (`OPENSSL_ROOT_DIR`), MSVC, CMake, Ninja
  and Node in reach.
- C++ tests are Catch2: `lib-tests`, `gui-tests`, `cli-tests`. Run the GUI tests with `QT_QPA_PLATFORM=offscreen`;
  filter by tag, e.g. `gui-tests "[library]~[demo]"` (`[demo]` cases only capture screenshots).
- Site models: `npm --prefix src/sites run build`, then `npx jest` and `npx tslint -p tsconfig.json` in `src/sites`.
- `scripts/test-update-install.ps1 -Package <zip>` proves the updater on a throwaway install.

## Conventions

- C++ outside `src/gui` must pass the CI uncrustify check (`uncrustify.cfg`).
- Source files use CRLF in a Windows checkout; keep each file's line endings.
- Tests assert behaviour a user would notice; names read as sentences.
- A profile (settings, logins, Library, history, stories, the AI key) is personal data: never commit one,
  never copy one into a package, and never run package tests inside a live install.
- CLI output that scripts read stays stable: add fields or commands, do not rename or remove them. With `-j`,
  stdout carries JSON only. Exit codes: 0 success, 1 usage, 2 an error stopped the run.
- User-facing text in releases and docs names no person, machine or local path.
