# MTG Commander Dial

Life, commander damage, poison, counters, turns and game history for Magic: The Gathering Commander, on the **M5Stack Dial** or the **Waveshare ESP32-S3 1.8" knob** (ESP32-S3-Knob-Touch-LCD-1.8). Both run the same firmware; pods can mix them.

Four modes (Settings → Mode):
- **Solo**: just you. Tracks your life, poison, counters, and commander damage from 1-5 opponents.
- **Table**: one dial runs the whole table. Also tracks every opponent's life and poison, and the Attack page hits them right on this dial.
- **Pod**: every player has a dial; dials sync over ESP-NOW (no Wi-Fi network needed).
- **Watch**: a spectator dial that follows a pod.

## Install

You need a Windows PC and a USB-C **data** cable (some cables only charge).

1. Go to this repo's **[Releases](../../releases/latest)** and download **MTG.Dial.Flasher.exe**.
2. Run it. Windows may say "Windows protected your PC" because the program isn't code-signed: click **More info → Run anyway**.
3. Plug in the device. Pick **M5Stack Dial** or **Waveshare 1.8" Knob** under Device, leave the newest firmware selected, and click **Flash**.
4. If it can't connect, it shows how to put the device in download mode:
   - **M5 Dial:** take off the orange frame on the back, hold the **G0** button on the Stamp (the round "0" on its label) while plugging in USB, then let go.
   - **Waveshare knob:** hold **BOOT** while plugging in USB, then let go. If no port shows up at all, **flip the USB-C plug over**: one way reaches the main chip, the other way reaches the knob's second chip.
   - Unplug and replug when flashing finishes.
5. **Waveshare, first time:** tick **Erase everything first** so nothing from Waveshare's demo firmware is left behind.

All dials in a pod must run the same firmware version.

## Set it up

Three ways, all doing the same thing. Use whichever is handy:

- **On the Dial:** the Settings section (swipe between its pages; tap for the next item, turn to change it).
- **Flasher → Customize tab** (USB): click **Connect**, change settings, **Save to Dial**. This is also where you load custom backgrounds and icons (see [Customizing](#customizing)).
- **Wi-Fi setup page** (phone or computer, no internet needed): on the Dial, Settings → Wi-Fi & Update → **Wi-Fi setup** → turn. The Dial makes its own Wi-Fi network called `MTG-Dial-<name>-XX`. Join it and open **192.168.4.1** (many phones open it automatically). Press the Dial's button, or **Done** on the page, when you're finished. It also closes itself after 10 idle minutes. Pod radio is paused while it's open.

## Updating

- **Flasher (USB):** it checks for a newer release when it opens (set the repo in its **Settings** first, e.g. `Staticouch/mtg-dial`). Click **Download update**, then **Flash**. Your settings, history and images are kept.
- **Over Wi-Fi:** on the Dial, Settings → Wi-Fi & Update → **Update** → turn. The Dial opens its setup page: join its Wi-Fi network, open **192.168.4.1**, type your home Wi-Fi password and tap **Check for update**. The Dial joins your Wi-Fi, shows the new version and installs it if you turn right. If the download fails, the old firmware stays. If a new firmware ever won't start, re-flash it over USB with the flasher.
  - Your **Wi-Fi password is never saved** on the Dial: it's used for that one update and forgotten. (The Wi-Fi name and GitHub repo are remembered.) Passwords saved by 0.2/0.3 are erased when 0.4 starts.
- **Wi-Fi setup page:** you can also upload a release's `-ota.bin` file from the page.

## Controls
| Action | What it does |
|---|---|
| Turn ring | Change the value on the current page |
| Swipe left / right | Next / previous page **in this section** (wraps around; its title card shows for 0.7 s) |
| Click button | Section picker: turn to browse sections, click or tap to open. Closes itself after 8 s. |
| Hold button (~0.8 s) | End game: turn to pick the winner, Draw, or Just reset; tap to confirm, click to cancel |
| Tap the Undo pill | Undo the last change (pill shows for 6 s on Life, Commander and Poison) |
| Hold the bottom of the screen | Undo, any time, on any page you can change things on |
| Hold left / right side (Life page) | -10 / +10, repeating while you hold |

The button is the gray strip below the screen; the ring itself doesn't press.

**Waveshare knob** (no button; the knob doesn't press in):

| M5 Dial | Waveshare knob |
|---|---|
| Click button | **Double-tap** the screen |
| Hold button | **Long-press** anywhere a page doesn't already use (not the bottom edge, not the sides of the Life page) |
| Beep | Haptic click, from the built-in motor (Settings → Display → Haptics) |

Because of the double-tap, a single tap takes effect about a quarter second after you lift your finger.
Quick changes made within 1.5 seconds of each other undo together. Undoing an attack you sent also reverses it on the dials you hit.

## Sections and pages

Pages are grouped into **sections**. Click the button and turn to pick a section; swipe to move between its pages. Each section remembers the page you were last on.

| Section | Pages |
|---|---|
| **Damage** | Life · Commander · Poison · Attack (Table and Pod) |
| **Counters** | one page per counter (see below) |
| **Table** | Table (Table, Pod, Watch) · Turns · Shared (monarch, initiative, day/night) |
| **Game** | History |
| **Settings** | Player · Game · Display · Wi-Fi & Update |

**Damage**
- **Life**: your life total.
  - **Top badges** show what's active: crown (monarch), doorway (initiative), sun or moon (day/night), castle (city's blessing). Gold or colored if it's yours, the holder's color if not.
  - **Bottom pills** show poison (P), your highest commander damage (C) and every counter above zero, by its short tag (E energy, XP experience, T treasure, TX commander tax...). Extra ones fold into "+n".
  - *Life view* setting: **Classic** (colored ring) or **Ring** (the ring empties as life drops; a gold inner arc shows life above your starting total).
  - *Background* setting: show one of your custom backgrounds behind it.
- **Commander**: damage from each opponent's commander. Tap to go to the next opponent. If they have partners, tap their name to switch between commander 1 and 2. Adding commander damage also takes it off your life.
- **Poison**: out of 10.
- **Attack** (Table and Pod): hit other players from your dial. In Table mode it changes their numbers on this dial; in Pod mode it's sent to their dials.
  - Tap the colored circles along the top to pick one or more targets.
  - Turn the ring to set the amount, then tap the middle to send.
  - Bottom left: tap to cycle **Damage / Commander / Infect / Heal** (Commander becomes Cmdr 1 / Cmdr 2 if you have partners).
  - Bottom right: **LL on/off** for lifelink. You gain the amount once per target hit.
  - Offline dials are skipped. Hold the bottom of the screen to undo.

**Counters**: one page each, turn to change, hold the bottom of the screen to undo:
Energy · Experience · Treasure · Food · Gold · Clue · Blood · Map · Powerstone · Ticket · Speed (max 4) · Ring tempts you (max 4) · Storm (resets every turn) · Radiation · Commander tax (counts casts, shows the tax) · City's Blessing (yes/no).

**Table**
- **Table** (Table, Pod, Watch): everyone's life, in turn order. Green arrow = whose turn it is, gold ring = monarch, orange ring = initiative, small green number = poison.
  In Table mode: tap a player, then turn the ring to change their life. Tap them again to switch to poison. Hold the bottom of the screen to undo.
- **Turns**: tap to spin for the first player. After that, the active player taps to end their turn.
  - **Turn order:** tap the top of the Turns page. Turn the ring to pick which color sits in seat 1, tap, then seat 2, and so on. In a pod, only the dial that started the game can do this, and the order goes to every dial. The order carries over to the next game. Until it's set, turns go by color.
  - Shows the round, whose turn it is, the turn clock, the game clock, and your total time on your turns.
  - *Turn timer* setting: Count up, or a 1/2/3/5/10 minute limit that beeps on your dial when your time runs out.
  - Eliminated players are skipped. If the active player's dial goes offline, anyone can end the turn.
- **Shared**: **Monarch** and **Initiative** (turn to move them to a player or nobody) and **Day / Night**. Tap the top or bottom to switch between them. Changes show on every dial.

**Game**
- **History**: the last 10 games. Turn to scroll. Shows the winner, rounds, minutes, players, your final life, a chart of your life over the game, and your overall wins.

**Settings**: four pages. On each, tap for the next item, turn to change it.
- **Player**: name, color, partner commanders
- **Game**: starting life, mode, pod code, opponents, turn timer
- **Display**: life view, font, background, brightness, sound, auto sleep
- **Wi-Fi & Update**: Wi-Fi setup page, update over Wi-Fi

You're shown as **ELIMINATED** at 0 life, 10 poison, or 21 damage from one commander. To start over, hold the button and pick a result (or **Just reset**).

## Pod mode
1. On every dial: Settings → Mode → **Pod**. Set the same **Pod code** (1-99) on every dial at your table.
2. A couple of seconds later the dial shows **Pick your color**, with only the colors nobody else in the pod has. Turn to choose, tap to confirm. It opens again whenever the dial rejoins (after a restart or a new pod code), with your last color ready if it's still free. If two people grab the same color at the same moment, one of them is asked to pick again.
3. Whoever starts the game sets the turn order from the Turns page (tap the top).
4. Optional: set a **name** (Settings → Player → Your name: turn to pick a letter, tap for the next letter, click to finish; or type it in the flasher or on the Wi-Fi page). Names show on every dial instead of colors.
5. Turn on **Partner** if you're playing partner commanders.

Dials with a different pod code ignore each other, so two pods at the same store don't mix.
Ending a game on any dial starts a new game on all of them, and every dial records the result in its History.
A dial that was asleep during a reset catches up when it wakes.

**Watch mode** is for spectators: it follows the pod's table, turns and history but doesn't play or send anything.

## Startup animation (Waveshare knob)

When the knob turns on it plays a short animation; a tap or a turn skips it. Out of the box that's a quick ring sweep in your color. To use your own, open the flasher's **Customize → Startup** tab, **Choose GIF or picture** (a still picture shows for 2 seconds), adjust **Zoom** while the round preview plays, and **Send to device**. Clips are trimmed to 8 seconds and up to 20 frames a second; if it's too big, the flasher lowers the quality, then the frame rate, until it fits (about 8 MB of room). **Remove** goes back to the built-in one. Have a video? Convert it to a GIF first. Waking from auto sleep skips the animation.

## Customizing

In the flasher, open the **Customize** tab and click **Connect** (the Dial must be on, not in download mode).

- **Background**: pick a slot (up to 12), choose any picture, adjust **Darken** and **Zoom** while watching the round preview, then **Send to Dial**. **Show on Life page** makes it the Life-page background. You can also switch backgrounds on the Dial (Settings → Display → Background) or on the Wi-Fi page.
- **Icons**: replace any of the status badges (monarch, initiative, day, night, city's blessing) or counter icons (each counter, poison, commander damage) with your own picture. Counter icons show on the counter's page and replace its tag on the Life page. Pictures are shrunk to 20x20; transparent PNGs look best. **Use built-in** puts the original back.
- **Fonts**: the device comes with Classic, Cinzel, Almendra, Medieval, Oswald, Exo 2 and Orbitron; switch under Settings → Display → Font. To add your own, choose a TTF or OTF file in the **Fonts** tab, adjust **Size** (and **Boldness** for variable fonts) while watching the round preview, **Send to device**, then **Use this font**. The M5 Dial holds one font of your own, the Waveshare knob three. Fonts are turned into pictures of each character on your PC, so a font needs at least A-Z and 0-9.

- **History**: **Read history** shows the Dial's saved games; **Export CSV** (Excel, Google Sheets) or **Export JSON** saves them. With "Keep a running log" on, the flasher keeps every game it has seen in a log on your PC, so you're not limited to the Dial's last 10. The Wi-Fi setup page also has **Download history (CSV)**.

Images and your own fonts are stored in their own part of the Dial's memory, so firmware updates keep them. Only the flasher's "Erase everything first" removes them.

## Dim and auto sleep
- **Dim:** after 2 minutes without you touching the dial, the screen drops to 15% brightness. The first turn, tap or click only wakes it. Pod events never brighten a dimmed screen.
- **Auto sleep:** after 30 minutes with no activity (your input, an attack on you, or a pod-wide new game), the dial saves and turns off. It warns 60 s before; any input cancels. Press **WAKE** on the back to turn it back on; the game comes back as it was.
- Settings → Display → Auto sleep: Off, 15, 30 or 60 minutes.
- **On USB power, auto sleep is off.** The Dial has no pin that reports USB power, so the first time a dial on USB reaches the timeout it shows the countdown once, tries to power off, finds it's still running, and stays on from then on. It still dims.
- To turn it off by hand on battery, press **RST** on the back.
- **Waveshare knob:** the slide switch turns it on and off. Auto sleep puts it into deep sleep instead: **turn the knob to wake it**. On USB it doesn't sleep. The knob's second chip runs Waveshare's own firmware and isn't controlled by ours, so it may keep drawing a little power while asleep; use the switch when you're done for the night.

## Battery

**Waveshare knob:** the battery version comes with an 800 mAh cell, and the charger and power switch are on the base board. Settings → Wi-Fi & Update → **Update** shows the supply voltage under "turn: check". If it drops as the battery runs down, battery level can be added; if it always reads about 5 V, the base board hides it.

**M5 Dial:** it takes a 1S LiPo on a **1.25 mm 2-pin** socket inside the case, under the USB-C port (remove the two hex screws and the orange frame on the back). The board marks **B+** on the left pin. Many cheap 1.25 mm cells are wired the other way round: check polarity with a meter before plugging one in.

## For developers

### Building
1. Install VS Code + the PlatformIO extension.
2. Open this folder (the one with `platformio.ini`), pick the environment in the status bar (`m5dial` or `waveshare-knob`) and click Build / Upload.

Every build also writes `dist\mtg-dial-<board>-<version>.zip` (for the flasher) and `dist\mtg-dial-<board>-<version>-ota.bin` (for Wi-Fi updates).

Device differences live in `src/hw.h` (screen, knob, touch, haptics, power). `main.cpp` lays screens out in 240x240 coordinates; on the Waveshare knob `hw::Canvas` multiplies them by 1.5 and uses the next font size up, so everything is drawn at the panel's full 360x360. Custom backgrounds are still stored at 240x240 and scaled up when shown. The version comes from `custom_fw_version` in `platformio.ini`, or from the release tag on GitHub.

### Fonts
The built-in fonts are `fonts/dial.bin` and `fonts/knob.bin`, made from `fonts/src/` by `python tools/make_fonts.py` (needs Pillow) and embedded in the firmware. Only add new ones at the end of its list, because the setting stores the position. `flasher/fontpack.py` describes the format and `src/fontpack.h` draws it. The six typefaces are under the SIL Open Font License; each license is next to its font in `fonts/src/`.

### Releasing
Publish a GitHub release with a new, higher tag (e.g. `v0.3.1`). The workflow in `.github/workflows/release.yml` builds the firmware for both devices and the flasher .exe and attaches them to the release; watch it in the **Actions** tab. Flashers and Dials pick up the update from there.

The flasher's source and build steps are in [`flasher/README.md`](flasher/README.md).

### Tuning (top of `src/main.cpp`)
- `ENC_DIV` / `ENC_DIR` (per device, in `src/hw.h`): encoder counts per click, and -1 if clockwise counts down.
- `SWIPE_MIN`: how far a swipe has to travel (pixels).
- `UNDO_GROUP_MS`, `UNDO_PILL_MS`, `HOLD_REPEAT_MS`, `TITLE_MS`, `PICKER_MS`: feel/timing.

## Not done yet / ideas
- Waveshare: full-resolution (360x360) backgrounds
- Power off / on from the front (for use in a case)
- Deck profiles (which counters, partner, background per deck)
- Custom counters
- Adjustable knockout limits (house rules)
- Dice and coin flips

## Changes
- **0.5.0**: fonts. Six new typefaces besides the classic look (Settings > Display > Font), drawn smooth on both devices, plus a Fonts tab in the flasher to add your own.
- **0.4.1**: battery meter on the Waveshare knob (Life page, and percent + voltage on Settings > Update), and auto sleep now stays off while it is on USB; Waveshare knob screen and touch turned 180 degrees; text always fits inside the ring on both devices (long names and titles drop to a smaller font); page dots follow the ring when a section has many pages; the settings page no longer draws two hints on top of each other.
- **0.4.0**: Waveshare ESP32-S3 1.8" knob support, drawn at its full 360x360 (double-tap and long-press instead of the button, haptic clicks, deep sleep with turn-to-wake); startup animation, customizable on the knob from the flasher's new Startup tab; the flasher's Device box follows the connected device; sections (click + turn picks a section, swipe moves inside it and wraps); every counter gets its own page; new counters: Clue, Blood, Map, Powerstone, Ticket, Speed, Ring tempts you, Commander tax; Settings split into four pages; history export (flasher and Wi-Fi page) with a running log on your PC; the Wi-Fi password is no longer stored. Settings carry over; the game in progress resets once.
- **0.3.0**: custom backgrounds and icons; settings over USB from the flasher's Customize tab; the outer ring no longer covers backgrounds.
- **0.2.0**: Life-page status badges and counter pills; Gold counter; Wi-Fi setup page; update over Wi-Fi from GitHub releases.
- **0.1.0**: first release.
