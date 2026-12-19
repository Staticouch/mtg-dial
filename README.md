# MTG Commander Dial

Life, commander damage, poison, counters, turns and game history for Magic: The Gathering Commander, on the **M5Stack Dial** (ESP32-S3).
Four modes (Settings → Mode):
- **Solo**: just you. Tracks your life, poison, counters, and commander damage from 1-5 opponents.
- **Table**: one dial runs the whole table. Also tracks every opponent's life and poison, and the Attack page hits them right on this dial.
- **Pod**: every player has a dial; dials sync over ESP-NOW (no Wi-Fi network needed).
- **Watch**: a spectator dial that follows a pod.

## Flashing
1. Install VS Code + PlatformIO (or `pip install platformio`).
2. Open this folder, plug the Dial in over USB-C.
3. `pio run -t upload` (or the PlatformIO upload button).
   If it won't connect: hold the small G0 button on the Stamp-S3 module inside the Dial while plugging in USB, then release (download mode).

All dials in a pod must run the same firmware version.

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

Quick changes made within 1.5 seconds of each other undo together. Undoing an attack you sent also reverses it on the dials you hit.

## Pages
- **Life**: your life total. Footer shows poison, highest commander damage, and MON / INIT if you hold the monarch or initiative.
  *Life view* setting: **Classic** (colored ring) or **Ring** (the ring empties as life drops; a gold inner arc shows life above your starting total).
- **Commander**: damage from each opponent's commander. Tap to go to the next opponent. If they have partners, tap their name to switch between commander 1 and 2. Adding commander damage also takes it off your life.
- **Attack** (Table and Pod): hit other players from your dial. In Table mode it changes their numbers on this dial; in Pod mode it's sent to their dials.
  - Tap the colored circles along the top to pick one or more targets.
  - Turn the ring to set the amount, then tap the middle to send.
  - Bottom left: tap to cycle **Damage / Commander / Infect / Heal** (Commander becomes Cmdr 1 / Cmdr 2 if you have partners).
  - Bottom right: **LL on/off** for lifelink. You gain the amount once per target hit.
  - Offline dials are skipped. Hold the bottom of the screen to undo.
- **Poison**: out of 10.
- **Counters**: tap the top to go back, the bottom to go forward, turn to change.
  - Yours: Energy, Experience, Treasure, Food, Storm (resets every turn), Radiation, City's Blessing.
  - Shared by the table: **Monarch** and **Initiative** (turn to move them to a player or nobody) and **Day / Night**. Changes show on every dial.
- **Turns**: tap to spin for the first player. After that, the active player taps to end their turn.
  - **Turn order:** tap the top of the Turns page. Turn the ring to pick which color sits in seat 1, tap, then seat 2, and so on. In a pod, only the dial that started the game can do this, and the order goes to every dial. The order carries over to the next game. Until it's set, turns go by color.
  - Shows the round, whose turn it is, the turn clock, the game clock, and your total time on your turns.
  - *Turn timer* setting: Count up, or a 1/2/3/5/10 minute limit that beeps on your dial when your time runs out.
  - Eliminated players are skipped. If the active player's dial goes offline, anyone can end the turn.
- **Table** (Table, Pod, Watch): everyone's life, in turn order. Green arrow = whose turn it is, gold ring = monarch, orange ring = initiative, small green number = poison.
  In Table mode: tap a player, then turn the ring to change their life. Tap them again to switch to poison. Hold the bottom of the screen to undo.
- **History**: the last 10 games. Turn to scroll. Shows the winner, rounds, minutes, players, your final life, a chart of your life over the game, and your overall wins.
- **Settings**: tap for the next item, turn to change it.

You're shown as **ELIMINATED** at 0 life, 10 poison, or 21 damage from one commander.

