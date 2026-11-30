# Anki study (downstream X4 build)

This feature is a downstream extension of Korean CrossPoint 2.0.0-ko.1,
commit `cfdc7c28002e1ffaab4831e03e61cff095c74ecc`. It is not an upstream
CrossPoint feature. Device testing and release acceptance remain pending.

## Install and open

Keep a backup of the whole SD card and the known-good Korean firmware.
Copy converted deck folders to `/Anki/decks/<folder>/`. Folder names must match
`[a-z0-9][a-z0-9_-]{0,63}` (lowercase ASCII, no spaces or leading punctuation). Open
**Home > Anki learning**. The library lists each valid deck and
one Combined study entry per deck language (see "Deck languages" below). Reopen the library to rescan after copying files.
Copy packages using a staging folder whose name starts with a dot; rename only
after the copy finishes. Do not copy files while a study session is active.

The library supports up to 32 installed deck folders. Extra folders produce a
visible limit notice. Broken packages, unsupported formats and duplicate IDs
are excluded. Package validation failures are logged with the `ANKI` tag;
unsafe folder names and duplicate IDs currently produce a generic rejection notice without detailed logs. This does not remove
their progress. Use the PC validator to diagnose files before installation.

Every deck has independent progress. Combined study has its own progress for
every source card, including duplicate words. Studying one mode does not update
another mode. Adding a new deck includes its cards in its language's Combined
study without resetting old cards. Renaming a folder or title does not change identity.
Removing a deck leaves progress on the SD card; restoring it resumes that progress.
Stable deck/card IDs, rather than filenames, identify progress. APKG decks use
the source Anki card IDs; word-list decks derive IDs from the word (see
"Deck languages and word lists").

## Font

