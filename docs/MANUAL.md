# Switcher: user manual

**Switcher** is a mod for the FM-1: keep many firmwares inside it and switch between them from its own keys, with no computer.

![The library on the FM-1](img/hero.jpg)

A small chip inside the FM-1 keeps a library of up to 32 firmwares, each with its own settings and sounds. You open the library from the firmware you are playing, pick another one, and the FM-1 restarts on it.

---

## At a glance

| I want to... | Do this |
|---|---|
| Open the library | Switch on, wait about 3 s, then press **lowest, highest, lowest, highest, lowest, highest** key |
| Open it when the keys don't work | **Three quick power-ons**: on, off within 3 s, on, off within 3 s, on |
| Play another firmware | Select it, press **PLAY** |
| Go back to the firmware I came from | **HOME** |
| Keep the firmware I came from | Select an empty slot, press **SAVE** |
| Delete a slot | **REC**, then **REC** again |

---

## 1. Open the library

### The key gesture (usual way)

1. Switch the FM-1 on and let the firmware start.
2. **Press the lowest key, then the highest, three times in turn: low, high, low, high, low, high**, within 3 seconds. Any octave setting works: what counts is the two notes, two octaves and a tone apart.
3. The screen shows **LIBRARY** and the firmware's name, then the library opens.

When does the chip listen? From about **3 seconds** after switch-on, for **10 seconds**.

- Presses before that do not count.
- Start with the lowest key. Only these two keys: any other note starts the count over.
- A sequence that has started may finish a little after the 10 seconds.

The firmware must send its keys as MIDI notes over USB. The stock firmware and most custom ones do.

### Three quick power-ons (when the gesture does nothing)

Some firmwares do not send their keys over USB. For them:

1. Switch on, then **off within 3 seconds**.
2. Switch on, then **off within 3 seconds** again.
3. Switch on: the library opens by itself once the firmware is up.

A power-on longer than 3 seconds starts the count over.

### When neither works

A firmware with no USB-MIDI at all, or one that ignores the chip's request to step aside, cannot open the library. Install `switcher.fwsc` on the FM-1 from a computer, as you would install any firmware, then unplug the computer: the library opens by itself. The firmware that was installed before is not kept.

---

## 2. The library screen

![List view](img/library-list.jpg) ![Page view](img/library-card.jpg)

**Header**
- **Current:** the firmware you opened the library from. **HOME** goes back to it.
- **Free space** in the chip, for example `5.7 MB free`. A firmware takes about 400 KB.
- **Battery**: 3 bars when full, then 2, then 1 (yellow); an empty red outline means charge it now. It is the FM-1's own reading with the stock firmware's levels, so it shows even when the firmware you play does not.

**When the chip is full.** The library has 32 slots, but the space may run out first: with firmwares of about 400 KB, about 28 fit. **SAVE** then says `Library full` and writes nothing: every slot stays as it was. **SAVE** over a used slot needs room for the whole new copy too, because the old copy goes only once the new one is written (so a power cut leaves one or the other). To make room, clear a slot with **REC**.

**Two views, SEL switches between them**
- **List**: every slot on one row, with a colour chip.
- **Page**: one slot as a card:
  - its number, and its save order (`#3`: the third one you saved);
  - **ACTIVE**: this slot holds the current firmware;
  - its rating, 0 to 3 stars;
  - the firmware's name and maker;
  - **VERSION**, **SIZE / STORED** (in the FM-1 / in the chip), **FINGERPRINT**.

Each firmware has its own colour, taken from its fingerprint: the same firmware always shows the same colour.

The library opens on the current firmware's slot, or on the first empty slot when the current one is not stored yet.

---

## 3. Controls

| Control | In the library |
|---|---|
| Encoders, **OCT−** / **OCT+** | Previous / next slot |
| **SEL** | List view / page view |
| **PLAY** | Load the selected firmware |
| **HOME** | Back to the current firmware, nothing stored |
| **SAVE** | Store the current firmware in the selected slot |
| **REC** | Clear the selected slot |
| **EDIT** | Rename the selected slot |
| **SEQ** (list view) | Move the selected slot |
| **ENV** | Rate the selected slot: 1, 2, 3 stars, then none |
| **ARP** | What the library shows: all slots, best rated first, 1 star or more, 2 or more, 3 only |
| **GLO** | Sort the slots by rating |
| **FX** | The chip's log |
| **LFO** | The store: firmwares from the online catalogue, over WiFi |

**SAVE** over a used slot, **REC** and **GLO** ask for confirmation: press the same button again within 3 seconds.

---

## 4. Everyday tasks

### Add a new firmware

1. Install it from a computer, as usual (M-Flasher, the Firmware Hub...).
2. Unplug the computer. Switch the FM-1 off and on.
3. Open the library (gesture). The new firmware is now **Current**.
4. Select an empty slot and press **SAVE**. The status line says `Stored in n (X KB)`.

A firmware installed from a computer is stored nowhere until you SAVE it.

### Switch to another firmware

