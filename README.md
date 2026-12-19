# MTG Commander Dial

Life, commander damage, poison, counters, turns and game history for Magic: The Gathering Commander, on the **M5Stack Dial** (ESP32-S3).

Four modes (Settings → Mode):
- **Solo**: just you. Tracks your life, poison, counters, and commander damage from 1-5 opponents.
- **Table**: one dial runs the whole table. Also tracks every opponent's life and poison, and the Attack page hits them right on this dial.
- **Pod**: every player has a dial; dials sync over ESP-NOW (no Wi-Fi network needed).
- **Watch**: a spectator dial that follows a pod.

## Install

You need a Windows PC and a USB-C **data** cable (some cables only charge).

1. Go to this repo's **[Releases](../../releases/latest)** and download **MTG.Dial.Flasher.exe**.
2. Run it. Windows may say "Windows protected your PC" because the program isn't code-signed: click **More info → Run anyway**.
3. Plug in the Dial. Pick **M5Stack Dial**, leave the newest firmware selected, and click **Flash**.
4. If it can't connect, it shows how to put the Dial in download mode: take off the orange frame on the back, hold the **G0** button on the Stamp (the round "0" on its label) while plugging in USB, then let go. Unplug and replug when flashing finishes.

All dials in a pod must run the same firmware version.

## Set it up

Three ways, all doing the same thing. Use whichever is handy:

