# Switcher: launcher ↔ chip protocol (USB-MIDI SysEx)

The FM-1 runs the launcher (a USB-MIDI device, USB product `FM-1 Switcher`; `FM-1 Launcher` before 2026-12-06, still recognized). The chip (an ESP32-S3: the XIAO ESP32S3 Plus inside the FM-1) is the USB host. It keeps up to 32 slots, compressed, in its own flash.

Frame: `F0 7D 46 4C <cmd> <data…> F7`

- `7D`: the "non-commercial" manufacturer ID.
- `46 4C`: "FL" (FM-1 Launcher).
- All data bytes are 7-bit. Names are ASCII 0x20–0x7E, 20 characters at most.

## Launcher → chip

| cmd | Name | Data | Purpose |
|---|---|---|---|
| `01` | HELLO | `<protocol version = 5>` | Sent every second until the chip answers (4 before 2026-12-06's ratings) |
| `02` | LIST | — | Asks for the slot list |
| `03` | LOG | — (v4) | Asks for the chip's log (the launcher's FX view) |
| `10` | LOAD | `<slot>` (`7F` = the current firmware) | Install the slot's firmware, or put the current one back, and start it |
| `11` | SAVE | `<slot>` | Store the "current" firmware (the one that ran before the launcher) in the slot |
| `12` | ERASE | `<slot>` | Clear the slot |
| `13` | RENAME | `<slot> <name…>` (v4) | Give the slot's firmware another name (printable ASCII, 20 characters at most, spaces at the end dropped) |
| `14` | SWAP | `<slot a> <slot b>` (v4) | Slots a and b trade places (either may be empty). The launcher sends the next SWAP only after this one's STATUS |
| `15` | RATE | `<slot> <stars 0–3>` (v5) | The slot's rating (0: none) |
| `16` | SORT | — (v5) | The slots in rating order: the best first, the same rating in slot order, the empty slots last |

## Chip → launcher

| cmd | Name | Data | Purpose |
|---|---|---|---|
| `41` | INFO | `<slots> <current present 0/1> <crc ×5> <KB ×2> <version ×3> <name…> 00 <maker…>` | Answer to HELLO |
| `42` | SLOT | `<slot> <state 0 empty / 1 used> <flags> <crc ×5> <KB ×2> <order ×2> <version ×3> <name…> 00 <maker…>` | One per slot, after LIST (and after SAVE / ERASE) |
| `43` | STATUS | `<code 0 ok / 1 working / 2 error> <text…>` | Progress or result of a command |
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
2. The launcher sends HELLO. The chip answers INFO, then the launcher asks LIST.
3. **LOAD n**: the chip answers STATUS 1 "Loading…", writes slot n into the FM-1, then restarts it.
4. **SAVE n**: the chip answers STATUS 1 "Saving…", compresses "current" into slot n, then sends the SLOT list and STATUS 0 "Stored in n (X KB)". The launcher asks a second press before it writes over a slot not known to be empty.
5. **ERASE n**: the chip clears slot n, then sends SLOT n, SLOTX n, SPACE and STATUS 0 "Slot cleared".
6. **RENAME n**: the chip renames slot n, then sends SLOT n, SLOTX n, SPACE and STATUS 0 "Renamed" (INFO too when the current firmware had that name).
7. **SWAP a b**: the chip swaps the two slots, then sends SLOT a, SLOTX a, SLOT b, SLOTX b and STATUS 0 "Moved to b+1" (STATUS 2 on failure). A power cut leaves the two slots swapped or not (a journal in NVS finishes a swap at the next start).
8. **RATE n r** (v5): the chip keeps the rating in slot n's header (it follows the firmware through SWAP and SORT; ERASE clears it; SAVE keeps it when the slot held the same code, else 0), then sends SLOT n, SLOTX n, SPACE and STATUS 0 "Rated r star(s)" / "Rating cleared". The launcher sends RATE 700 ms after the last ENV press, or sooner, before a command that acts on the slots.
9. **SORT** (v5): STATUS 1 "Sorting...", then the moves, each one a SWAP (same journal), then the whole SLOT list, SPACE and STATUS 0 "Sorted: n moves" / "Already in order". An older-layout slot anywhere: STATUS 2, nothing moved.

## Save-back

The chip remembers the slot it last loaded. When the library opens again from a firmware with the same code, and the FM-1's flash differs from that slot (sounds, sequences, settings), the chip writes it back into that slot, then says STATUS 0 "Slot n updated" after the next HELLO. A computer seen on the FM-1's USB makes the chip forget that slot: a firmware installed from a computer is never saved over a slot.

## A new launcher

When the launcher starts by itself (installed from a computer, or the FM-1 was switched off while it ran), the chip takes the FM-1 to its ROM (soft key), reads the flash and compares the code fingerprint with the launcher it keeps. A different one replaces it. The launcher then restarts and the library opens as usual. A chip with no launcher yet keeps the first one it sees this way.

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