## Pod mode
1. On every dial: Settings → Mode → **Pod**. Set the same **Pod code** (1-99) on every dial at your table.
2. A couple of seconds later the dial shows **Pick your color**, with only the colors nobody else in the pod has. Turn to choose, tap to confirm. It opens again whenever the dial rejoins (after a restart or a new pod code), with your last color ready if it's still free. If two people grab the same color at the same moment, one of them is asked to pick again.
3. Whoever starts the game sets the turn order from the Turns page (tap the top).
4. Optional: Settings → **Your name** (turn the ring to pick a letter, tap for the next letter, click to finish). Names show on every dial instead of colors.
5. Turn on **Partner** if you're playing partner commanders.

Dials with a different pod code ignore each other, so two pods at the same store don't mix.
Ending a game on any dial starts a new game on all of them, and every dial records the result in its History.
A dial that was asleep during a reset catches up when it wakes.

**Watch mode** is for spectators: it follows the pod's table, turns and history but doesn't play or send anything.

## Dim and auto sleep
- **Dim:** after 2 minutes without you touching the dial, the screen drops to 15% brightness. The first turn, tap or click only wakes it. Pod events never brighten a dimmed screen.
- **Auto sleep:** after 30 minutes with no activity (your input, an attack on you, or a pod-wide new game), the dial saves and turns off. It warns 60 s before; any input cancels. Press the button to turn it back on; the game comes back as it was.
- Settings → Auto sleep: Off, 15, 30 or 60 minutes.
- **On USB power, auto sleep is off.** The Dial has no pin that reports USB power, so the first time a dial on USB reaches the timeout it shows the countdown once, tries to power off, finds it's still running, and stays on from then on. It still dims.

## Tuning (top of `src/main.cpp`)
- `ENC_DIV`: encoder counts per click. If one click moves life by 4, set it to 1.
- `ENC_DIR`: set to -1 if clockwise counts down.
- `SWIPE_MIN`: how far a swipe has to travel (pixels).
- `UNDO_GROUP_MS`, `UNDO_PILL_MS`, `HOLD_REPEAT_MS`, `TITLE_MS`, `PICKER_MS`: feel/timing.

## Not done yet / ideas
- Custom counters
- Adjustable knockout limits (house rules)
- One dial running the whole table
- Dice and coin flips

## New in 0.2.0

### Life-page status
- **Top badges** show what's active at the table: crown (monarch), doorway (initiative), sun or moon
  (day/night) and castle (city's blessing). Gold/colored if it's yours, the holder's color if not.
- **Bottom pills** show poison (P), your worst commander damage (C) and every counter above zero:
  E energy, X experience, T treasure, F food, G gold, S storm, R radiation. Extra ones fold into "+n".
- **Gold** is a new counter on the Counters page. (Adding it resets the in-progress game once.)

### Wi-Fi setup page (Settings → Wi-Fi setup → turn)
The Dial makes its own Wi-Fi network called `MTG-Dial-<name>-XX`. Join it from a phone or computer and
open **192.168.4.1** (many phones open it automatically). Nothing goes to the internet.
- Change any setting, plus your home Wi-Fi and GitHub repo for updates.
- **Install firmware file**: upload an `-ota.bin` from a release.
- Press the Dial's button (or **Done** on the page) to go back. It also closes after 10 idle minutes.
- Pod radio is paused while the page is open.

### Update over Wi-Fi (Settings → Update → turn)
Joins your home Wi-Fi, checks the GitHub repo's latest release, shows the version, and installs it if you
turn right. The old firmware stays if the download fails or is interrupted. If a new firmware ever won't
start, re-flash it with the MTG Dial Flasher over USB. The connection to GitHub isn't certificate-checked
(fine on your home network).

Releases need a `mtg-dial-m5dial-<version>-ota.bin` asset. The build makes it in `dist\` and the GitHub
release workflow uploads it.

## New in 0.3.0

- **Custom backgrounds and icons**, loaded with the MTG Dial Flasher's **Customize** tab over USB.
  Up to 12 backgrounds (pick one in Settings → Background, the Wi-Fi page or the flasher) and custom
  icons for the status badges and counter pills. Stored in their own flash area, so firmware updates keep them.
- **USB settings**: the flasher can read and change every setting over USB.
- The outer ring is now drawn as a ring (not a filled disc) so backgrounds show through.
