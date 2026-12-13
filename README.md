<p align="center"><img src="src/gui/resources/images/readme-icon.png" alt="Grabber Woo Edit icon" width="96" /></p>

# Grabber Woo Edit

An all-in-one image searcher, downloader and personal picture Library. Search dozens of art sites at once, keep what you love, and get an endless **Discover** feed that learns from your likes and favorites.

[Download](https://github.com/SenjuWoo/imgbrd-grabber/releases/latest) · [Report an issue](https://github.com/SenjuWoo/imgbrd-grabber/issues) · [Upstream Grabber](https://github.com/Bionus/imgbrd-grabber) · [Apache 2.0 license](LICENSE)

![Discover: an endless feed picked from your likes and favorites, with actions on the selected picture](docs/assets/img/screenshots/woo-home.png)

*Discover with generated demo artwork. Pictures stay clean until you select one; then ♥ Like, ★ Favorite, Download and Not interested appear on it.*

## What's new in 7.25

- **A clean slate for Discover.** *Tune taste* now offers **Reset tag preferences** (every tag back to Auto, so the look of your pictures decides again; tags you marked Never stay blocked) and **Reset taste** (a fresh start that forgets the tags sampled from your sources, the click-through counts and the visual dislikes, while keeping the tags you marked Less or Never and your Library ratings). Use them so a pile of old More/Less tags no longer steers the visual engine.

## What's new in 7.24

- **Reliable navigation.** Fixed a Qt 6.12 toolbar-state issue that could trap the window on a saved page with an inaccessible rail; added page shortcuts in the `View` menu and *View ▸ Reset window layout*.
- **Smarter, GPU-accelerated recommendations.** Upgraded local AI to **SigLIP 2** (768-dim) on **ONNX Runtime DirectML** with hardware GPU acceleration and automatic CPU fallback, backed by a multi-cluster contrastive `VisualTasteModel`, source-affinity & implicit-feedback `TasteProfile`, round-level candidate pooling, MMR diversity with per-artist caps, and **More like this** discovery from any picture in Discover or Library.
- **Faster & lighter.** Library loads metadata lazily without reading every thumbnail BLOB on refresh, Discover bounds session caches with indexed duplicate checks, and refused anonymous APIs stay skipped across restarts. Full notes in [CHANGELOG.md](CHANGELOG.md).

## What's new in 7.23

- **Built for agents too.** `Grabber-cli source list --json`, JSON-only stdout with `-j`, clear exit codes, and a packaged `agent-skill/grabber-cli/SKILL.md` let any AI agent search, count, survey tags and download through Grabber without opening a window.
- **Fewer wasted requests.** A source that answers an empty page is taken at its word instead of being asked again through every other API.
- **Discover, Library, viewer and AI stories fixes**, safer updates that keep your edited themes and added hosts, and Qt 6.12.1. Details in [CHANGELOG.md](CHANGELOG.md).

## What's new in 7.22

- **Rate limits no longer drop results.** When a source answers 429, 503 or 509, every request of that source now waits out the same limit and retries, spread slightly so they do not arrive together. Before, the first request waited and the others were discarded, so a search that spanned several APIs or pages came back nearly empty.
- **An empty page falls through to the next API.** (Reverted in 7.23: it never found a picture in practice and doubled the requests.)
- **Discover learns sooner.** Tags learned from your likes and favorites count before the sources they came from are sampled, sources you never rated are sampled too, and tags your blacklist already hides count as negative evidence. A profile no longer looks empty until every source has been sampled.
- **Faster taste rebuild.** Rebuilding the taste profile reads only liked and favorited pictures, not every thumbnail in the Library.
- **AI stories.** Right-click a picture in Discover or Library ▸ *AI story…* writes a short story from the picture and its tags with any OpenAI-compatible API. Works with OpenRouter, OpenAI-compatible endpoints and keyless local servers (LM Studio, llama.cpp, Ollama); a trailing `/` in the base URL is fine. Model choice: let it pick the best **free** model that reads images (read from the provider's own model list, never a paid one), pick from the vision models the provider lists, type any id, or point it at a local server. **Quality** mode reads the scene with the vision model first, then has the writing model tell the story from that description, so the prose cannot drift from what is actually in the picture. The picture is sent whenever a copy can be read — a downloaded file is preferred over a URL that may refuse hotlinks — and character, series and artist names are kept while technical tags are dropped and actions, clothing and setting move to the front. When the provider will not take the picture, or there is no picture at all, the window says why and offers *Write from tags only*; that fallback is always a choice, never silent. Stories are kept with your profile, never capped or silently dropped, and Library ▸ *Write stories for favorites…* covers favorites inside collections too, skipping the pictures that already have one.
- **Your API key stays out of backups.** It is kept in `story-key.dat` in the profile, is never written to settings.ini, and a key is refused over plain http to a remote host.
- **Seen pictures are explained.** Discover's subtitle and status say how many pictures were already shown and when they may come back, or that they never will, and Tune taste says it next to the setting. With **Never**, pictures are remembered in `discover-seen.txt` with no size limit, so an old one cannot return when the 30 000-entry timed history rolls over; **Forget shown pictures…** is the deliberate reset.
- **Security.** File names built from tags or titles are normalized the way Windows normalizes them first (` .. `, `.. `, `...`), cannot start with a separator or drive, and cannot climb out of the save folder; site-provided names, ratings and authors are escaped before they are drawn as rich text.

## What's new in 7.21

- **Import a folder you love.** Library ▸ Import… ▸ *Choose folder of favorites* imports a folder and marks every picture ♥ Loved after you confirm the count, with **Undo**. Pictures that were already liked or favorited keep their rating.
- **Find sources for pictures without tags.** Import… ▸ *Find sources for pictures without tags* asks every source for the exact MD5 of each untagged import and lists the matches. Nothing is linked until you check a match and press **Link checked**, so Discover can finally learn from those pictures.
- **Reverse image search.** Find source has a **Reverse image search…** menu (SauceNAO, IQDB, Google Lens, Yandex, TinEye): it copies the picture to the clipboard and opens the site in your browser; you paste it there. Those sites block automated clients, so Grabber uploads nothing.
- **Mirrors are searched once.** danbooru.donmai.us, hijiribe, sonohara and shima are one server; having them all selected no longer sends every request three times. New profiles start with one of them. (Turn off with `skipMirrors=false` in settings.ini.)
- **Why this picture?** Right-click a Discover tile to see which search found it, which of your tastes it matches and how many of your pictures carry each tag.
- **Library health.** The **Health…** button lists missing files, pictures without a thumbnail, without tags, from a source you no longer use, duplicates and leftovers, and opens or removes the catalog entries.
- **Rate limits explained.** A 429 on any source shows "rule34.xxx is rate-limiting this search. Retrying in N seconds" instead of a bar that looks stuck.
- **rule34.xxx needs an API key now.** The error says where to get your user ID and key and where to enter them (Options ▸ Sources ▸ rule34.xxx ▸ Login, type URL).
- **Back up profile now** (Tools menu) saves a dated ZIP in the profile's `backups` folder and keeps the ten newest. Backups now include Discover's state (`discover.json`).
- **Fewer glitches.** Huge originals open in the viewer instead of being rejected at 256 MB. Discover's top-pick chips that do not fit are hidden instead of cut off.

## What's new in 7.20

- **Only exact duplicates are hidden.** Discover and merged searches drop the same picture from another site or re-encoded, and nothing else: edits, recolors, alternate versions and variants show up again. Of two copies, the one with **more tags** is the one shown and saved. Pictures already in your Library are matched the same strict way.
- **No repeats across pages.** Merged search remembers what earlier pages of the same search showed, so a copy from another site on page 3 no longer repeats a picture from page 1.
- **Copies of liked pictures show as liked** in search tiles and the viewer, not only once you like them again.
- **Tag adapter.** Names sources give the same theme (hidden_sex_toy and stealth_sex_toy, stealth_masturbation and secret_masturbation, netorare, ntr and cuckold, …) and other spellings (bodypaint, body_paint) count as one tag. Merged searches ask each source for all names in **one request** with its own OR syntax (rule34.xxx, rule34.us, gelbooru, safebooru, e621, konachan, yande.re); Discover searches each source under the name it uses.
- **No more guessed dislikes.** Discover no longer marks tags as avoided because they are rarer in your likes than on the site (solo, 1girl, looking_at_viewer, dialogue and the like). A tag is only avoided when you say so, or when several hidden pictures share it and none of your ratings has it.
- **Tune taste, clearer.** A **Neutral** choice drops a tag learned by mistake, each avoided tag says why, synonyms are listed once with their other names, the visual matching status is shown and **Hidden pictures** opens from the dialog.
- **Faster searches, no more rate-limit stalls.** Discover stops loading while you are on another page, so a search never waits behind it, and synonym searches no longer multiply requests.
- **Search tiles act like Discover.** Next to ♥, ★ and + there are ⤓ Download and ✕ Not interested (hide, see less of a tag, never see a tag, with Undo), also in the right-click menu. Hidden pictures and never-show tags apply to searches too.
- **62 per page everywhere.** rule34.xxx, rule34.us and gelbooru HTML pages hold 42 pictures; Grabber now loads two of them to fill a page.
- **Thumbnails.** Long comic-strip thumbnails load instead of showing a broken tile, failed thumbnails retry twice, and failures are logged. Merged results say how many pictures your blacklist, Hide liked or Not interested hid.
- **Find source asks all your sources.** Find exact match checks every selected source in turn instead of one. **Hidden pictures** also lists pictures hidden before 7.19 (as gray tiles) so each can be restored.
- **Safe updates.** The package marks portable mode with an empty `portable` file instead of a blank `settings.ini`, so extracting a new version over an install keeps your settings.

## What's new in 7.19

- **Your Library never comes back in Discover.** Pictures you already have are recognised by source, by file and by look, so copies from other sites, re-encodes and barely different variants stay out of the feed. A feed also shows only one picture of a set of variants.
- **No more duplicate Library entries.** Liking a copy of a picture you already have (another site, same file or same look) rates the one you have and remembers the new source. **Possible duplicates** gets **Merge all duplicates**, and **Merge into one picture** works on any selection.
- **Un-liking asks before keeping clutter.** When a picture is no longer liked, favorited, collected or annotated, Grabber offers to remove it from Library (you can make it remember). A **Not rated** view lists leftovers with **Remove all**.
- **Tell Discover what you are not into.** The ✕ button asks: hide just this picture, show less of one of its tags, or never show a tag again. **X** hides at once with **Undo**, and **Hidden pictures** brings back anything hidden by mistake.
- **Tune taste.** See what Discover learned and how it picks: strength of each tag, how many of your pictures carry it and how often its searches got rated. Set any tag to More, Less or Never, add **today's focus** tags, and choose **Familiar**, **Balanced** or **Adventurous**. Tooltips say why a picture was picked.
- **Find on Pixiv.** Find source reads a Pixiv file name (`123456_p5.jpg`), checks the artwork's public page and compares the original file byte for byte. No login needed.
- **Fixes.** Danbooru works again (its servers started refusing Grabber's old browser-style User-Agent, which broke listings and full-size files). Discover no longer trips rule34.xxx rate limits: it samples only sources it still needs to learn and sends at most two requests per source per batch.

## What's new in 7.18

- **Discover is the home page.** An endless, personal feed of *new* pictures from your selected sources. It searches with the real tags of what you like, favorites count three times as much as likes, recent ratings count a bit more, and every like, favorite or "Not interested" changes what comes next. Results stream in source by source and keep loading as you scroll.
- **Smart visual matching (optional local AI).** One click downloads a ~90 MB SigLIP 2 image model; Discover then ranks pictures that *look* like your favorites, even when tags differ. Runs locally on DirectML GPU (with CPU fallback); nothing is uploaded.
- **Your top picks.** Artists, characters and series you like most appear as chips at the top of Discover; one click opens a search.
- **A faster, cleaner Library.** One endless grid instead of pages, Select all, and a selection bar with Like, Favorite, Collection, **Download**, **Save to folder…**, Find source and Remove. **Download all** grabs every original in the current view. A new **Possible duplicates** view groups the same picture saved from different sources.
- **Search: Hide liked.** One checkbox hides pictures you already liked or favorited, including the same file from another site.
- **Merge results removes look-alike duplicates.** Besides identical checksums, merged results now recognise the same picture re-uploaded elsewhere (resized or recompressed). Strict thresholds keep edits, crops and recolors apart.
- **A modern shell.** A navigation rail (Discover, Search, Library, Following, Downloads, Monitors), search-only docks, the new **Woo Night** theme, rounded tiles that fill the window and toast confirmations. Keyboard: **L** like, **F** favorite, **D** download, **X** not interested, **Enter** open.
- **Ready-made defaults for new installs.** A curated set of sources and a source preset, a strong blacklist, 62 pictures per page, original-file downloads named by checksum with a comma-separated tag `.txt` beside each (ready for LoRA captions), merged results and hidden blacklisted posts. Existing profiles keep all their settings.

## Discover

Open **Discover** (it is also where Grabber starts). Like ♥ or favorite ★ anything you enjoy — in Discover, search results, the viewer or Library — and the feed adapts:

- Queries come from your actual saved tags, weighted by how often and how strongly you rated them, and paired with tags that appear together in your favorites so searches stay specific. Overly common tags (like `1girl` or `highres`) are down-weighted.
- Each source's results are filtered (blacklist, already rated, already shown, hidden), de-duplicated by checksum and by appearance, ranked, and streamed in. Only the best share reaches the screen.
- Pictures already in your Library never show up: not the same post, not the same file from another site and not the same picture re-encoded. Edits and variants are different pictures and do show up.
- Synonyms and other spellings of a tag count as one taste, searched under the name each source uses. Nothing is avoided by guesswork: only tags you turned down, or that several hidden pictures share while none of your ratings has them.
- **Not interested** (✕) asks what is wrong: hide only this picture, show less of one of its tags, or never show a tag. **X** hides at once; the toast has **Undo**, and *⋯ → Hidden pictures* restores any hidden picture later.
- **Tune taste** shows what Discover learned, how strongly, why a tag is avoided and how well each search worked. Set tags to More, Neutral, Less or Never, add today's focus tags, and choose Familiar, Balanced or Adventurous. Hover a picture to see which of your tastes it matches. Search tiles have the same ✕ Not interested.
- Choose **Everything I love** or a single collection's taste. Collections keep their own likes and favorites.
- With no ratings yet, Discover shows fresh posts from your sources until you rate a few.

Turn on **Smart visual matching** from the banner or *⋯*. The model is verified by size and SHA-256, the image index updates in the background, and Discover blends tag and visual similarity. Status and coverage are shown in the menu, and the log notes for every batch how many pictures were ranked by look.

## Library

![Library grid with a collection, ratings badges and the selection bar](docs/assets/img/screenshots/woo-library.png)

*Generated demo artwork imported from local files into a collection with its own likes and favorites.*

- **Like, Favorite and Collection** actions work in Discover, search thumbnails, the viewer, context menus and Library. Like and Favorite are exclusive per scope.
- **Collections have independent preferences.** A picture can belong to several collections, each with its own likes, favorites and notes.
- **Import existing downloads** by choosing files or folders, or dropping them on Library. Reference originals or keep managed copies; SHA-256 identifies exact duplicates.
- **Download / Save to folder.** Download fetches originals into your usual folder; Save to folder copies files already on disk and downloads the rest into a folder you pick.
- **Smart views:** Unsorted, Liked, Favorites, Recently saved, Needs tags, Needs source, Metadata errors and Possible duplicates.
- **Find or link a source** using recovered URLs, an exact MD5 query, or visual comparison against pictures already in Library.

![Offline picture viewer with collection-scoped actions and notes](docs/assets/img/screenshots/woo-viewer.png)

Existing tag bookmarks remain available under **Following**, including monitors. Removing a Library entry or collection leaves original downloads on disk.

## Download and start

The primary release is a **portable Windows x64 ZIP** for Windows 10 or 11. Qt, OpenSSL, image plugins, SQLite, source scripts, themes, defaults and translations are bundled.

1. Download the Windows ZIP from [Releases](https://github.com/SenjuWoo/imgbrd-grabber/releases/latest).
2. Extract it into a writable folder and run `Grabber.exe`.
3. Pick a download folder in the first-launch window (or keep the recommended sources), then like a few pictures and open **Discover**.

For an existing portable install, close the app and back up its profile first. Preserve `settings.ini`, per-site settings/cookies, saved searches, history, blacklists, tabs, queues, `library.sqlite`, `library-media`, `discover.json`, `models/`, `recommendations/` and other personal files. Replace the runtime with a clean package instead of mixing Qt DLL generations. See [maintenance](docs/woo-maintenance.md).

The display name is **Grabber Woo Edit**. Executable names and profile identifiers are retained so updates never move or reset your data.

## Imported pictures and missing metadata

The Library grid shows every picture in one scrollable view; search and filters cover the entire Library.

- **Needs tags** lists pictures without usable tags. A successful import does not imply that tags were present in the file.
- **Needs source** lists pictures without an identified website post, including pictures whose file tags were recovered.
- **Metadata errors** lists reader failures separately from absent metadata. Open a picture's Overview for the reason.

Select one picture and click **Find source…** in the selection bar. Choose a source for exact MD5 lookup, or compare pictures already cached in Library, then confirm a candidate to attach its post metadata. **Import… → Recheck metadata** retries local files without duplicating pictures or resetting ratings. Likes, favorites, notes and collections work without tags and are kept when a source is linked. Optional [ExifTool](https://exiftool.org/install.html) extends EXIF/IPTC/XMP coverage.

## Online sources and current limits

The upstream downloader features remain: multiple tabs and sources, tag autocomplete, blacklists, filters, filename tokens, authentication, batch downloads, monitors and CLI commands. Sources include Danbooru, Gelbooru, Rule34, e621, Sankaku, Pixiv, Reddit, Kemono, Zerochan and more. Website availability and account requirements vary; some sites sit behind Cloudflare challenges or need API keys, and Discover reports sources that did not respond.

- **Pixiv** requires authentication. **Reddit** searches keywords, authors, subreddits and flair rather than booru tags.
- Discover searches the sources you selected in a search tab. Tag vocabularies differ between sites, so general tags are searched on sites where you rated them or whose sampled posts carry them (under any of their names); artists, characters and series can be searched anywhere.
- Visual matching compares previews against your own rated pictures. It does not perform Internet-wide reverse searches or upload files.

The Library stores its catalog and bounded previews locally. Fresh profiles have usage analytics disabled by default. Built-in backups include the catalog and managed copies; externally referenced originals need their own backup. Android uses a separate QML UI without these features.

## Build and verify

Use Qt 6, CMake, Ninja, Node.js, OpenSSL, and a C++17 compiler. Windows builds use MSVC. CI pins Qt **6.11.3**, Windows OpenSSL **3.5.10 LTS**, and the repository's exact source submodule revisions. The HTML parser is Lexbor **3.0.0**.

```powershell
# Windows: discover SDKs from QT_ROOT_DIR / OPENSSL_ROOT_DIR or the CMake cache.
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/build-local.ps1
```

```sh
git submodule update --init --recursive
cd src/sites
npm ci
npm run build
npm run check
npm audit --audit-level=moderate
npm test -- --runInBand
```

`build-local.ps1` builds the GUI/CLI, runs the existing C++ and site tests, and stages a clean portable package with a commit and per-file hash manifest. Linux/macOS build instructions remain in the [upstream documentation](https://www.bionus.org/imgbrd-grabber/docs/compilation.html). The [Build workflow](.github/workflows/build.yml) checks Windows, Linux, macOS, Android, formatting, coverage, and site adapters. Published artifacts must come from the same commit whose required checks succeeded.

## Release history

Every release is described in [CHANGELOG.md](CHANGELOG.md).

## Provenance

This fork is maintained in [SenjuWoo/imgbrd-grabber](https://github.com/SenjuWoo/imgbrd-grabber), based on [Grabber by Bionus and contributors](https://github.com/Bionus/imgbrd-grabber). It includes earlier Fable fork contributions and current upstream `develop` changes. The Apache 2.0 license and third-party notices remain intact. The screenshots show generated sample artwork, not a user's private Library.

Support the original author: [PayPal](https://www.paypal.me/jvasti) · [Patreon](https://www.patreon.com/bionus). Fork-specific bug reports belong in this repository; upstream contributions remain welcome.
