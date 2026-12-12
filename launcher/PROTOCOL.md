# Switcher: launcher ↔ chip protocol (USB-MIDI SysEx)

The FM-1 runs the launcher (a USB-MIDI device, USB product `FM-1 Switcher`; `FM-1 Launcher` before 2026-12-06, still recognized). The chip (an ESP32-S3: the XIAO ESP32S3 Plus inside the FM-1) is the USB host. It keeps up to 32 slots, compressed, in its own flash.

Frame: `F0 7D 46 4C <cmd> <data…> F7`

- `7D`: the "non-commercial" manufacturer ID.
- `46 4C`: "FL" (FM-1 Launcher).
- All data bytes are 7-bit. Names are ASCII 0x20–0x7E, 20 characters at most.

## Launcher → chip

| cmd | Name | Data | Purpose |
|---|---|---|---|
| `01` | HELLO | `<protocol version = 6>` | Sent every second until the chip answers (5 before the store, 4 before 2026-12-06's ratings) |
| `02` | LIST | — | Asks for the slot list |
| `03` | LOG | — (v4) | Asks for the chip's log (the launcher's FX view) |
| `10` | LOAD | `<slot>` (`7F` = the current firmware) | Install the slot's firmware, or put the current one back, and start it |
| `11` | SAVE | `<slot>` | Store the "current" firmware (the one that ran before the launcher) in the slot |
| `12` | ERASE | `<slot>` | Clear the slot |
| `13` | RENAME | `<slot> <name…>` (v4) | Give the slot's firmware another name (printable ASCII, 20 characters at most, spaces at the end dropped) |
| `14` | SWAP | `<slot a> <slot b>` (v4) | Slots a and b trade places (either may be empty). The launcher sends the next SWAP only after this one's STATUS |
| `15` | RATE | `<slot> <stars 0–3>` (v5) | The slot's rating (0: none) |
| `16` | SORT | — (v5) | The slots in rating order: the best first, the same rating in slot order, the empty slots last |
| `17` | STORE | — (v6) | Open the store: the chip hands over to its store program (see "The store") |

## Chip → launcher

| cmd | Name | Data | Purpose |
|---|---|---|---|
| `41` | INFO | `<slots> <current present 0/1> <crc ×5> <KB ×2> <version ×3> <name…> 00 <maker…>` | Answer to HELLO |
| `42` | SLOT | `<slot> <state 0 empty / 1 used> <flags> <crc ×5> <KB ×2> <order ×2> <version ×3> <name…> 00 <maker…>` | One per slot, after LIST (and after SAVE / ERASE) |
| `43` | STATUS | `<code 0 ok / 1 working / 2 error> <text…>` | Progress or result of a command. The text: 40 characters at most (a v6 launcher shows them all; an older one, 20) |
| `44` | SPACE | `<free KiB ×2> <total KiB ×2>` (v4) | Room left in the chip's slot store, after the SLOT list |
| `45` | SLOTX | `<slot> <stored KiB ×2> <format>` (v4) | After each SLOT: what the slot takes in the chip. `format`: 0 older layout (1 MiB raw), 1 deflate, 2 sparse (non-blank sectors only), 3 deflate with the FM-1's flash cipher undone |

| `46` | LOGLINE | `<line> <text…>` (v4) | One line of the log, after LOG. Line 0 comes first: the launcher starts its list over on it |

A launcher older than v4 ignores SPACE, SLOTX and LOGLINE (unknown commands). A chip older than LOG ignores it: the launcher shows "No log yet". A chip older than v5 ignores RATE and SORT: with no STATUS within 3 s, the launcher says "No answer: update the chip?" and asks LIST again.