- **On the Dial:** Settings (tap for the next item, turn to change it).
- **Flasher → Customize tab** (USB): click **Connect**, change settings, **Save to Dial**. This is also where you load custom backgrounds and icons (see [Customizing](#customizing)).
- **Wi-Fi setup page** (phone or computer, no internet needed): on the Dial, Settings → **Wi-Fi setup** → turn. The Dial makes its own Wi-Fi network called `MTG-Dial-<name>-XX`. Join it and open **192.168.4.1** (many phones open it automatically). Press the Dial's button, or **Done** on the page, when you're finished. It also closes itself after 10 idle minutes. Pod radio is paused while it's open.

## Updating

- **Flasher (USB):** it checks for a newer release when it opens (set the repo in its **Settings** first, e.g. `Staticouch/mtg-dial`). Click **Download update**, then **Flash**. Your settings, history and images are kept.
- **Over Wi-Fi:** enter your home Wi-Fi and the GitHub repo once (flasher Customize tab or Wi-Fi setup page). Then on the Dial: Settings → **Update** → turn. It shows the new version and installs it if you turn right. If the download fails, the old firmware stays. If a new firmware ever won't start, re-flash it over USB with the flasher.
- **Wi-Fi setup page:** you can also upload a release's `-ota.bin` file from the page.

## Controls
| Action | What it does |
|---|---|
| Turn ring | Change the value on the current page |
| Swipe left / right | Next / previous page (its title card shows for 0.7 s first) |
| Click button | Page picker: turn to browse title cards, click or tap to open. Closes itself after 8 s. |
| Hold button (~0.8 s) | End game: turn to pick the winner, Draw, or Just reset; tap to confirm, click to cancel |
| Tap the Undo pill | Undo the last change (pill shows for 6 s on Life, Commander and Poison) |
| Hold the bottom of the screen | Undo, any time, on any page you can change things on |
| Hold left / right side (Life page) | -10 / +10, repeating while you hold |

The button is the gray strip below the screen; the ring itself doesn't press.
Quick changes made within 1.5 seconds of each other undo together. Undoing an attack you sent also reverses it on the dials you hit.

## Pages
- **Life**: your life total.
  - **Top badges** show what's active: crown (monarch), doorway (initiative), sun or moon (day/night), castle (city's blessing). Gold or colored if it's yours, the holder's color if not.
  - **Bottom pills** show poison (P), your highest commander damage (C) and every counter above zero: E energy, X experience, T treasure, F food, G gold, S storm, R radiation. Extra ones fold into "+n".
  - *Life view* setting: **Classic** (colored ring) or **Ring** (the ring empties as life drops; a gold inner arc shows life above your starting total).
  - *Background* setting: show one of your custom backgrounds behind it.
- **Commander**: damage from each opponent's commander. Tap to go to the next opponent. If they have partners, tap their name to switch between commander 1 and 2. Adding commander damage also takes it off your life.
- **Attack** (Table and Pod): hit other players from your dial. In Table mode it changes their numbers on this dial; in Pod mode it's sent to their dials.
  - Tap the colored circles along the top to pick one or more targets.
  - Turn the ring to set the amount, then tap the middle to send.
  - Bottom left: tap to cycle **Damage / Commander / Infect / Heal** (Commander becomes Cmdr 1 / Cmdr 2 if you have partners).
  - Bottom right: **LL on/off** for lifelink. You gain the amount once per target hit.
  - Offline dials are skipped. Hold the bottom of the screen to undo.
- **Poison**: out of 10.
- **Counters**: tap the top to go back, the bottom to go forward, turn to change.
  - Yours: Energy, Experience, Treasure, Food, Gold, Storm (resets every turn), Radiation, City's Blessing.
  - Shared by the table: **Monarch** and **Initiative** (turn to move them to a player or nobody) and **Day / Night**. Changes show on every dial.
- **Turns**: tap to spin for the first player. After that, the active player taps to end their turn.
  - **Turn order:** tap the top of the Turns page. Turn the ring to pick which color sits in seat 1, tap, then seat 2, and so on. In a pod, only the dial that started the game can do this, and the order goes to every dial. The order carries over to the next game. Until it's set, turns go by color.
  - Shows the round, whose turn it is, the turn clock, the game clock, and your total time on your turns.
  - *Turn timer* setting: Count up, or a 1/2/3/5/10 minute limit that beeps on your dial when your time runs out.
  - Eliminated players are skipped. If the active player's dial goes offline, anyone can end the turn.
- **Table** (Table, Pod, Watch): everyone's life, in turn order. Green arrow = whose turn it is, gold ring = monarch, orange ring = initiative, small green number = poison.
  In Table mode: tap a player, then turn the ring to change their life. Tap them again to switch to poison. Hold the bottom of the screen to undo.
- **History**: the last 10 games. Turn to scroll. Shows the winner, rounds, minutes, players, your final life, a chart of your life over the game, and your overall wins.
- **Settings**: tap for the next item, turn to change it. Includes Background, Wi-Fi setup and Update at the end.

You're shown as **ELIMINATED** at 0 life, 10 poison, or 21 damage from one commander. To start over, hold the button and pick a result (or **Just reset**).

## Pod mode
1. On every dial: Settings → Mode → **Pod**. Set the same **Pod code** (1-99) on every dial at your table.
2. A couple of seconds later the dial shows **Pick your color**, with only the colors nobody else in the pod has. Turn to choose, tap to confirm. It opens again whenever the dial rejoins (after a restart or a new pod code), with your last color ready if it's still free. If two people grab the same color at the same moment, one of them is asked to pick again.
3. Whoever starts the game sets the turn order from the Turns page (tap the top).
4. Optional: set a **name** (Settings → Your name: turn to pick a letter, tap for the next letter, click to finish; or type it in the flasher or on the Wi-Fi page). Names show on every dial instead of colors.
5. Turn on **Partner** if you're playing partner commanders.

Dials with a different pod code ignore each other, so two pods at the same store don't mix.
Ending a game on any dial starts a new game on all of them, and every dial records the result in its History.
A dial that was asleep during a reset catches up when it wakes.

**Watch mode** is for spectators: it follows the pod's table, turns and history but doesn't play or send anything.

## Customizing

In the flasher, open the **Customize** tab and click **Connect** (the Dial must be on, not in download mode).

- **Background**: pick a slot (up to 12), choose any picture, adjust **Darken** and **Zoom** while watching the round preview, then **Send to Dial**. **Show on Life page** makes it the Life-page background. You can also switch backgrounds on the Dial (Settings → Background) or on the Wi-Fi page.
- **Icons**: replace any of the status badges (monarch, initiative, day, night, city's blessing) or counter pills (each counter, poison, commander damage) with your own picture. Pictures are shrunk to 20x20; transparent PNGs look best. **Use built-in** puts the original back.

Images are stored in their own part of the Dial's memory, so firmware updates keep them. Only the flasher's "Erase everything first" removes them.

## Dim and auto sleep
- **Dim:** after 2 minutes without you touching the dial, the screen drops to 15% brightness. The first turn, tap or click only wakes it. Pod events never brighten a dimmed screen.
- **Auto sleep:** after 30 minutes with no activity (your input, an attack on you, or a pod-wide new game), the dial saves and turns off. It warns 60 s before; any input cancels. Press **WAKE** on the back to turn it back on; the game comes back as it was.
- Settings → Auto sleep: Off, 15, 30 or 60 minutes.
- **On USB power, auto sleep is off.** The Dial has no pin that reports USB power, so the first time a dial on USB reaches the timeout it shows the countdown once, tries to power off, finds it's still running, and stays on from then on. It still dims.
- To turn it off by hand on battery, press **RST** on the back.

## Battery

The Dial takes a 1S LiPo on a **1.25 mm 2-pin** socket inside the case, under the USB-C port (remove the two hex screws and the orange frame on the back). The board marks **B+** on the left pin. Many cheap 1.25 mm cells are wired the other way round: check polarity with a meter before plugging one in.

## For developers

### Building
1. Install VS Code + the PlatformIO extension.
2. Open this folder (the one with `platformio.ini`) and click Build / Upload.

Every build also writes `dist\mtg-dial-m5dial-<version>.zip` (for the flasher) and `dist\mtg-dial-m5dial-<version>-ota.bin` (for Wi-Fi updates). The version comes from `custom_fw_version` in `platformio.ini`, or from the release tag on GitHub.

### Releasing
Publish a GitHub release with a new, higher tag (e.g. `v0.3.1`). The workflow in `.github/workflows/release.yml` builds the firmware and the flasher .exe and attaches them to the release; watch it in the **Actions** tab. Flashers and Dials pick up the update from there.

The flasher's source and build steps are in [`flasher/README.md`](flasher/README.md).

### Tuning (top of `src/main.cpp`)
- `ENC_DIV`: encoder counts per click. If one click moves life by 4, set it to 1.
- `ENC_DIR`: set to -1 if clockwise counts down.
- `SWIPE_MIN`: how far a swipe has to travel (pixels).
- `UNDO_GROUP_MS`, `UNDO_PILL_MS`, `HOLD_REPEAT_MS`, `TITLE_MS`, `PICKER_MS`: feel/timing.

## Not done yet / ideas
- Waveshare 1.8" knob support
- Power off / on from the front (for use in a case)
- Custom counters
- Adjustable knockout limits (house rules)
- Dice and coin flips

## Changes
- **0.3.0**: custom backgrounds and icons; settings over USB from the flasher's Customize tab; the outer ring no longer covers backgrounds.
- **0.2.0**: Life-page status badges and counter pills; Gold counter; Wi-Fi setup page; update over Wi-Fi from GitHub releases.
- **0.1.0**: first release.