1. Open the library.
2. Select the firmware and press **PLAY**.
3. The screen shows **LOADING** and the name. **Do not switch the FM-1 off while it says DO NOT POWER OFF.**
4. The FM-1 restarts on the new firmware. It is now the **Current** one, even if you install an update from a computer before opening the library again.

![Loading screen](img/loading.jpg)

### Your settings follow each firmware

Each slot keeps its firmware's settings, sounds and sequences. When you open the library from a firmware you loaded from a slot, the chip writes its current settings back into that slot by itself. The status line then says `Slot n updated`.

Not for a firmware installed from a computer: it never overwrites a slot.

When the chip has no room for it, the status line says `Slot n not updated: Library full`. The slot keeps its older settings, and the FM-1 keeps the new ones as the current firmware. Make room (see "When the chip is full"), then open the library again from that firmware: the chip tries again.

### Leave the library without changing anything

Press **HOME**: the FM-1 goes back to the firmware you came from.

If you switch the FM-1 off in the library, it starts in the library again next time.

### Rename a slot

Firmwares sometimes give themselves the same name. Press **EDIT**:

| Control | While renaming |
|---|---|
| Encoders | Change the letter |
| **OCT−** / **OCT+** | Move to the previous / next letter |
| **REC** | Delete the letter |
| **PLAY** | Insert a space |
| **SAVE** | Keep the name |
| **EDIT** or **HOME** | Cancel |

20 characters at most.

![Renaming](img/rename.jpg)

### Reorder the slots

In the list view, press **SEQ**. Turn an encoder or press **OCT−** / **OCT+**: the slot swaps places with its neighbour, one step at a time. Press **SEQ** again when it is in place.

SEQ works when the library shows all slots in their order (**ARP**, the title without stars).

### Rate your firmwares

Press **ENV** on a slot: 1 star, 2, 3, then none again. The rating is sent to the chip once you stop pressing. It stays with the firmware when slots move, and goes when the slot is cleared. Saving the current firmware over a slot that holds the same firmware keeps its rating; any other save starts with none.

**ARP** changes what the library shows, in both views. The title says which:

| Title | Shown |
|---|---|
| (nothing) | Every slot, in slot order |
| BY RATING | Every slot, best rated first; the same rating in slot order; empty slots last |
| ★+ / ★★+ | Firmwares with at least 1 / 2 stars, best rated first |
| ★★★ | Firmwares with 3 stars |

The order is set when you press **ARP**: a slot you rate meanwhile stays where it is until the next press.

To put the slots themselves in that order, press **GLO** twice: best rated first, unrated next, empty slots last. The same rating keeps the slots' order. A power cut during the sort leaves it half done, with every firmware whole.

### Delete a slot

Press **REC**, then **REC** again within 3 seconds.

### Install firmwares over WiFi (the store)

Press **LFO** in the library. The chip switches to its store program: the screen says `Opening the store...` until it answers.

**The antenna is optional: no antenna, no store.** Only the store uses the radio. The library (PLAY, SAVE, sorting, ratings) never turns it on, and works the same without an antenna. Pick one setup:

| Setup | What to do | Then |
|---|---|---|
| With the store | Put a 2.4 GHz antenna on the XIAO's U.FL connector, then install `store_update.fwsc` (see 6. Updates) | **LFO** opens the store |
| Without the store | Do not install `store_update.fwsc` | The chip has no WiFi program at all. **LFO** only says `No store: install store_update.fwsc` |

**Store installed, but no antenna** (never fitted, or taken off): the store program stays in the chip, as Switcher has no command to remove it. The radio still stays off as long as you do not press **LFO**.

**Why the antenna matters.** Espressif staff advise against transmitting without an antenna (esp32.com forum): it may damage the radio. The store listens before it sends anything: it looks for networks by their beacons only, and joins one only once heard. The chip cannot sense the antenna. When it hears no network it says `No network heard: is the antenna on?`; when it hears only weak ones (below −80 dBm), `Weak signal: is the antenna on?`. If you open the store with no antenna anyway, it usually hears nothing and sends nothing; it transmits only if it hears a network close by and joins it (a saved one at once, any other once you pick it and type its password).

**The first time, join your WiFi.** The store lists the networks around (signal bars; `*` means a password). Select yours and press **PLAY**. Type the password on the keys:

| Control | While typing |
|---|---|
| Keys F3 to F#5 | Type the letter the screen shows on that key |
| Key G5 (the last one) | Next set of letters: abc, ABC, 123 and signs |
| Encoders | Change the letter at the cursor |
| **OCT−** / **OCT+** | Move the cursor |
| **REC** | Delete the letter before the cursor |
| **SEL** | Hide / show the text |
| **SAVE** or **PLAY** | Join |
| **HOME** or **EDIT** | Cancel |

Joined, the chip keeps the network and its password: up to 8 networks (home, office...), the one joined longest ago goes first when a ninth comes. **The passwords are kept in plain text in the chip's flash.** When the store opens, the chip joins by itself the strongest saved network in range. None in range: the WiFi page opens (`No saved network here`).