The Korean fork's live font loader uses **EPDF v1 `.epdfont`**, not upstream
`.cpfont`. Install `/Anki/fonts/Japanese_12.epdfont` for Japanese decks
(English decks use the `English_*` set described in "Deck languages and word
lists"). This font belongs only to
the study Activity; the reader and system font settings are not changed.
Built-in Korean UI glyphs provide a fallback. A missing font or unsupported
card glyph stops that session visibly.

The prepared font uses Noto Sans CJK JP Regular (SIL OFL), with broad CJK,
kana, Hangul, full-width and supplementary CJK coverage. It is not a subset of
the two supplied decks. Keep its OFL license with the font. For a new deck,
validate its characters against the installed EPDF font before copying it.

Example conversion with the repository font tool (requires `freetype-py`):

```sh
python lib/EpdFont/scripts/ttf_to_epdfont.py Japanese 12 NotoSansCJKjp-Regular.otf \
  --additional-intervals 0x2E80,0x9FFF --additional-intervals 0xAC00,0xD7AF \
  --additional-intervals 0xF900,0xFAFF --additional-intervals 0xFF00,0xFFEF \
  --additional-intervals 0x20000,0x2FA1F -o Japanese_12.epdfont
```

## Date and buttons

The instructions below describe Single mode. Link builds (`x4-link` and `x4pro-link`)
also provide a study-mode row at the end of the Anki library: select it to cycle
Single / Dual left / Dual right, then open the matching deck or Combined profile.
In Dual mode only the left confirms the date and schedules cards; it keeps the
question visible. The right waits for Reveal, displays its local answer, and forwards
ratings to the left. Each screen pages locally. Both devices require protocol 8.
The left waits for the right's validated SD write before advancing. Back can end
that wait, leaving the local saved record without guaranteeing the peer copy.
Pending storage keeps the devices awake; accepted remote study events refresh
inactivity, while ordinary link heartbeats do not. See the
[dual implementation and device-test notes](ko-dual/anki-dual-design.md#current-implementation-protocol-8)
for setup, restart behavior and current recovery limits. Actual two-device UI/radio
and peak memory tests remain required.

Confirm the manual study date, displayed as `YY/MM/DD`, at session start.
Left/Right select one of six digits; Up/Down change it. The stored century is
preserved (20xx on first use); only the final two year digits are editable;
OK validates and starts. On first use this build suggests 2026-11-08. Later it restores the last
confirmed date, including after a restart. It is not read from a clock. Invalid dates and dates before
the last confirmed session cannot start. A mistaken future date requires
restoring the calendar/progress backup on a PC; there is no automatic reset.

The question shows only the Japanese headword. Side Up/Down, Left/Right or OK
reveals reading, Korean meaning and exactly one Japanese example, without field
headings. English cards show the English word, then the Korean meaning and one
English example; they have no reading row. The Korean example translation is not displayed. Example ruby, TTS and JavaScript are removed by the PC converter.

| Answer input | Action |
| --- | --- |
| Side Up or Left | Select Again; repeat the same rating to commit |
| Side Down or Right | Select Good; repeat the same rating to commit |
| Opposite rating | Change the selection without committing |
| OK | Cycle answer pages; never commit a rating |
| Back on answer | Hide answer and clear the pending selection |
| Back on question/date/completion/error | Return to deck library |

For a long answer, OK cycles pages optionally. Again/Good can be selected and
confirmed on any answer page; visiting every page is not required. A cross-key pair such as Left then Side
Up confirms Again. The reveal input never doubles as a rating input. Release
all study keys between actions. Power behavior is unchanged. A failed save
keeps the current selection and card available for retry, with a visible notice.
Back is navigation, not undo: an already durable write is not rolled back.

## FSRS policy

The C++ adapter implements FSRS-6 equations and the default 21 weights from
MIT-licensed [py-fsrs 6.3.2](https://github.com/open-spaced-repetition/py-fsrs).
The host comparison uses that exact package version. Retention is 0.9, fuzz is
disabled, FSRS due intervals are integral days (ties to even), minimum 1 and maximum
36,500. Again and Good map to ratings 1 and 3. Same-day reviews use the FSRS-6
short-term stability equation. Timed minute-based steps are disabled; the
one-minute same-day relearning delay below is separate from the FSRS due date.
Review cards are ordered by due day; new cards follow. Cards due on the same
day, and all new cards, are shuffled: each date confirmation picks a random
session seed (`esp_random()`), and a SplitMix64 hash of seed, deck index and
card ID orders them. Every streaming refill in the session uses the same key,
so within each due day the 64-card window samples the whole eligible set (in
combined mode, all decks), not the lowest IDs, and no extra RAM or stored list
is needed. A new
date confirmation gives a new order. Progress files are unchanged.
There are no subcategories or separate Today review menu.

### Daily new-card limit (CrossPoint KO Dual)

**Default: no limit**, as in UI v7 (`AnkiStorage::newCardsPerDay =
NEW_CARDS_UNLIMITED`). Settings > General > "Anki new cards/day"
(`ankiNewCardsPerDay`: Unlimited, 20, 50 or 100) changes it; the Anki menu reads it
each time it opens. New cards are counted even while unlimited, so a limit chosen
later applies to the cards already introduced that day.

When a limit is set, at most that many new cards are introduced per study
profile and day: each single deck, and Combined study of each language, has its
own count, matching their independent progress. A card
counts when its first evaluation is committed; Again repeats and later reviews of
it do not count again. Once the limit is reached, refills skip unstudied cards and
already-queued new cards are passed over, so only due reviews and pending repeats
remain; when those run out the existing "done" screen appears. The day is the
confirmed study date. The count is stored like the calendar (two 64-byte slots,
CRC, readback) in `/Anki/progress/daily/individual/<deck_id>.bin` and
`/Anki/progress/daily/combined/<ja|en>.bin`, so it survives restarts and resets
on the next confirmed date. A count recorded for a later date blocks an earlier
date, and an unreadable counter is an error, never a silent reset. Card progress
files and their format are unchanged; v7 firmware ignores the new files. A failed
counter write after a successful answer is logged and only lets that day pass the
limit; it never blocks study.

The queue holds only the next 64 card references. Once consumed, a streaming
scan refills it. This bounds RAM for additional decks but trades memory for SD
reads; scan/transition latency and energy must be measured on the X4.

## PC conversion

The `convert` command below handles APKG input; for tab-separated word lists
(for example AI output) use `words`, described in "Deck languages and word
lists". The converter uses Python 3.10+ standard-library ZIP/SQLite/HTML
handling. It currently accepts legacy `collection.anki2` APKG files and rejects newer or
unsupported collection formats explicitly. It does not import Anki scheduling.
Original APKG files are never modified.

```sh
python -m tools.x4anki inspect --input input.apkg --report inspect.json
python -m tools.x4anki convert --input input.apkg \
  --mapping tools/x4anki/jlpt-n1-past.json --output staging/new-deck --report report.json
python -m tools.x4anki validate --deck staging/new-deck --font Japanese_12.epdfont
```

Validate English decks with `--font English_12.epdfont`. The four sizes of each
language share one glyph set, so one size is enough.

Use `jlpt-n1-checkbook.json` for the supplied second deck. For other models,
make a new mapping after inspect: explicitly name word, reading, meaning and
examples fields, choose a fresh lowercase ASCII `deck_id`, and set a title.
Current example extraction requires paired `.example_item` elements containing
one `.origin` and one `.translate`. Other source structures need an explicit
converter adaptation, not a guessed translation.

The first complete example pair in source order is selected. Missing required
data fails the whole conversion and produces a per-card report. For kana-only
headwords (including parentheses), `kana_reading_fallback: true` uses the
headword as its reading and records a warning. Kanji readings are never guessed.
No word deduplication is performed. Multiple cards from one note stay separate.

Output must be a new directory. To update an existing deck, use the same mapping
and `--previous-manifest old/manifest.json` with a fresh staging destination.
The ID is checked and revision incremented. Unchanged card IDs preserve state;
new IDs start fresh; removed IDs leave orphaned state available for restoration.
Do not repurpose an existing deck/card ID for unrelated content.

## Portable deck format v1

All integers are little-endian. `manifest.json` has format/schema versions,
stable ID, title (1..192 UTF-8 bytes), revision, card count, encoding, source
hash and the SHA-256 of each data file. Optional keys: `language` (`ja` when
absent, or `en`) and `id_scheme` (`anki` when absent, or `word-sha256`). Device limits: 32 decks, up to 1,000,000
cards per deck, 8,192 bytes per card. Actual RAM/latency imposes practical limits.

`cards.idx`: 16-byte header (`X4ANKI1\0`, uint32 version=1, uint32 count),
then count 16-byte entries (uint64 card ID, uint32 offset, uint32 length).
IDs are positive and strictly increasing. Offsets are contiguous. `cards.dat`
contains exactly five fields in order: word, reading, meaning, example,
translation. Each is uint16 byte length followed by UTF-8 bytes. Every field
is nonempty, except that English decks may leave reading and translation empty.
There are no terminators or padding. A record must consume exactly its indexed
length. A decoder must validate bounds before reading and reject control bytes,
malformed UTF-8, trailing data, unsupported versions and checksum errors.

`codepoints.txt` and `conversion-report.json` are PC diagnostics. The device
does not load them. Titles/subfolder names do not define identity. Duplicate
deck IDs quarantine every matching copy instead of choosing an arbitrary one.

## Progress, backup and failures

Progress lives outside deck packages:

```text
/Anki/progress/individual/<deck_id>/<card_id>.bin
/Anki/progress/combined/<deck_id>/<card_id>.bin
/Anki/progress/calendar.bin
```

Each file has two 64-byte slots, rather than a large in-memory table or journal.
The first commit is written to `.bin.new`, verified, then renamed. Later commits
overwrite the inactive slot. Every slot contains magic/version, card ID,
binary64 stability/difficulty, last/due day, review/lapse counts, sequence,
a pending-Again flag (v2, byte 52) and CRC32. Day zero is 2000-01-01. Highest valid sequence wins. Sequence also serves
as the per-card event ID: retrying the same proposed state is idempotent; a
conflicting state/version cannot overwrite it. Unsupported or wholly corrupt
existing progress is an error, never an automatic reset.

Flush, close and readback must succeed before advancing. If the latest slot is
torn, the previous complete slot is used. Both slots share one FAT file; this
does not prove protection from SD/controller/FAT-wide corruption or guarantee
that a card acknowledged by the controller survives sudden power loss. Physical
power-cut testing is mandatory. V2 reads both legacy `X4PRG1` slots and current
`X4PRG2` slots. Legacy slots import with no pending repeat; each later commit
writes v2 to the inactive slot, keeping the preceding valid slot. Existing
stability, difficulty, counters, due dates and IDs are preserved until the next
review. No mass rewrite or reset is performed. Unknown or wholly corrupt states
remain errors. Back up `/Anki/progress/` before updating. Do not downgrade to v1
firmware with v2 progress: restore a matching full progress backup first.

Back up `/Anki/` and existing `/.crosspoint/` before device experiments. Restore
deck files and their matching progress together. Never delete or replace the
whole `/Anki/progress/` when adding decks. Keep stable IDs and take backups
before replacing a revision. No progress reset UI or network sync is provided.

## Verification and resource ownership

Host checks do not establish device usability. Run CMake's `anki_core` test, or
the standalone runner (compiler flags currently support GCC/Clang/Zig):

```sh
python -m pip install -r tools/x4anki/requirements-test.txt
python test/anki/run_host_tests.py --compiler /path/to/zig --zig \
  --arduino-json .pio/libdeps/gh_release/ArduinoJson/src --deck-fixtures /path/to/Anki/decks
```

The storage test currently uses a Windows filesystem/HAL shim and BCrypt SHA-256.
It requires the two supplied converted decks (641/2898 cards); raw APKGs are not
committed. Other host platforms can run core/converter/FSRS checks without the
two storage options. Assertions must remain enabled, including Release tests.

The library owns ~29 KB of bounded deck/card/scan/queue buffers. The study child
adds ~4 KB of line descriptors and four SD faces: the existing 12pt face plus
native 24/30/36pt faces. The three additional `SdFontData` metadata caches are
bounded at 128 entries each (about 9 KB together on C3, plus small face/family,
file/path and renderer-map overhead). The shared bitmap cache remains capped at
32 KB across all faces. Cold glyph loads temporarily coexist with a cache copy;
no whole font, extra framebuffer or render task is allocated. The repeat delay
array holds at most six card references/counters (under 256 bytes). The deck library remains
on the Activity stack while studying. These are estimates, not device measurements. Only the
next card body is resident. All added Activity-owned allocations are checked
and released through Activity/RAII ownership. The existing renderer's font-map
registration and SD glyph cache retain their inherited allocation behavior.
No new task, network connection, GPIO/HAL change, reader setting or reader
cache format is introduced.

Before acceptance, test four orientations and front-key remapping; each reveal
key, opposite and cross-key confirmation, holds/chords, Back and Power; long
cards; third-deck install/rename/remove/restore; SD removal/full/read-only;
power cuts at first publication and each slot-write boundary; heap/largest block
and stack high-water marks during repeated sessions; EPUB/TXT, Korean UI,
bookmarks, reading progress, sleep and existing font settings. Target >50 KB
free internal heap with no leaks on C3. Record unsupported/missing checks as
pending. Do not describe this build as device-verified until those tests pass.


## Home and shared controls (UI revisions 2 and 3)

The Home menu now contains Anki learning between Library and File Transfer
(after the optional Plugins/OPDS entry). The Anki action is removed from Settings.
Both classic menus and cover-grid tabs use the same action order. Back from
the deck library returns to Home with Anki selected.

Question text is centered in a native 36pt external face (three times the
original 12pt size). Long words wrap, then try native 30pt and 24pt faces;
it never stretches the small glyph bitmap. A headword that cannot fit at
24pt stops visibly instead of being truncated. Install all three new faces
under `/Anki/fonts/` alongside `Japanese_12.epdfont` (English: `English_24/30/36`
alongside `English_12`). The large headword stays at the same position and native size after reveal. Reading,
Korean meaning and the Japanese example appear below it, all horizontally
centered. The headword stays visible on every answer page.

The existing theme's front and side button hints are reused. On the question,
Confirm, Left/Right and side Up/Down say Reveal. On the answer, Left/side Up
say Again and Right/side Down say Good. Selecting one changes only that
rating's labels to Save Again/Save Good; the opposite rating stays selectable.
All keys must be released between actions. On the date screen, Left/Right
select digits, side Up/Down change the digit, and Confirm starts the session.
The first-use date is this build's manual fallback, not a running calendar.
Deck files, independent profiles and saved manual dates are preserved. See the v3 changes below.


Answer content contains only headword, reading, Korean meaning
and one Japanese example, in the v3 regions described below. Field headings are removed.
The existing v1 deck format still stores its fifth translation field for file
and progress compatibility, but the Activity does not render or validate font
coverage for that hidden field. No deck reconversion or progress reset is needed.


## UI revision 3: native large text and bounded answer regions

Both question and answer keep the same centered native-size headword. Reading
appears immediately below it at 12pt. Korean meaning uses the native 24pt face
(two times the original point size), centered in its own region. If the meaning
needs more than one page at 24pt, only that field switches to the existing 12pt
face for that card. Its region boundaries and the headword size do not change. The Japanese
example has a separate bottom region and a divider. It wraps and paginates
inside that region; it cannot flow into the meaning region or button hints.
Each field paginates independently with OK. Shorter fields keep their last page
visible while another field continues. Pages are optional; rating is available on every answer page.
No field headings or Korean example translation are displayed.
Portrait reserves about a quarter of the body for the example (at least two
normal text rows). Landscape reserves one normal row and reduces the native
headword size if necessary. Layout follows oriented safe bounds and stops
visibly when even the 24pt word cannot fit. Font rasterization remains
monochrome: native-resolution glyphs remove bitmap enlargement artifacts, but
this is not a grayscale/antialiased display mode.

Generate the new fonts on a PC with `freetype-py` installed:

```sh
python tools/x4anki/build_fonts.py --source NotoSansCJKjp-Regular.otf \
  --reference Japanese_12.epdfont --output new-fonts
```

The source is the same broad Noto Sans CJK JP face and license as the original
font package. Each face has the same 43,447-glyph coverage, including Japanese
and Hangul. Do not replace them with a deck-only character subset: future decks
need broad coverage. Font files stay on SD and are not embedded in firmware.

## Same-day relearning: one-minute delay (CrossPoint KO Dual)

Changed from UI v7, which repeated an Again card after five other confirmed
evaluations. A confirmed Again updates FSRS and durably sets `pendingAgain`, then
holds the card back for `AnkiStorage::AGAIN_DELAY_MS` (60 s, Anki's first
learning step) on the device's millisecond clock (`millis()`). Other cards are
served meanwhile, however many are answered. Once the minute has passed, the
oldest ready repeat is served before the next ordinary queued card. Another
Again starts a new minute. Confirming Good clears the pending flag and uses
FSRS's future due day (at least tomorrow). Every confirmed evaluation updates
stability/difficulty and review counters; same-day success is not treated as a
multi-day retention interval. The delay is a signed `millis()` difference, so it
survives the 49-day wrap.

If a complete deck scan finds no other eligible cards, unfinished repeats are
released early rather than showing a wait screen; a lone Again card can return
immediately. Up to 16 waiting cards are held in RAM; when a 17th Again arrives,
the oldest wait is dropped and that card returns through its durable flag on the
next refill (earlier than a minute). Durable per-card flags are the recovery
source. Reopening study (or waking from sleep, which restarts the clock) clears
the in-memory waits and reconstructs unfinished repeats during the normal
streaming scan, so a repeat may appear sooner after restart. Pending repeats stay pending if the manual date advances. Separate
decks and Combined study keep separate repeat state with their existing
progress paths. No per-day progress reset, wall clock or timer is introduced.

Before device acceptance, check native Japanese/Hangul strokes; long meanings
and examples across all pages; the example boundary in all orientations;
Again returning after one minute (not earlier) with other cards answered meanwhile; a lone remaining card;
repeated Again; restart before recheck; Good removal; profile isolation; legacy
progress upgrade and power cuts; repeated Anki/reader transitions and C3 heap;
shuffled order within a due day, a new order after date re-confirmation, and
mixed decks in Combined study; English cards (English fonts at all sizes, no
reading row, long Korean meanings), both language-labelled Combined entries in
a mixed library, and a clear error when `English_*` fonts are missing.
Host tests and build success do not establish those physical results.


## UI revision 4: preparation and compact date entry

The manual date screen displays `YY/MM/DD` in the native 24pt face, centered,
with an underline for the selected digit. Left/Right now visit only six digits;
side Up/Down edit that digit and OK starts. The title is short, and the date
error explanation appears only after an invalid or backward date. Internally,
the full ISO date and day number are unchanged. The first two year digits are
preserved from the current date (20xx for new installations, or the century of
a restored existing date); the screen edits only the final two year digits.
Last-confirmed-date persistence and forward-only date validation are unchanged.

Preparation builds a temporary 4 KB Bloom filter from the selected profile's
progress directory, reusing the existing 8 KB scratch buffer. It skips negative
per-card path searches while preserving full state reads for possible matches.
The remaining scratch space reads index entries in batches of eight instead
of seeking for each card. The filter is rebuilt for each deck/refill, creates
no persistent index, and never decides the selected card's saved state: that
state is read and validated independently before display and again when saving.
A false positive only causes an extra normal read. Numeric `.BIN` extensions
are accepted case-insensitively, as on FAT; staged `.bin.new` files are ignored.
Unexpected active progress directories still fail instead of resetting state.
Filename read failures and directory I/O errors stop preparation; truncated names
disable negative filtering. The HAL exposes the underlying filesystem error
status under the storage lock, so normal iteration EOF is distinguishable from
a read failure.

Rating commits keep the current screen while preparing the next card, then
render only that card. The intermediate loading-screen refresh is removed from
this path; initial session scanning still shows the preparation screen. Durable
write/readback checks, FSRS, eligibility/order (at revision 4), Again spacing, fonts, profiles
and progress formats are unchanged. Glyph availability checks reuse each SD
face's existing 128-entry metadata cache instead of repeating interval searches.

Host HAL-call comparison with the same 3,539-card fixtures: fresh progress path
checks 3,539 -> 0; with 64 saved records, 3,539 -> 67. Index seeks are 3,539 -> 2
and index reads 3,539 -> 444 in both scenarios. At revision 4, before the
session shuffle, the next 64-card order matched exactly. These are operation counts, not measured X4 timings or a speed multiplier.
The deck index is still scanned, and saved records still require reads; fully
studied decks and slow SD cards can remain slow. Scratch reuse adds no large application buffer allocation. HAL directory
enumeration still creates and frees a small file implementation for each entry;
its transient cost and fragmentation need device measurement. No extra font,
framebuffer, task or persistent cache is added.

Device checks: compare cold and resumed session preparation and ordinary card
transitions on the same SD; verify errors still preserve progress; verify the
large short-date entry, each of its six digits, invalid/backward dates, reboot
restoration, and all four orientations. Physical timing remains unmeasured.


## UI revision 5: small fallback for long meanings and optional paging

Short Korean meanings retain 24pt. The layout first wraps the meaning at 24pt;
if it exceeds that region's rows (or its line storage cannot hold the result),
it rewinds only the meaning lines and lays them out at 12pt. The same region
then holds more rows. The font resets to 24pt for the next card/layout candidate.
Long examples alone do not trigger a smaller meaning font. Extremely long
meanings can still paginate even at 12pt. No new font, setting or allocation is
introduced. Headword, reading and example positions remain unchanged.

Again/Good selection and second-press confirmation are available immediately
after reveal on any answer page. OK still cycles pages but is never required
before rating and never confirms a rating. Pending selection, Back, save retry,
FSRS, profile storage and same-day repeat rules are unchanged.

On device, compare short and long meanings, a short meaning with a long example,
a long-to-short card transition, and all orientations. Select and confirm both
ratings without paging, including on a later page; verify OK remains optional.

## Deck languages and word lists (UI revision 7)

`manifest.json` may set `"language"` to `"ja"` or `"en"`. Decks without the
field are Japanese, so existing decks and their progress are unchanged. Any
other value rejects the deck.

| Language | Card fields | Fonts in `/Anki/fonts/` |
| --- | --- | --- |
| `ja` | word, reading, meaning, example, translation (all required) | `Japanese_12/24/30/36.epdfont` |
| `en` | word, meaning, example required; reading empty; translation optional | `English_12/24/30/36.epdfont` |

The record format is unchanged: an empty field is a zero-length field. Older
firmware rejects English decks because it requires every field. A study
session loads only its language's four faces, as before. Combined study is one
entry per language present and mixes only that language's decks; with a single
language the library row keeps its original label. When a card has no reading,
the meaning starts in the reading row, so the meaning area gains one row and the
word and example positions do not move.

English fonts are generated from Noto Sans KR (SIL OFL) pinned to weight 400,
with Latin, Latin extensions, Hangul and punctuation (no Hanja). Build them with
`python -m tools.x4anki.build_fonts --language en --source NotoSansKR-VF.ttf --output <new folder>`
(requires `freetype-py` and `fontTools`).

`python -m tools.x4anki words` builds a deck from a UTF-8 tab-separated word
list, for example AI output. The header row must be
`word reading meaning example translation` (Japanese) or
`word meaning example translation` (English), separated by tabs. Blank lines
and code-fence lines are skipped. Rows are rejected for a wrong column count,
an empty required field, markup, or a duplicate word (word plus reading for
Japanese, compared after collapsing spaces); nothing is published when any row
fails. Errors with line numbers are written to the `--report` JSON. Pass
`--font English_24.epdfont` (or `Japanese_24.epdfont`) to refuse characters the
device font lacks, such as Hanja or emoji in an English deck; without it, such a
card stops the session on the device. Card IDs are a SHA-256 of language, word and reading, so
regenerated meanings or examples keep each word's progress, and a changed word
becomes a new card. `--previous-manifest` increments the revision and refuses a
different deck ID, language or `id_scheme`, so an APKG deck cannot be silently
replaced by a word list whose IDs would orphan its progress. Replace the old
folder on the SD card; two folders with one deck ID are both quarantined.
