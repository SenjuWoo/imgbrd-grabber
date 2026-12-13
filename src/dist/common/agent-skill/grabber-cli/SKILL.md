---
name: grabber-cli
description: Search, list, count, tag-survey and download pictures from imageboards and art sites (Danbooru, Gelbooru, e621, Rule34, Pixiv, Twitter/X, Reddit, DeviantArt, Kemono and more) with Grabber's command line, get JSON results, and import local pictures into Grabber's Library. Use when a task needs pictures or tag data from these sites, or needs to manage the sources a Grabber install knows.
---

# Grabber from the command line

Grabber is a portable desktop app; `Grabber-cli.exe` beside `Grabber.exe` is the same program without a window.
It uses the profile of its install folder (settings, logins, blacklist, Library), so whatever the user set up in
the app applies here too. Never run it while editing that profile by hand.

Run it from the install folder, or give its full path. On Linux and macOS the binary is `Grabber` with `-c`.

## Know what sources exist first

```
Grabber-cli source list --json
```

Prints one JSON array, one object per source:

| field | meaning |
|---|---|
| `url` | the host to pass to `-s`, e.g. `danbooru.donmai.us` |
| `name` | display name |
| `type` | engine (`Danbooru (2.0)`, `Gelbooru (0.2)`, `Twitter`, …) |
| `apis` | APIs the source can be asked through, in order (`Json`, `Xml`, `Html`, …) |
| `selected` | whether the user has it selected in the app |
| `login` | whether a login is set up (credentials themselves are never printed) |

Add a source: `Grabber-cli source add <url> --guess` (or `--type "<engine>"`).

## Search

Always add `-j` for JSON. Sources are hosts from `source list`, space-separated in one argument.

```
# Count results
Grabber-cli -t "forest scenery" -s "danbooru.donmai.us gelbooru.com" --rc -j

# List pictures (page 1, 20 per page), JSON array of objects
Grabber-cli -t "forest scenery" -s "danbooru.donmai.us" -i 20 -p 1 --ri -j

# Up to 100 results across pages, with full details (slower: one extra request per picture)
Grabber-cli -t "forest scenery" -s "danbooru.donmai.us" -m 100 --ri --load-details -j

# Tags of a search, with counts and types
Grabber-cli -t "forest" -s "danbooru.donmai.us" --rt -j

# Details of one post page
Grabber-cli --get-details "https://danbooru.donmai.us/posts/123" -s "danbooru.donmai.us" -j

# Download
Grabber-cli -t "forest scenery" -s "danbooru.donmai.us" -m 50 --download -l "<folder>" -f "%md5%.%ext%"
```

Picture objects carry the same tokens as the app's filename format: `id`, `md5`, `website` (the host),
`websitename`, `url_file`, `url_sample`, `url_thumbnail`, `url_page`, `width`, `height`, `filesize`, `ext`,
`rating`, `tags` (plus `general`, `artist`, `character`, `copyright`, `species`, `meta` lists where the site
types its tags), `source` / `sources`, and what the site adds (`score`, `author`, `date` in epoch seconds, …),
then `isVideo`, `isGallery`, `isAnimated`. Fields a site does not give are left out, not empty.

Useful options:

| option | effect |
|---|---|
| `-t "<tags>"` | search query in the site's own syntax; `order:` / `sort:` and `rating:` are translated per engine |
| `-s "<hosts>"` | sources, required for every search |
| `-p <n>` / `-i <n>` | first page / pictures per page |
| `-m <n\|all>` | maximum pictures per source for `--ri` and `--download` |
| `-r "<filters>"` | post-filter the results locally (same syntax as the app's filters) |
| `-n` | drop duplicates (same MD5) across sources |
| `-b` | include pictures the user's blacklist would hide (default: hidden) |
| `--tb "<tags>"` | blacklist for this run instead of the user's |
| `--no-login` | ask anonymously even when a login is set up |
| `--proxy "[user:pass@]host:port"` | HTTP or `socks5://` proxy |
| `--ignore-error` | keep going after an error instead of stopping at the first one |
| `-d` | debug log (on stderr when `-j` is set) |

## Library

```
Grabber-cli --import-library "<file or folder>" ["<more paths>"]
Grabber-cli --index-library
```

Both print one JSON object (`processed`/`failed`/`total`/`errors`, or the index counts and `provider`) and exit 1 if anything failed.
Import references files where they are; nothing is copied or uploaded. Indexing needs the AI model the app
downloads, runs locally, and uploads nothing.

## Exit codes and output

| code | meaning |
|---|---|
| 0 | success; stdout holds the result |
| 1 | nothing to do or a missing argument (help is printed), unknown subcommand, or a Library command with failures |
| 2 | an error stopped the run; the reason is the last `[Error]` line on stderr |

With `-j`, stdout is JSON only. A site that refuses anonymous requests (HTTP 401) or rate-limits (429) is an
error for that source; ask the user to log in to it in the app instead of retrying in a loop.

## Good practice

- Ask `--rc` before a large `--ri` or `--download`, and keep `-m` bounded.
- Use the exact hosts from `source list`; an unknown host is an error (exit 2).
- Respect the user's blacklist unless they asked otherwise (`-b` / `--tb`).
- Do not start `Grabber.exe` for a task the CLI can do: it opens a window.