On the WiFi page, saved networks show **SAVED** and the one joined **ON**. **PLAY** joins the network selected (no password to type if it is saved), **SAVE** types a new password for it, **ARP** scans again, **REC** twice forgets the network selected. **SEL**, **FX** or **HOME** go back to the catalogue. Not connected, there is no catalogue to go back to: **HOME** (twice) leaves the store. A hidden network (no name) cannot be joined.

**The catalogue** then loads. The header shows `n free`: about how many more firmwares fit, each counted at the size of your largest slot (900 KB while the library is empty). It is only an estimate: a smaller firmware may still go in at 0. Each install knows its exact size once it is downloaded, before it writes anything. If it does not fit, it says `Library full` and writes nothing. With no empty slot, it says so at once, without downloading. An **UPDATE** goes into its own slot, so it needs no empty slot, only room for its new copy. To make room, leave the store and clear a slot with **REC**.

In the list:

| Control | In the store's list |
|---|---|
| Encoders | Previous / next firmware |
| **OCT−** / **OCT+** | A page up / down |
| **SEL** | The firmware's card: what it is, its version, its files |
| **PLAY** | Install it into the first free slot (press twice) |
| **ENV** | Mark it; **PLAY** then installs all the marked ones (press twice) |
| **REC** | Unmark all |
| **ARP** | The order: most stars, newest, A–Z |
| **GLO** | The category; after the last one, **Library**: the firmwares your slots hold, UPDATE ones first |
| **EDIT** | Filter by name or maker (typed as above; empty: no filter) |
| **FX** | The WiFi page |
| **HOME** | Back to the library (press twice) |

On the card: **ARP** chooses the file when there are several, the encoders go to the previous / next firmware, **OCT−** / **OCT+** scroll the text, **SEL** or **HOME** go back to the list.

Tags: **HAVE**, a slot already holds that firmware; **UPDATE**, a slot holds another build of it than the catalogue's latest release; **WAITING**, in the install queue; **PC**, it needs a computer.

Installing an **UPDATE** firmware (`Update? name PLAY`) replaces it in its own slot: the slot keeps its name and rating, and the firmware's saved data stays, as an update from a computer would leave it. A power cut during it leaves the old build or the new one. The store recognizes builds from its catalogue, and other builds by their name only (a computer's install adds ` FM-1` to it: `FRASIL FM-1`, which is FRASIL). It cannot tell an older build from a newer one: UPDATE means "not the catalogue's". Firmwares whose package stops short of `0x90000` never show UPDATE: the store cannot tell their builds apart.

Each install shows its progress on the status line: download, check, storing, then `name in slot n`. The new slot holds the firmware as an install from a computer would leave the FM-1. Load it with **PLAY** in the library, as any other.

Some packages hold more than the chip can place (ChoralRoot 0.46, for example): they show **PC**. Install those from a computer, then **SAVE** them. If the store downloads one all the same (a catalogue that does not list it yet), it says `Needs a computer` and writes nothing.

---

## 5. Using a computer

Plug the FM-1 into a computer as usual: the chip stays out of the way while the computer is connected. Install firmwares with M-Flasher or the Firmware Hub exactly as before.

**Tip:** only one program at a time can use the FM-1's MIDI port. If M-Flasher does not see the FM-1, close any browser tab that uses it (a Firmware Hub tab, for example).

---

## 6. Updates

The chip does nothing while a computer is connected: install the file, then unplug the computer.

**Switcher app** (`switcher.fwsc`): install it from a computer. The chip sees it is new, keeps it, and the library opens.

**Chip firmware** (`chip_update.fwsc`): install it from a computer. The FM-1 shows the update, the chip installs it and restarts, then the screen says `Chip up to date` and the library opens. Press **HOME** to go back to your firmware.

If the chip's new firmware fails to start, the chip goes back to its previous one by itself.

**Store program** (`store_update.fwsc`, optional): install it from a computer, the same way as the chip firmware. Only with the antenna on: see "The antenna is optional" in 4. Everyday tasks.

---

## 7. Troubleshooting

| Problem | What to do |
|---|---|
| The gesture does nothing | Wait 3 s after switch-on, start with the lowest key, and play the six presses within 3 s. Still nothing: three quick power-ons. |
| A firmware opens the library by itself | It plays the gesture's two notes in turn by itself (rare). The log (**FX**) line `Low-high a+b: n of 6` shows how far a firmware got. |
| The gesture does nothing on a firmware that plays chords for each key | Use three quick power-ons. |
| `Slot not read yet` | The slot's details did not arrive. Leave the library (**HOME**) and open it again. |
| `No current firmware` | The library opened without a firmware before it (for example right after installing `switcher.fwsc`). Pick one and **PLAY**. |
| `Current unreadable` | The slot that holds the current firmware gave it back damaged. Pick a slot and **PLAY**. |
| Power cut during **LOADING** | Switch on again and open the library: the chip finishes the load first. *(Not tested yet.)* |
| Something else | Press **FX**: the chip's log shows its last starts and what it did, with times. |

![The chip's log](img/chip-log.jpg)

---

*Unofficial. Not affiliated with or endorsed by M-VAVE or JieLi. Product and company names belong to their owners.*