The log (LOGLINE texts, 50 characters at most):
- "Starts, newest first (ms):", then one line per chip start, kept in the chip's NVS (6 at most): `<0, -1…> <reason> q<quick power-on count> <mode B/K> m<ms from power to the chip's first step>`, and in mode K ` key<ms to the first key packet> ack<ms to the ROM's ACK>`, or ` NO ACK`, or ` cut` (switched off before the key ended).
- "Events, oldest first (s):", then the chip's last 56 event lines over several starts. Each start opens with `= <reason> q<count>/3[ KEY], up <ms>`; then `<seconds since power> <event>`: firmware seen on USB, the notes it sent in the gesture window (count, lowest..highest, most held at once) or "No notes", the longest run of the gesture (`Low-high a+b: n of 6`: n alternating presses of two notes 26 semitones apart, low first, each within 3 s of the run's start; the gesture is 6 of them), gesture, soft key, ROM wait and answer, flash read and write with sectors and seconds, launcher connected, library open, sleep and why. A start the chip saves nothing in (switched off within a second or so) leaves only its line under "Starts".

Field encoding:
- `crc ×5`: the code fingerprint (CRC-32 of 0x4000–0x8FFFF), 32 bits in 5 bytes of 7 bits, low first. The launcher derives the firmware's colour from it.
- `KB ×2`: KiB used (non-empty sectors from 0x4000 to 0xFEFFF), 14 bits, high first.
- `order ×2`: save number (1, 2, 3…), same encoding.
- `flags`: bit 0 = same code as the current firmware (ACTIVE tag); bit 1 (v4) = that, and the slot the current firmware was last loaded from or saved to. The launcher opens on that slot, else on the first with bit 0, else on the first empty slot. Bits 2–3 (v5) = the rating, 0–3 stars (an older launcher reads bits 0 and 1 only).
- `version ×3`: the firmware's USB bcdDevice, 16 bits (2 + 7 + 7 bits, high first); 0 = unknown.
- `name` / `maker`: the USB product and manufacturer strings the firmware gave while it ran (the chip reads them before taking the FM-1 to its ROM). A firmware never seen on USB is named `FW-xxxx` (its fingerprint) until it is. The current firmware takes the name of a slot with the same code (the one last loaded first); else its USB name, with ` 2` … ` 9` added when a slot with other code has that name already (two firmwares built on the same base both call themselves "Felucca"). RENAME changes it.
- A frame longer than 48 bytes spans several 64-byte USB transfers. The launcher's USB driver holds the host back (NAK) while its SysEx queue is full, so a burst (the 65 frames after LIST) loses none.

## Flow

1. The chip keeps the firmware that ran before the launcher: the "current" one. Since 2026-12-06 it records a slot that holds exactly that image instead of copying it, when there is one; else it copies it into its own flash.
2. The launcher sends HELLO. The chip answers INFO, then the launcher asks LIST. After the list, the chip keeps the current firmware (save-back, then the copy of step 1): STATUS 1 "Keeping current..." when that writes anything, then STATUS 0 "Ready" or "Slot n updated" (STATUS 2 "Slot n not updated: …" when that write failed). A new firmware means up to 1 MiB copied: seconds.
   - While a STATUS 1 holds (this step or any other work), the launcher sends nothing. Since 2026-12-10 a PLAY, SAVE, REC or HOME pressed then is kept ("SAVE once the chip is free") and done when STATUS 0 comes. A STATUS 2 drops it, and so does moving the selection. Before that, such a press was dropped and only "Please wait..." showed.
3. **LOAD n**: the chip answers STATUS 1 "Loading…", writes slot n into the FM-1, then restarts it.
4. **SAVE n**: the chip answers STATUS 1 "Saving…", compresses "current" into slot n, then sends the SLOT list and STATUS 0 "Stored in n (X KB)". The launcher asks a second press before it writes over a slot not known to be empty.
5. **ERASE n**: the chip clears slot n, then sends SLOT n, SLOTX n, SPACE and STATUS 0 "Slot cleared".
6. **RENAME n**: the chip renames slot n, then sends SLOT n, SLOTX n, SPACE and STATUS 0 "Renamed" (INFO too when the current firmware had that name).
7. **SWAP a b**: the chip swaps the two slots, then sends SLOT a, SLOTX a, SLOT b, SLOTX b and STATUS 0 "Moved to b+1" (STATUS 2 on failure). A power cut leaves the two slots swapped or not (a journal in NVS finishes a swap at the next start).
8. **RATE n r** (v5): the chip keeps the rating in slot n's header (it follows the firmware through SWAP and SORT; ERASE clears it; SAVE keeps it when the slot held the same code, else 0), then sends SLOT n, SLOTX n, SPACE and STATUS 0 "Rated r star(s)" / "Rating cleared". The launcher sends RATE 700 ms after the last ENV press, or sooner, before a command that acts on the slots.
9. **SORT** (v5): STATUS 1 "Sorting...", then the moves, each one a SWAP (same journal), then the whole SLOT list, SPACE and STATUS 0 "Sorted: n moves" / "Already in order". An older-layout slot anywhere: STATUS 2, nothing moved.

