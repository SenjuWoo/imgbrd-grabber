# Changelog

Release notes of Grabber Woo Edit, newest first. Upstream history: [Bionus/imgbrd-grabber releases](https://github.com/Bionus/imgbrd-grabber/releases).

## 7.26.0

### Fixed
- **Sankaku search works again.** idol.sankakucomplex.com now answers through the keyset API its web app uses: posts that need an account are skipped instead of showing as broken pictures, and Next follows the server's page cursor. The old HTML listing it used before is gone from the site, so the source no longer comes back empty for every search.
- **E621's HTML API reads the current page markup again.** The site changed its article attributes, so the Regex API found no pictures at all; with the JSON API unavailable (rate limit, refusal) e621 contributed nothing. The page count comes from the new pagination too.

## 7.25.0

### Added
- **Reset tag preferences.** *Tune taste* now has a soft reset that puts every tag back to Auto, for the More and Less lists the tag-only engine encouraged you to pile up. Tags you set to Never stay blocked, and what Discover learned from your Library is untouched, so the look of your pictures decides again without starting from zero.
- **Reset taste.** A fresh start for the taste itself: Discover forgets the tags sampled from your sources, how often its searches were rated, the penalties hiding taught it and the visual dislikes, and clears every preference except the tags you marked Less or Never. Your Library ratings, focus and variety stay. Both actions ask first and spell out what they keep, and the tag table refreshes in place.

## 7.24.0

### Fixed
- **Window navigation lockup resolved.** Creating the navigation rail after `restoreState()` caused Qt 6.12 to drop the toolbar slot and collapse it over the menu bar, trapping sessions on Library or another saved page. The navigation rail is now registered before `restoreState()` with a layout self-heal guard, page-switch actions (`Alt+1` through `Alt+6`, Log) in the `View` menu, and *View ▸ Reset window layout*.
- **Anonymous API refusals persist across restarts.** Sites whose anonymous API returned a refusal (such as `gelbooru.com` or `api.rule34.xxx` without credentials) remember those refused APIs across restarts, keyed by a hash of credentials and source order, until credentials change or login succeeds.

### Changed
- **Visual-first Discover taste engine.**
  - Upgraded the local visual encoder from CLIP ViT-B/32 (512-dim) to **SigLIP 2** (`siglip2-base-patch16-224-uint8-v1`, 768-dim) on **ONNX Runtime DirectML (1.24.4)** with hardware DXGI adapter selection and automatic CPU fallback.
  - Compact binary visual cache (`recommendations/index.bin`, `GRBI` v2) with mini-batched `VisualEncoder` inference directly from `QImage` (no PNG round-trips).
  - New `VisualTasteModel`: background domain mean-centering, multi-cluster Spherical K-Means++ aesthetic prototypes, contrastive L2-regularized logistic regression over favorites/likes vs explicit hides (`recommendations/taste-negatives.bin`) and shown-and-skipped posts, and visual Maximal Marginal Relevance (MMR) reranking with a per-artist cap.
  - Upgraded `TasteProfile`: cross-site tag-type inference across Library entries, full-post implicit CTR feedback modulation, source affinity weighting, structured artist/character/co-tag/exploration query allocation, and post quality priors.
  - Round-level candidate pooling in `DiscoveryFeed` with calibrated `[0, 1]` scoring and stricter top ~20–42% conviction cuts (replacing per-page z-score 80% dumps and random noise), plus honest *Why this picture?* explanations.
- **Lazy Library loading and bounded Discover caches.** `LibraryTab` loads metadata rows (`LibraryStore::entriesMetadata()`) without reading every thumbnail BLOB up front, decoding visible tiles on demand into an LRU cache. `DiscoveryFeed` bounds session image/vector caches (1,500) and indexes duplicate fingerprints across 4×16-level spatial/aspect buckets (4,000 cap).

### Added
- **More like this.** Right-clicking a picture in Discover or Library opens a focused discovery feed seeded by that picture's visual embedding and distinctive tags, with a banner and *Back to My Feed* control to return.

## 7.23.0

### Fixed
- **A readable empty answer is the answer.** A source whose API answered a valid page with no pictures used to be asked again through its other APIs; in real use that never found a picture (every one of 67 such double-checks came back empty or failed) and doubled the requests and rate-limit pressure. Only an API that could not be read now falls back to the next one. This replaces the 7.22 behaviour.
- **Discover:** restoring a hidden picture takes back the tag preferences its dismissal set and shows its copies on other sources again; switching from *Never* to a timed window keeps recently shown pictures out; an HTTPS redirect no longer counts as a failed source; a source that cannot be sampled rests 30 minutes instead of the whole session; a round waits for pending previews and asks timed-out ones again; a late round that finds nothing no longer says "No new pictures" or fetches more. *Not interested* on many pictures saves once, and *Undo* puts rows back in their order.
- **Viewer:** opening a picture from a search steps only through pictures the grid shows, not ones the filters hid. An original over the size limit says so instead of "could not be decoded".
- **Previews** are decoded at the size the tile needs instead of in full, and grid tiles crop before scaling.
- **Library:** tiles refresh their title, badge, note and thumbnail after a change that keeps the same pictures; the batch source lookup resumes after Stop, no longer lists matches twice and skips pictures linked since it opened; *Health ▸ Remove* reports failures; the Pixiv lookup has a working timeout; merging a local import into another picture keeps what the import brought.
- **AI stories:** the story window and *Write stories for favorites* keep stories under the same Library picture (stories saved before are still found); imports without a source get stories from their own file, name and tags; oversized provider answers are refused instead of read into memory.
- **Smart visual matching stays quick on big Libraries.** Every source link, collection removal or restore used to read and hash every thumbnail in the Library on the main window (about 0.9 s per link on a 719-picture, 97 MB Library, so a batch source lookup froze the window once per picture). Only previews that changed are hashed now (0.06 s), and the saved visual index remembers which preview each entry was made from, so opening Discover no longer rehashes the whole Library either (0.9 s → 0.1 s).
- **Backups** of a profile with a damaged Library still back up everything else.
- **Windows installer** builds again with Qt 6.12, which no longer ships `D3Dcompiler_47.dll` (Windows 10 and later have it).
- **Downloads:** an aborted download no longer starts its next attempt. The in-app updater checks size and status before writing a download.
- **Sources:** Twitter reads `order:` as the result type and keeps underscores in screen names and `user_id:`; Gelbooru keeps the sort fields it supports itself (`sort:height`, `sort:rating`, …) and its JSON API translates `order:` like the others; Reddit opens crossposted galleries and no longer turns oldest-first into newest-first; Kemono reports its error answers instead of an empty page.
- **Updates (`update-install.ps1`):** a relative package path works; shipped themes, web-service icons and `words.txt` are updated when you have not edited them and kept when you have; your added hosts are merged into each source's `sites.txt` instead of being replaced; a rollback no longer nests folders; the AI key is never copied into update backups.

### Added
- **Command line for scripts and AI agents.** `source list --json` lists every source with its engine, APIs, selection and login state (never credentials). With `-j`, stdout is JSON only, logs go to stderr. Exit codes: 0 success, 1 usage, 2 an error stopped the run (it used to end as a crash). A search for the tag `source` is a search again. Every package ships `agent-skill/grabber-cli/SKILL.md`, a guide an AI agent can load as a skill.

### Changed
- Built with Qt 6.12.1 (Qt 6.11 is out of support).
- CI publishes the package and installer only after the package tests pass.
- CI does less wasted work: a fork no longer rebuilds on its release tag or runs upstream's coverage and source-package jobs, a pull-request branch is built once instead of twice, CodeQL runs once per push (monthly rescan instead of weekly), every job has a time limit, the Windows build uses all four runner cores, and action updates arrive as one monthly grouped PR.
- The release history moved from the README to this file.

## 7.22.7

- **Discover stays quick after a long scroll.** A round of Discover used to end only when its slowest source had answered, so one source that spaces its requests or answers "too many requests" (rule34.xxx without an API key, for one) made the feed wait 5 to 25 seconds while every other source had long finished. A round now ends as soon as the sources that answered are shown. The slow request keeps loading, its pictures appear when it answers, and that source is not asked again until then.
- **A source that never answers rests.** A request that got no answer at all used to be dropped and the same source was asked again at once, so every round waited out the full timeout. The source now rests for a few minutes like any other failed source, and the page it was asked for is asked again later instead of being skipped.
- **A failed restore puts everything back.** Restoring a backup replaced the profile's files one by one, so a failure part way (a locked file, a damaged Library in the backup) left the profile half old and half new. Every replaced file is now put back as it was when a restore fails. Web-service icons are also restored into the profile being restored, not into the first profile restored in that session.
- **AI stories: fewer dead ends.** *Find vision models* without a usable key or address says what is missing instead of leaving a spinner open, and Cancel really cancels the lookup. An empty answer says no story came back instead of "Unknown error". An automatically chosen model the provider stopped serving is looked up again instead of failing for a week. Stories written while a favorites batch runs are no longer overwritten by the batch. A later pass of the same story re-checks the address, so a key is never sent over plain http after the address changed mid-run. Text from a provider is shown as plain text.

## 7.22.6

- **Up to date with upstream Grabber (December 2026).** Brings in the 31 upstream changes since September: a separate extension list for videos (*Video media* under Extension rotation in Options), skipped details loading when a file is only copied, Zerochan reading and throttling, E-Hentai pagination links, WallHaven resolution filters, HTML entities decoded in picture names, favorite thumbnails that fit and match, a crash on an empty tag condition, and lazily loaded completion sounds. Where upstream fixed something this edition had already fixed (rate-limit retries, empty tag conditions, reentrant batch downloads), the existing fix stays and upstream's tests were folded in.
- **Videos never fall back to stills.** The new video extension list still drops `jpg`/`png`/`gif` if a profile lists them, so a failed video download cannot save its thumbnail instead.
- **No pointless logins at start.** A source with a form login (URL, GET, POST or HTTP basic) but no user name, password, key or cookies no longer sends a login request at every start just to fail. *Test* in the source settings still tries, and saving credentials makes the next start log in.
- **Library restores tidy up.** Each restore keeps a copy of the Library it replaced; only the three newest copies are kept now.
- **Security.** Site-script development dependencies updated (glob 14.0.7, minimatch 11.0.10, cross-spawn 7.1.2, ts-jest 29.4.15); `npm audit` reports nothing. Windows builds ship OpenSSL 3.5.10 LTS (3.5.9 is no longer offered by its installer host), and the bundled ONNX Runtime 1.30.0 now comes from Microsoft's NuGet package because its GitHub download disappeared; the DLLs are byte-identical.

## 7.22.5

- **rule34.xxx pictures download again.** A picture from an HTML listing has a file address guessed from its thumbnail, which is wrong for PNGs, GIFs and videos. The fallback asked rule34.xxx's JSON API for the post, which refuses anonymous requests with a bare text reply, and the reader threw `TypeError: Type error`, so the download stopped. The refusal is now recognized: the post is read from the site's own post page, and later pictures go there directly. The JSON reader also returns the real file address when the API answers, which it never did before.
- **A post page no API can read ends the request.** When no source API could read the details, the request was left waiting forever and the download never finished or failed.
- **A search the site calls empty is asked once.** A source that states a search has no results (XML `count="0"`) was asked again through each of its other APIs, so every empty search cost up to three requests per source and filled the log with "Loading using … failed". The site's answer is now believed.

## 7.22.4

- **Discover is no longer empty after a start.** The first batch was cut off when the saved tab opened two seconds in, and an empty feed never asked again until a manual Refresh. It now asks again when Discover comes back on screen, and an interrupted batch gives its pages back instead of using them up.
- **One failing source no longer stops Discover.** A batch that showed nothing used to give up as soon as any source had failed. The failed source now rests for a few minutes while the others are asked; Refresh asks everything again at once.
- **Downloads from Gelbooru-type sites find the real file.** When a listing has no file address (HTML results on gelbooru.com, rule34.xxx, safebooru.org), the post page is read for the original. That reader matched an old page layout and almost always failed, so saves ended in a chain of 404s. It now reads the "Original image" link, the page's `og:image` and the displayed picture in any attribute order.
- **A search without results is not a failed source.** These sites answer a JSON search without results with an empty body. That was treated as an error and turned the whole source into "Source failed. Reload to retry." It is now an empty page. The rule34.xxx JSON reader also reports the site's error reply instead of throwing.
- **An API that wants a key is asked once, not for every page.** gelbooru.com and rule34.xxx now refuse anonymous API requests. Each page used to spend a request (and a rate-limit slot) on the refusal before falling back to HTML. The refusal is remembered until the source's settings or login change. Enter your API user ID and key in Options ▸ Sources ▸ the site ▸ Login to use the API again.
- **Duplicates across these sites are recognized again.** safebooru.org and rule34.xxx name files with a 40-character hash that was taken for the MD5, so merged results, the duplicate database and `%md5%` file names disagreed between HTML and API results. Only a real MD5 is used; the JSON `hash` field supplies it, and otherwise the saved file is hashed.
- **Restored tabs show the right pictures.** A tab restored on a source with fixed-size HTML pages replayed the address of the last source page it had read, which showed 42 offset pictures instead of the requested page. Joined pages are now always rebuilt from the page number.
- **Your chosen sources stay chosen.** Restoring tabs rewrote the source selection used for new tabs and Discover, so the last tab of the previous session decided it, and it could also send a restored tab back to page 1. A restored tab now only gets its own sources back. Ticking a source in the bar is remembered like the Sources window.
- **The update check works on builds made from a branch.** Such a build asked for a "nightly" release that this repository does not publish and reported a failed check on every start. It now compares itself with the latest tagged release.
- **A file that cannot be read is no longer recorded as a duplicate.** Its "MD5" was the hash of nothing, which every other unreadable file shared.
- **Updates keep the program folder small.** `scripts/update-install.ps1` wrote a full copy of the profile, the cache and the downloaded AI model into the program folder on every update. The copy now goes beside the install, skips what the program rebuilds, drops the replaced program files after a successful update and keeps the three newest. `scripts/test-update-install.ps1` proves the update, the pruning and the rollback on a throwaway install.

## 7.21.6

- **A rejected search now says why, and stops.** Danbooru answers a three-tag anonymous search with HTTP 422 and "You cannot search for more than 2 tags at a time."; the app used to spend the XML, JSON **and** HTML endpoints on it and then report "No valid source of the site returned result". The site's own message is shown, and the remaining APIs are skipped because they would answer the same.
- Same handling for any search the site refuses on every format (invalid syntax, tag limit): one request, one clear error.

## 7.21.5

- **A failed video no longer turns into a still image.** When the video file failed to download, extension rotation could fall back to `jpg`/`png`, and sites answer that URL with the thumbnail, so the retry "succeeded" and saved a JPEG in place of the video. Videos now only rotate between video formats.
- A filename condition on an empty tag (`<"">`) no longer dereferences a null filter and crash while expanding filenames.
- Setting a favorite's thumbnail no longer reuses the first picture of whatever search ran last; it only uses a picture that actually carries the favorite's tag.
- The Log tab keeps the last 5000 lines and no longer records undo history, so a long download run stays responsive instead of re-laying out an ever-growing document.
- Batch download no longer pumps the event loop before starting the next file, which could start it before the current save had returned.

## 7.21.4

- **No usage reporting.** Earlier builds still carried the upstream project's Google Analytics IDs, and a profile with `send_usage_data=true` (Options ▸ Send usage data) sent the sources it loaded pages from to Google. Woo Edit now never sends it, whatever the profile says; the Options box is off and greyed out.
- Danbooru's XML source no longer throws when the server answers with a wall or error page; it reports the page as unusable instead of the uncaught `Cannot read property 'post' of undefined`.
- Opening a picture whose thumbnail never loaded, and the Find source dialog without a stored thumbnail, no longer log `QPixmap::scaled: Pixmap is a null pixmap`.

## 7.21.3

- Paheal (rule34.paheal.net) returns images again: the site changed its thumbnail markup (dimensions separated by a space instead of ` // `, no `width`/`height` attributes, previews served from its CDN), so every paheal result parsed as zero images and searches silently lost that source. The parser accepts both the old and the new markup, so paheal contributes to every search again.

## 7.21.2

- Searches search exactly the tags you type, on every source: two tags always mean **both**. The synonym expansion (typing `buttplug` also searched `anal_plug` and `butt_plug`, so results included pictures without the tag you searched) is gone.
- No more stacked rate-limit waits: while one request of a site is waiting out a 429, another page of that site fails right away instead of adding its own 5 s + 15 s retry chain and freezing the search ~20 s longer.
- Discover leaves a source that just failed (rate limit, wall, outage) alone for 5 minutes instead of retrying it every batch; searches find sources responsive again sooner.
- Discover marks shown pictures as "seen" only when the next batch is fetched (scroll to load more or Refresh), so a batch that was loaded but not looked through keeps its place in the **Show again after** window.

## 7.21.1

- Discover no longer repeats a picture for **Show again after** hours (Tune taste…, default 48, 0 = never repeat). Until now it remembered only the last 4000 pictures, which a day of browsing used up; times are kept per picture and the same file from another source counts as seen.
- Searches stop hanging on rate limits: a 429 is retried inside that search after 5 s, then 15 s, instead of waiting in the site's shared 60 s retry queue behind every earlier retry (including cancelled Discover ones).
- Search tiles open with a double click, like Discover and the Library. A plain click only focuses the tile; Ctrl+click still selects.

## 7.21.0

- Library: import a folder as ♥ Loved (confirmed count, Undo); batch exact-MD5 source lookup for untagged imports with review before linking; **Health…** report (missing files, no thumbnail, no tags, unknown source, metadata errors, duplicates, not rated) with open and catalog-only removal; Find source gets a reverse-image-search menu that copies the picture and opens the site in the browser (no upload by Grabber).
- Sources that serve one database (danbooru, hijiribe, sonohara, shima) are searched once in Search and Discover; the defaults list only danbooru.donmai.us.
- Discover: **Why this picture?** explains the search, matching tastes and tag counts of a tile. Top-pick chips that do not fit are hidden.
- A 429/503 shows a rate-limit notice with the retry delay. Gelbooru-style "Missing authentication" (rule34.xxx API) says where to enter the API key. Qt's 256 MB image allocation limit raised to 1 GB.
- Backups include `discover.json`; **Tools ▸ Back up profile now** keeps the ten newest dated ZIPs.
- The Library open logs how long its integrity check took (45 ms for a 100 MB Library: startup time is elsewhere).

## 7.20.0

- Discover, merged search and Library matching hide exact duplicates only (same post, checksum or strict look); the 7.19 variant matching is removed. Merged search remembers checksums and looks per page of a search and drops repeats on later pages. Library actions show the rating of a matching Library picture for re-encoded copies.
- Taste profile: no negative weights from lower-than-background frequency or from absence; plain hides only count for tags absent from every rating and shared by two or more hidden pictures; aspect-ratio and `_(artwork)` tags are meta. Verified synonym groups plus separator-only spellings share weights, are listed once, and are searched under each source's own name; Discover may search a tag on sources whose samples carry it. New **Neutral** preference.
- Merged search sends the other names of one typed tag in the same request with the source's OR syntax (`( a ~ b )` rule34.xxx/safebooru, `{a ~ b}` gelbooru/rule34.us, `~a ~b` e621/Moebooru, Danbooru only within its two-tag limit); other sources get the search as typed (tag adapter). Of duplicate copies the better tagged one stays. Search tiles get Download and Not interested; Not interested and never-show tags apply to searches.
- Discover pauses while hidden and aborts its running batch, so searches do not queue behind it on rate-limited sources; each batch logs how many pictures the local model ranked. Hidden pictures lists legacy entries without previews. Find source checks all selected sources in turn.
- Portable packages ship an empty `portable` marker instead of a blank `settings.ini`.
- Fixed-size sources (`forcedLimit`) join consecutive source pages to fill larger pages; a failed follow-up request keeps the pictures already found. rule34.us pages hold 42 pictures. Discover samples 42 newest posts per request.
- Thumbnails up to 30000 px tall load; transient failures retry after 1 s and 4 s; final failures are logged.

## 7.19.0

- Recognise Library pictures in Discover by source link, file checksum and a background visual index of Library thumbnails; skip variants within a feed and of Library pictures.
- Join copies of Library pictures on save (same checksum, or same look for pictures saved from a site) as source links instead of new entries; resolve same-checksum copies everywhere ratings are shown. Add duplicate groups with a best-copy choice, **Merge all duplicates**, **Merge into one picture**, a **Not rated** view and an opt-out prompt to remove pictures that are no longer rated.
- Discover: per-tag More/Less/Never, today's focus, variety, "Matches your taste" tooltips, a **Tune taste** dialog with learned strengths and search hit rates, a **Not interested** menu with tag choices, quick hide with Undo, and restorable hidden pictures (kept with their details in `discover.json`).
- Search **Hide liked** also hides re-encoded copies of liked pictures.
- **Find on Pixiv** in Find source: artwork ID from file names or URLs, public artwork details without login, original file compared by MD5.
- Danbooru: use a plain `Grabber/<version>` User-Agent; the Firefox-style one is now refused (HTTP 403) for listings and files.
- Discover samples newest posts only on sources it still needs to learn and sends at most two page requests per source per batch, avoiding rule34.xxx HTTP 429.

## 7.18.0

- Make **Discover** the home page: an endless personal feed from selected sources, learned from tag weights of likes (1×) and favorites (3×) with recency, co-occurring tag pairs, per-site vocabularies, persistent "Not interested" feedback, seen-history, blacklist and rating filters, checksum and visual de-duplication, per-source streaming and bounded timeouts.
- Use the local CLIP model where it helps: rank Discover candidates by visual similarity to rated pictures on a background thread. Add "Your top picks" chips and "More like this".
- Rebuild Library on a shared picture grid: no pages, Select all, selection bar, Download, Download all, Save to folder, Possible duplicates, in-place rating updates that keep scroll and selection.
- Search: add **Hide liked** and visual duplicate merging (including same-site reposts) to Merge results; hidden duplicates no longer leave gaps.
- Add the navigation rail, search-only docks, Woo Night theme, toasts and keyboard actions. Discover opens first unless Grabber was started for a specific search.
- Ship first-run defaults (sources, presets, blacklist, naming) for new profiles only; install every bundled theme.
- Fix the scroll range ending early on large grids by laying tiles out in a single pass.
- Make Discover learn what sets a taste apart: it samples newest posts on rated sources to see how common each tag is there, weighs rated tags by how much more often they appear in ratings (themes, artists and characters over breasts and ass), searches the strongest tags, and favors searches whose pictures get liked while dropping ignored or hidden ones.
- Ship a stronger default blacklist: male-only, gay, trap, futanari, scat and diaper content, while pictures of women with a man or penis in the background stay visible. New profiles show 62 pictures per page and write a `.txt` of comma-separated tags next to each download (ready for LoRA captions).
- Fix Discover double-click not opening the viewer; retry momentary download and thumbnail failures; read the real file address from the post page when a guessed one is missing (rule34.xxx HTML listings); time out stalled hosts after 30 s of silence so searches finish; tighter, centered search result grid.
- Remove unused miniz file I/O and use `localtime_r`; keep never-built vendored generators and test frameworks out of code scanning.

## 7.17.1

- Add opt-in online Home discovery from existing selected sources, with scoped weighted tag topics, refresh rotation, bounded requests, cancellation, clear failures and explicit saving.
- Diversify local saved recommendations across interests while keeping collection preferences independent.
- Make Like and Favorite exclusive, including source merges and legacy catalog restoration; preserve a backup before correcting old overlapping ratings.
- Add image-only grids, shared density controls and Library page sizes; show actions after selecting a picture. Render cached/missing previews consistently, preserve aspect ratios, bound decoding and retry real thumbnail alternatives.
- Merge only exact checksums or identical full URLs without checksums; preserve edits, variants, uncertain matches and stable viewer bindings.
- Fix source-limit paging, estimated-total cutoffs, cursor isolation, batch progress, failed-source handling and truthful visible counts.
- Update the site test tooling's transitive Handlebars dependency to the security-patched 4.7.10 release.

## 7.16.0

- Add Home with local visual recommendations, independent collection taste, daily selection, recent saves, scoped hiding and shared image actions.
- Ship a verified CPU runtime; stream and verify the frozen CLIP model, index previews in a cancellable background job, and reuse vectors only for unchanged thumbnails/model identity.
- Preserve missing metadata labels and explain tagless ratings/index coverage. Keep explicit collection membership and viewer preference scope visible.
- Restore Home sessions and target the actual current search widget after tabs are moved. Finalize local AI work before destroying the profile on every application exit path.
- Add native UI, ranking, preprocessing/cache tests and real portable inference/reuse/corrupt-model CI checks.

## 7.15.4

- Rename the product to Grabber Woo Edit while preserving profile compatibility and historical attribution.
- Ship the desktop Library, collections, likes/favorites, scoped notes, covers, local imports, offline viewer, metadata recovery, and explicit source linking developed in the previous local milestones.
- Add a reference import command for automation: `Grabber-cli.exe --import-library "path/to/file-or-folder"`; it reuses the Library importer, preserves preferences, and reports errors as JSON.
- Add explicit gallery pagination, metadata review views, a visible source-link action, and safe metadata rechecks. Very large images remain in Library with metadata and ratings even when a preview cannot be decoded within the memory limit; use Open file to view their originals externally.
- Repair Reddit cursor pagination, author searches, empty subreddit listings, and crosspost media; handle Pixiv error and incomplete responses.
- Update Qt, Windows OpenSSL, Lexbor, and compatible Jest/ts-jest dependencies. Add the npm audit and Windows GUI test gates; use supported Node.js for source builds.
- Repair HTML document/selector ownership, release temporary serialization buffers, preserve UTF-8 byte lengths, and keep child nodes valid after their original wrapper closes.
- Distinguish failed update checks from an up-to-date result and retain legacy version comparisons.
- Repair fresh MSVC stable-build debug information; check generated flags before compiling.
- Deploy QScintilla's Qt PrintSupport dependency explicitly in portable Windows packages, including builds without the browser engine.
- Keep CLI initialization independent of the browser engine and test the extracted Windows package before uploading it.
- Keep prior download queue, bounded redirects/retries, save failure, ZIP validation, transactional database, conversion, theme, and translation repairs.
