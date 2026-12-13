# Grabber Woo Edit maintenance

Keep one portable app beside this checkout. The app profile stays outside Git:
settings.ini, site settings/cookies, blacklists, history, favorites, tabs, queued
downloads, the MD5 database, library.sqlite, discover.json (Discover's seen/hidden history with restorable hidden pictures, taste tuning (tag preferences -2 Never, -1 Less, 1 More, 2 Neutral), sampled tag frequencies and search feedback),
models/ and recommendations/ (including `index.bin` and `taste-negatives.bin`) are personal data. Never copy them into source or CI.
`src/dist/common/defaults/` holds the shipped first-run defaults (sources, presets, blacklist);
they apply only when a profile's settings.ini is missing or empty.

## Update and rebuild

1. Inspect `git status` and `git diff`; preserve existing edits.
2. Fetch `origin` (SenjuWoo) and `upstream` (Bionus). Compare both upstream branches.
   Merge into `develop`; resolve lockfile conflicts by keeping the actual newer dependency.
3. Run `powershell -NoProfile -ExecutionPolicy Bypass -File scripts/build-local.ps1`.
   It discovers Qt/OpenSSL/Ninja from env or the CMake cache and MSVC with vswhere,
   builds the desktop GUI/CLI, runs CTest, site tests and site lint, then stages a
   clean portable package in `release/`. CI pins the release SDKs; an older local SDK is a development compatibility check, not the release runtime.
4. Before deployment, close Grabber and make a verified ZIP of its personal files.
   Compare the app against its package-manifest.json: retain personal files and
   deliberately changed assets; take unchanged runtime files from the fresh package.
   Copy the profile into the package, verify JSON/SQLite and hashes, smoke-test it,
   then swap folders. Do not overlay new Qt DLLs onto an old runtime tree.
   `scripts/update-install.ps1 -Package <zip or folder> -Install <app folder>` does this for a
   portable install: it refuses to run while Grabber is open, copies the personal files to
   `<app folder> Backups/update-<time>` (never inside the app folder; cache, logs and the AI model
   are not copied, nor is the AI key), replaces program files, checks that the new CLI starts, proves every
   personal file is byte-identical, and rolls back otherwise. It keeps the three newest backups. Shipped files a
   user may edit (themes, web-service icons, `words.txt`, `sites/*/sites.txt`) are replaced only when their hash
   still matches the previous `package-manifest.json`; an edited one is kept, and an edited `sites.txt` gets the
   new shipped hosts merged in after the user's own.
   `scripts/test-update-install.ps1 -Package <zip>` exercises all of that on a throwaway install.
5. Keep the app, this checkout and one compact profile backup. Remove obsolete
   app copies, cached archives and generated packaging/coverage folders only after
   the replacement runs. Keep build/ and its CMake cache for the next edit. A leftover
   `release.new/` is an interrupted package: `package-windows.ps1` refuses to start until it is removed.
6. Commit and push scoped source changes. Publishing a release requires the user's
   authorization and successful checks on the exact pushed SHA.

For a new checkout, install the normal upstream prerequisites and set QT_ROOT_DIR,
OPENSSL_ROOT_DIR and put Ninja, CMake, Node/npm in PATH. The scripts contain no
machine-specific drive letters or account names. They do not deploy over a live app.

The Windows portable ZIP includes official x64 Microsoft C++ runtime DLLs beside
Qt and the AI runtime, so it does not require running a separate runtime installer.
Package startup checks verify that Qt and Microsoft C++ libraries load from the
package directory. App updates also refresh these app-local libraries. See
[Microsoft deployment documentation](https://learn.microsoft.com/en-us/cpp/windows/deployment-in-visual-cpp).

## September 29, 2026 audit

- Official v7.14.0 was released August 14; the fresh installer is older than the
  local Fable build, not a replacement for its custom fixes.
- Merged develop 3eb00bcb (September 26): transparent video overlay and Java CI update.
- Merged master 56f673c6 (September 26): js-yaml 3.15.2; retain newer lockfile entries.
- The Gelbooru 0.2 XML error fix was already superseded by upstream's implementation
  in 7.14.0. No new upstream commit replaces the fork's remaining network, Kemono,
  sorting, theme or translation changes.
- The fork updater previously checked Bionus and treated -fable.N as an alpha suffix.
  It downloaded the official installer. It now checks SenjuWoo, reads tag_name,
  compares Fable revisions and opens the portable release page.
- The installed source scripts and themes matched the old generated package.
  Per-site settings and all profile files are retained; obsolete template language
  output and empty disabled sources are omitted from clean packages.
- At this audit, source defaulted to 7.14.0-fable.3. This was a local build revision, not a claim that
  a new public release exists. v7.14.0-fable.2 was the latest published archive at that audit.

- CTest now launches Jest through Node directly and runs CLI fixtures from src/lib.
  The save-failure regression uses a temporary file as the destination parent,
  so it works on hosts where Z: is a real drive. Packaging explicitly deploys
  the OpenSSL backend along with the verified OpenSSL runtime libraries.
- CI uses the current all_os Android Qt repository. The release-tag regression
  runs in stable builds because nightlies use commit hashes instead of release tags.
- Linux CI restores execute permissions on the Android SDK CMake wrappers; the
  shared Qt archive otherwise fails before configuration with exit code 126.

## Library milestone (7.14.0-fable.4)

- Native picture Library with independent likes/favorites, collection memberships,
  scope-specific ratings/notes, covers, text filters and batch actions.
- Shared image actions on search thumbnails, context menus, viewer and Library.
- Saved search files/monitors are unchanged; their UI is named Saved searches.
- SQLite schema version 1 and cached thumbnails live in library.sqlite. Restore
  corrupt databases from a backup; do not delete them to make startup succeed.
- Catalog removal never deletes originals or changes the download MD5 index.
- The portable package marks portable mode with an empty `portable` file and ships no
  settings.ini, so extracting it over an install keeps the profile's settings. The SQLite driver is checked during packaging.

Implementation scope and verification are in [library-milestone.md](library-milestone.md).


## Foundation and import milestone (7.14.0-fable.5)

- File save/copy/move/link failures are propagated; failed moves retain the download
  index. Hashing streams bytes and unavailable files have no invented empty-file hash.
- Downloads check exact writes and flushes, retain initial bytes for HTML detection
  after streaming, and keep 64-bit byte counters. Disk failures cannot bypass validation.
- MD5 index replacement is one rollback-safe transaction, including chunk failures.
- FFmpeg/ImageMagick stage conversion output and atomically promote it after success.
  Failed/missing backends preserve existing destinations; same-file conversion is a no-op.
- Viewer navigation keeps the correct site and reuses its details window; unstarted
  thumbnail requests can be closed safely. Search input is debounced in Library.
- Offline local-file imports, metadata evidence, SHA-256 duplicate identity, MD5 source
  lookup, explicit local visual candidates, and stable source-link merges. Shared image
  actions follow aliases when a source entry is merged while its viewer remains open.
- Library schema 2 adds local paths and source aliases. Version 1 is backed up with
  SQLite VACUUM INTO before a transactional upgrade. Managed paths are profile-relative.
- ZIP backups check extraction/finalization failures, support Unicode paths, reject
  path escapes and preserve prior files on CRC/write failure.
- Built-in backup/restore includes consistent Library snapshots and managed media.
  Catalog restore retains the live store object and replaces records transactionally.

Deliberate scope: source lookup uses the selected source's existing authentication/API
support; not every website supports MD5 searches. Visual matching searches cached source
images already in Library and requires confirmation. No automatic local-file upload or
global reverse-search service is implemented. Supported import formats come from the
installed Qt image plugins. Since 7.15.3, images above 40 million pixels are retained
without an internal preview, keeping their metadata, original-file links and ratings.
The offline viewer shows up to a 4096-pixel preview and an animation's first
frame. Open original uses the system viewer for full-resolution/animated viewing.

The audit targets verified correctness and preservation failures; it is not a claim
that every old component has been rewritten or that live source availability is proven.
Architecture remains native Qt with no additional dependency. Optional ExifTool adds
embedded metadata coverage when discovered locally; basic import works without it.

Primary implementation references: [ExifTool JSON output](https://exiftool.sourceforge.net/exiftool_pod.html),
[Qt image decoding](https://doc.qt.io/qt-6/qimagereader.html),
[Windows download origin](https://techcommunity.microsoft.com/blog/microsoftdefenderatpblog/hunting-tip-of-the-month-browser-downloads/220454),
and [SQLite consistent snapshots](https://www.sqlite.org/lang_vacuum.html).

## Site development dependencies

The npm override keeps argparse at 2.0.1 to remove the vulnerable sprintf-js dependency while retaining the legacy CLI aliases used by js-yaml 3 in the lint and coverage tools. Argparse 3 removes those aliases. Check updates with a fresh npm ci, the YAML CLI, and npm run check/build/test before changing the override. Development dependencies are excluded from the portable app.

## 7.22.7 audit

Started from the app's logs: of 551 Discover batches in 21 sessions, 54 took more than 5 s (up to the 25 s
timeout), and in every one the last answer came from a single source that spaces its requests (about 3 s
each, two per batch, three API fallbacks on the first batch) or answers 429 and retries after 5 and 15 s.
Every other source had answered within 0.1 to 3.6 s. In the longest session the first 61 batches averaged
2.2 s and the last 36 averaged 6.9 s.

- `DiscoveryFeed` kept its round model (busy, restart, pause), but `finishIfIdle()` lets go of requests once
  another page of the round has finished and no preview group is pending: at once when the request's site is
  in a rate-limit wait (`Site::rateLimitRemaining()`), otherwise after `Timing::settle` (2.5 s). Such requests
  stay in `m_pages` and are listed in `m_detached`; `fetchMore()` skips their source and any source in a
  rate-limit wait, and waits for them only when nothing else can be asked. An answer that arrives while the
  feed is idle starts a short round of its own. A 250 ms pulse timer re-checks a running round, because a rate
  limit raises no event in the feed.
- `finishBatch(End::TimedOut)` and the 45 s per-request deadline call `dropPage(page, true)`: the page number
  goes back to `m_nextPage` and the source rests (`restSource`). Leaving Discover (`End::Interrupted`, or a
  pause while idle) stops detached requests too.
- Tests that fail on the old code: "Discover does not wait for a rate-limited source" (3475 ms before,
  136 ms after) and "A source that never answers a Discover round rests instead of stalling every round".
  `gui-tests "[discoverbench]"` (hidden) prints the grid's cost: appending 20 tiles to 5000 takes 0.7 ms and a
  repaint 3 ms, so the grid was not the cause and is unchanged.
- The last leaked `%TEMP%\gui-tests-*\settings.ini`: a viewer closed by a test deleted itself after the
  test's profile and saved its video volume into the removed folder. The test now delivers the deferred delete
  while the profile exists.
- Restore (`backup.cpp`): `RestoreJournal` copies each file a restore is about to replace into a temp folder
  (or notes that it did not exist) and a scope guard puts them all back on any failure, the Library restore
  included. `backupDirs` is no longer `static` (it captured the first profile's path for the whole process).
  `LibraryStore::restoreFrom()` logs a failed DETACH after the commit instead of reporting the committed
  restore as failed. Tests: `backup-test.cpp` "A failure part way puts back the files already restored",
  "Each restore writes web service icons into its own profile".
- AI stories (`src/gui/src/ai`, `story-store`): settings are checked before the model lookup waits and in every
  `send()`; `StoryStore` re-reads its file before each write; `StoryModels` aborts its reply when destroyed;
  the provider rejecting the saved automatic model clears that choice; provider text is plain text. Tests in
  `ai-story-test.cpp` and `story-store-test.cpp`.
- Qt 6.12.1 LTS builds and passes the whole local gate (5/5), but aqtinstall at the CI pin (`8c3695d`) cannot
  resolve `qtwebengine` for 6.12.1, which the released (nightly) Windows build needs. CI stays on 6.11.3.
  6.11.3 is affected by CVE-2026-118968 (Qt Multimedia WAV decoding, denial of service; fixed in 6.12.1).
  Next: find the aqtinstall revision or archive name that serves WebEngine for 6.12, then move the pin.
- Left as they are, with the reason: `saveLocalImage` scans the table with `LIKE` per imported file (needs a
  schema change); ZIP extraction has no total-size cap (entry sizes and CRCs are checked); story replies are
  read without a size cap; the story picture is decoded on the GUI thread.

## 7.23.0 audit

A full pass over the fork's own code (lib, GUI, CLI, site models, scripts, CI) against the app's logs.

- `Page`: the 7.22 rule "an empty answer from a readable API falls back to the next API" is gone. The logs held
  67 such double-checks in 21 sessions (e621 Json to Html 53, Danbooru 6, Gelbooru Html to Json 8) and none
  found a picture; each cost a request and rate-limit budget. `Outcome` is `Pending, Images, Empty, Failed`;
  only an unreadable API falls back. Staying on the last working API across reloads matches upstream.
- Discover (`discovery-feed.cpp`): hidden records keep the tag preferences their dismissal changed (`tuned`),
  and `restore()` reverts the ones still at Never/Less and removes the `md5:` alias from the seen set; Never
  mode copies the timed history into the permanent set without clearing it; `Page::httpsRedirect` is no longer
  wired as a failure; `m_unsampleable` holds expiry times (30 min); a round finishes only with no preview group
  pending; every non-Done end re-asks unfinished candidates; a late round that ends empty is silent.
- `ImageGridModel::update()` refreshes every field of a row in place. `ThumbnailLoader` sets a scaled decode
  size covering twice the tile in either EXIF orientation; the grid delegate crops the source rect first.
- AI stories: `StorySubject` is what a story is written from, built from an `Image` or a `LibraryEntry` (an
  import without a source has no `Image`). Stories are keyed by the Library entry; the dialog falls back to the
  pre-7.23 source key when reading. Replies over 4 MB and model lists over 32 MB are aborted.
- CLI: `parseAndRunCliArgs` catches the exception `Logger` throws on the first error (exit 2; it used to end as
  0xC0000409); help after a missing argument or unknown subcommand exits 1; `usesCommandParser()` only routes a
  leading `source` / `source-registry`; `Logger::setConsoleStderrOnly()` keeps `-j` output parseable.
- Qt 6.12.1: aqtinstall master `4c759852` (after PR 1048) resolves 6.12 WebEngine; release 3.3.0 does not.
  CI pins that commit; move to the next aqtinstall release once it ships.
- Smart visual matching, measured on a copy of a real 719-picture Library (97 MB of previews, Release build,
  hidden test `[perf]` with `GRABBER_PERF_PROFILE`): every `imageChanged("")` (each source link, collection
  removal, restore) read and SHA-256 hashed every preview on the GUI thread, 0.85 s each; opening the Home tab
  took 0.9 s the same way. `LibraryRecommendations` now keeps each digest with the preview revision
  (`updated_at|length`; every thumbnail write sets `updated_at`) and saves the revision in
  `recommendations/index.json`: 0.06 s per change (the SQLite scan is the floor), 0.11 s to open. Indexing hands
  only keys and previews to its worker (`LibraryStore::thumbnails()`).
- Measured and left as they are: the visual index size cap, the `LIKE` md5 search (one per import) and the
  pairwise duplicate check are not hot at this size.
- Test time: lib-tests 170 s to about 120 s (mocked PackLoader pages no longer wait the 1 s page spacing; the
  shared rate-limit test waits 1 s instead of 5 s backoffs).

## 7.22.6 audit

Merged upstream develop `aea828ad` (2026-11-26, 31 commits) and master (4 cherry-picks of the same commits).

- Rate limits: upstream's `m_rateLimitRetryCount` retry (f9ac248c) is redundant with the page-local retry,
  shared cooldown and budget already here (`NetworkFollow::takeRetry`); it was not taken. The test network
  manager gained upstream's 503/509 replies, and `RateLimitRetriesWaitInThePage` runs for 429, 503 and 509.
- Video extensions: upstream's `extensionRotationVideo` setting is used, then `ExtensionRotator::withoutStillImages`.
- The CLI tests keep `src/lib` as working directory; upstream's `src/cli` makes `setupSource` create
  `src/cli/tests/resources/` inside the checkout.
- Empty tag condition, favorite thumbnails and reentrant batch completion were already fixed here with the
  same logic; the existing code and comments stay, upstream's other hunks merged cleanly.
- `Site::login()` skips automatic logins when `hasLoginCredentials()` finds no value in any auth setting field
  and no user cookies (field and HTTP basic logins only; OAuth can log in from stored tokens); it reports `Impossible`, marks the site logged out and `loadConfig()` makes it try again.
- `Site::~Site()` and `loadConfig()` sync settings before `deleteLater()`, so a late write no longer recreates a
  deleted test profile folder in `%TEMP%`.
- `LibraryStore::restoreFrom()` keeps the three newest `*.before-restore-*.bak` copies.
- Dependabot: glob 14.0.7 and minimatch 11.0.10 through npm overrides, cross-spawn 7.1.2 via `npm audit fix`.
  TypeScript stays on upstream's 6.0.3 pin.
- CI: slproweb removed the OpenSSL 3.5.9 installer (404); Windows uses 3.5.10 (SHA-256 from slproweb's
  published hashes, checked locally). github.com/microsoft/onnxruntime returns 404, so
  `scripts/install-ai-runtime.ps1` takes ONNX Runtime 1.30.0 from the `Microsoft.ML.OnnxRuntime` NuGet
  package; it pins the package and both DLL hashes, which equal the hashes recorded from the old release ZIP.

## 7.22.5 audit

Started from the app's logs after 7.22.4: 97 `TypeError` warnings from the rule34.xxx JSON details
reader, downloads that stopped after "Reading its post page for the actual file", and empty searches
asked three times per source.

- Details: `Site::detailsApi()` now follows `getLoggedInApis()`, so a refused API is skipped for
  details as it is for searches. `Image` remembers which API built its post-page address
  (`m_pageUrlApi`), parses the answer with that API, and on a refusal (HTTP 401 or the site's
  "Missing authentication" text, `Site::isAuthRefusal`) asks the next API's post page once. A details
  request with no API to parse it now ends with an error instead of never emitting its signal.
- Counts: `PageApi::setImageCount`/`setPageCount` no longer let a guess overwrite a count the site
  stated, so an XML `count="0"` stays an exact 0 and `Page` stops the API fallback on it.
- Tests that fail on the old code: `image-test.cpp` (refused JSON details read through HTML; every API
  refusing ends the request), `page-test.cpp` (a stated empty search costs one request), and the
  Gelbooru `model.spec.ts` details cases.

## 7.22.4 audit

Baseline before the changes: clean build, every C++ suite and all site tests green, while the installed
app showed an empty Discover, failing downloads and "Source failed" on empty searches. None of those
paths had a test; each fix below has one that fails on the old code.

- Evidence came from the app's own logs and from live responses of gelbooru.com, safebooru.org and
  api.rule34.xxx: the two APIs refuse anonymous requests (HTTP 401, "Missing authentication"), a JSON
  search without results is an empty body, post pages no longer carry the markup the detail reader
  expected, and file names on two of the sites are 40-character hashes rather than MD5s.
- Site tests: `src/sites/Gelbooru (0.2)/model.spec.ts`. Library tests: `page-test.cpp`,
  `page-api-test.cpp`, `updater-test.cpp`. GUI tests: `home-test.cpp` (Discover resume, failed source,
  restored tabs and chosen sources).
- Tests that restore a Library into `tests/resources` left a `library.sqlite.before-restore-*.bak`
  each run; the shared test profile now removes them.
- Not audited line by line in this pass: AI stories, Library import and backup, the QML/Android
  front end, the installer script and the translations. Their existing tests pass.
- gelbooru.com and rule34.xxx work without credentials through their HTML pages, which are slower
  (fixed 42 pictures per request, stricter throttling). The API route needs the user's own key.