## Save-back

The chip remembers the slot it last loaded. When the library opens again from a firmware with the same code, and the FM-1's flash differs from that slot (sounds, sequences, settings), the chip writes it back into that slot, then says STATUS 0 "Slot n updated" after the next HELLO. When that write fails (no room, most often), the slot stays as it was, the FM-1's flash is kept as current, and the chip says STATUS 2 "Slot n not updated: <why>" instead (2026-12-12; before, only its log said it). A computer seen on the FM-1's USB makes the chip forget that slot: a firmware installed from a computer is never saved over a slot.

## A new launcher

When the launcher starts by itself (installed from a computer, or the FM-1 was switched off while it ran), the chip takes the FM-1 to its ROM (soft key), reads the flash and compares the code fingerprint with the launcher it keeps. A different one replaces it. The launcher then restarts and the library opens as usual. A chip with no launcher yet keeps the first one it sees this way.

# The store (v6)

The store installs firmwares from the online catalogue (`catalog.json` on the `catalog` branch of github.com/cclaustre/fm1-switcher-catalog) into free slots, over the chip's WiFi. The WiFi lives in a separate chip program, the store program (`tests/store-s3`, ESP-IDF project `fm1_store`), so the main firmware stays as it was. The store program reaches the chip as a store package (`store_update.fwsc`, see "Chip update"), kept in the chip's `fwimg` partition.

## Opening and leaving

1. In the library, LFO sends **STORE**. The chip keeps the current firmware first (as at the library's opening: STATUS 1 "Keeping current..." when that writes anything), then sends STATUS 1 "Opening the store...", sets NVS `stret`, writes the store program into its spare app partition (only when that partition does not hold it already) and restarts on it. No store program: STATUS 2 "No store: install store_update.fwsc". Any other failure: STATUS 2 with the reason, and the library stays.
2. The FM-1 keeps running the launcher. Its USB host goes away and comes back: the launcher sees a new USB session and sends HELLO again. The store program answers **S_INFO**. It also sends S_INFO by itself once the launcher is on USB (20 s at most, else it gives the chip back).
3. HOME (pressed twice) sends **S_EXIT**. The store program ends what it is writing, says STATUS 1 "Back to the library..." and restarts. It never confirms itself (the chip's bootloader rollback): any restart of the chip, a crash included, goes back to the main firmware.
4. The main firmware sees `stret` at that start (not a power-on: the FM-1 switched off in between takes the usual path), clears it, skips its 1.5 s console prompt and serves the launcher at once: no ROM read (the launcher ran all along). The launcher's HELLO gets INFO, the library.

A computer on the XIAO's USB-C sends the store program back to the main firmware too.

## Launcher → store program

| cmd | Name | Data | Purpose |
|---|---|---|---|
| `01` | HELLO | `<version>` | Answered with S_INFO |
| `30` | S_STATE | — | Answered with S_INFO |
| `31` | S_SCAN | — | Scan the networks: S_AP frames when done |
| `32` | S_JOIN | `<network> <password…>` | Join network n of the last scan (no password for an open one, nor for one saved: its password then; 8 to 63 characters otherwise). Joined: the network and its password are saved in the chip's NVS, first in the list of saved networks (below) |
| `33` | S_VIEW | `<sort> <category> <filter…>` | Make the view: sort 0 most stars, 1 newest, 2 by name; category `7F` all, `7E` what the library holds (S_ROW flag bit 0), the updates (bit 5) first; filter: in the name or the maker, case ignored (20 characters at most). Answered with S_COUNT |
| `34` | S_ROWS | `<place ×2> <count>` | Rows of the view (16 at most): S_ROW frames |
| `35` | S_CARD | `<entry ×2>` | One entry in full: S_CARDI, S_DESC frames, S_FILE frames |
| `36` | S_INSTALL | `<entry ×2> <file>` | Install the entry's file n (`7F`: the first one the chip can install) into the first free slot. Queued (32 at most) when an install is going on |
| `37` | S_EXIT | — | Back to the library |
| `38` | S_FORGET | `<network>` | Forget network n of the last scan (STATUS 2 "Not saved" when it is not). Without it: forget them all |
| `39` | S_CATS | — | The category names: S_CAT frames |
| `3A` | S_RELOAD | — | Load the catalogue again |

## Store program → launcher

| cmd | Name | Data | Purpose |
|---|---|---|---|
| `43` | STATUS | `<code> <text…>` | As above; progress at most every 150 ms |
| `60` | S_INFO | `<wifi> <catalogue> <entries ×2> <free slots> <installs waiting> <categories> <networks saved> <network name…>` | The store's state. The name: the network being joined or joined; else the one joined last. wifi: 0 off, 1 joining, 2 on, 3 failed. catalogue: 0 none, 1 loading, 2 ready, 3 failed. free slots: an estimate of the new installs that fit, the empty slots but no more than the room left allows, each counted at the largest slot's size (900 KiB when none: `ss_room`; before 2026-12-12, the empty slots only). Not a limit: S_INSTALL decides from the exact size. Sent again whenever it changes |
| `61` | S_AP | `<n> <-dBm> <flags> <name…>`, then `7F <count>` | The networks of a scan, the strongest first (20 at most). flags: bit 0 open, bit 1 saved. Also sent after the store's own scan at its start, and after S_FORGET |
| `62` | S_COUNT | `<entries ×2> <sort> <category>` | The view's size |
| `63` | S_ROW | `<place ×2> <entry ×2> <stars ×3> <flags> <name…> 00 <maker…>` | One row. flags: bit 0 a slot holds that firmware (below), bit 1 no file the chip can install (the catalogue's `extra`), bit 2 pre-release, bit 3 several files, bit 4 waiting to be installed, bit 5 (with bit 0) another build than the catalogue's: an install updates that slot |
| `64` | S_CARDI | `<entry ×2> <stars ×3> <flags> <files> <first installable file, 7F none> <name> 00 <maker> 00 <version> 00 <date> 00 <licence>` | The card |
| `65` | S_DESC | `<entry ×2> <part> <last 0/1> <text…>` | The description, 60 characters a part, 8 parts at most |
| `66` | S_FILE | `<entry ×2> <file> <installable 0/1> <KiB ×2> <label…>` | One of the entry's files |
| `67` | S_CAT | `<n> <name…>` | A category's name |

Field encoding: `×2` 14 bits, `×3` 21 bits, high first; names: printable ASCII (30 characters at most in S_ROW and S_CARDI).

A slot holds an entry (flag bit 0) when its identity CRC (the one SLOT sends) is the `code` the catalogue gives one of the entry's files: that build, installed from a computer or from the store. A slot whose CRC is no file's `code` (another build, or a catalogue without it) holds the entry whose name or id is the slot's name, letters and digits only, case ignored. A slot with no such entry holds the entry whose name or id is the slot's name without `FM-1` at its start or end (a computer's install names firmwares `LOOM-8 FM-1`, `FRASIL FM-1`); or that name with ` 2` … ` 9` after it, when the slot's maker is the entry's author.

Flag bit 5 (UPDATE): a slot holds the entry by name, none holds one of its catalogue builds, and every file of the entry has its `code` (without it, a slot's build is not known to differ).

## Installing

For each install, in order: the package is downloaded (HTTPS, 1.5 MiB at most), its SHA-256 checked against the catalogue, then the package itself (fwsc: the FM-1's own checks, the chip key). A package with files the chip cannot place (anything but `flash.bin`, `ota.bin`, `info.log`, `tail.bin`) is refused: "Needs a computer". The slot image is the launcher the chip keeps with the package's `flash.bin` over its app area (0x4000 up to 0xFF000), as an install from a computer over the launcher would leave the FM-1. It is saved like a SAVE (save number, the catalogue's name, with ` 2` … ` 9` when a slot has that name already, the maker); its version (0 until then) is learned the first time the library loads it. Older-layout slots are never written.

An entry with flag bit 5 is an update: the first slot that holds it by name is read first, the package's `flash.bin` goes over that slot's own image (as an install from a computer over that firmware: its saved data stays), and the result replaces the slot (one store commit: a power cut leaves the old image or the new one). The slot keeps its name, maker and rating; its version is learned again. When that slot holds the library's "current" firmware (NVS `curslot`, `cursum`), its old image goes to the `current` partition first (written, read back), then `curslot` is cleared, as `persist_current` does. STATUS: `name updated (slot n)`.

## The WiFi password

It is typed on the FM-1 (STORE pages: the keys type, the screen shows which), sent once in S_JOIN, and saved in the chip's NVS in plain text: anyone who can read the chip's flash can read it. The chip keeps 8 networks at most, the one joined last first (one NVS blob `wnets`: name and password of each); a ninth replaces the one joined longest ago. Until 2026-12-11 it kept one, in `wssid` and `wpass`: the store moves it into `wnets` at its start. FX twice on the WiFi page forgets the network selected. The chip's log and its STATUS texts never name a network.

At its start, with networks saved, the store scans, then joins the strongest network saved in range with its password (the next one saved in range if that fails). None in range: wifi 3 (failed), STATUS 2 "No saved network here", and the scan's networks go to the WiFi page. Hidden networks (no name in a scan) cannot be joined.

# Chip update (updater ↔ chip)

The updater (`updater_app`, USB product `FM-1 Chip Update`; chips since 2026-12-06 also take `FM-1 Switcher Update`) is an FM-1 firmware that carries a firmware for the chip. It is installed from a computer like any other. Same framing as above (`F0 7D 46 4C <cmd> … F7`).

## Updater → chip

| cmd | Name | Data | Purpose |
|---|---|---|---|
| `20` | OFFER | `<protocol version = 1> <size ×5> <crc ×5> <label…>` | Sent every second until the chip answers |
| `21` | DATA | `<offset ×5> <sum> <data…>` | One piece of a block the chip asked for |

## Chip → updater

| cmd | Name | Data | Purpose |
|---|---|---|---|
| `50` | READ | `<offset ×5> <length ×2>` | Asks for a block (2048 bytes at most) |
| `43` | STATUS | `<code 0 ok / 1 working / 2 error> <text…>` | Progress or result, shown on the FM-1 |

Field encoding:
- `size ×5`, `crc ×5`, `offset ×5`: 32 bits in 5 bytes of 7 bits, low first. `crc` is the CRC-32 (IEEE) of the whole image.
- `length ×2`: 14 bits, high first.
- `data`: at most 112 bytes, sent in groups of 7: one byte holding the groups' top bits (bit j = top bit of byte j), then the 7 bytes' low 7 bits. 112 bytes take 128.
- `sum`: the sum of the data bytes (before encoding), low 7 bits.
- `label`: the image's build date and time, ASCII.

## Flow

1. The updater sends OFFER. The chip checks the size, then asks the first block.
2. The chip reads the image's app description (offset 0x20). Not a chip firmware: STATUS 2. The same build as the one it runs: STATUS 0 "Chip up to date", then it opens the library (soft key) without keeping the updater as "current".
3. Otherwise it asks every block (a missing or damaged piece: the block is asked again), checks the CRC-32, writes the image to its spare app slot, and sends STATUS 0 "Chip updated: restarting".
4. The new chip firmware starts in a trial state. It confirms itself once it reaches the FM-1 over USB (a firmware or the ROM answers). If it restarts before that, the chip's bootloader goes back to the previous firmware.
5. Restarted, the chip sees the updater again: step 2, "Chip up to date", then the library.

A store package (`store_update.fwsc`, `store_updater_app`) comes the same way: its first bytes are `FM1STOR1` instead of an app image. The chip keeps it in its `fwimg` partition ("Store program installed"), then opens the library. A chip firmware older than the store refuses it ("Not a firmware for this chip"): install `chip_update.fwsc` first.
