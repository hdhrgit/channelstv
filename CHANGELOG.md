# Changelog

## v0.11.1 (2026-12-12)

- Fixed: an update installed from the board's own screen (Settings → Update, tap to install)
  could crash the board part-way and leave it on the old version, on the AMOLED-1.8 every time
  it was tried. The screen is no longer drawn while the flash is written, for an image sent to
  `/api/ota` as well; the Update row shows the percent in steps of five. A board on v0.11.0
  takes this update from the web page's Update (or `POST /api/update`), which doesn't crash.

## v0.11.0 (2026-12-12)

- The board updates itself: Settings → Update looks at the latest release and installs it, from
  the release's own download, checked against its size and SHA-256. The web page's Update does
  the same and lists the last few versions to go back to, as does `POST /api/update` (both
  under the OTA updates switch). Each release now carries `versions.tsv`, the list the boards
  read. Nothing is asked of GitHub until a check is asked for.
- How the last update went shows after the restart, for an image sent to `/api/ota` as well:
  "Updated from 0.10.2 to 0.11.0", or "0.11.0 did not start: back on 0.10.2" when the board
  went back. On Version & board (Last update), the web page and `/api/status` (`last_update`).

## v0.10.2 (2026-12-06)

- When the sound runs dry while playing (a stall upstream, or hours of the speaker's clock
  running a little ahead of the broadcast's), it waits for a few seconds in hand again, with
  the picture held and "Buffering..." under it. Before, it carried on hand to mouth and the
  picture came in too late to show anything but its keyframes: about 1 fps for good, and
  `/api/screen` mostly answered "no frame". `/api/tv` counts these as `rebuffers`.

## v0.10.1 (2026-12-02)

- The web page warns when the board name looks like an address (a colon, or more than one
  dot): it belongs in Bridge address.

## v0.10.0 (2026-12-01)

- The Waveshare ESP32-S3-Touch-AMOLED-2.16 (480x480, CO5300 and CST9220): the same image runs
  on it, told apart from the AMOLED-2.06 by its touch chip. Its panel's tearing-effect line
  isn't wired to the ESP32, so its video is written unsynced. Its three keys work as the
  1.54's: PWR, KEY3 for VOL+ and BOOT for VOL-.
- A menu made for the AMOLEDs' density (about 315 px an inch, the same on all three): six
  rounded cards a page by default on black, the title on up to two lines in smaller, sharper
  text, a setting's value under its name, and a recording's length under its title ("13/24
  min" and a bar when it resumes). The playback controls' symbols are drawn larger. Titles
  wrap between words, not inside a date or a time. Settings has Text (small, medium, large)
  and Rows (5, 6 or 7 a page) for them, also as `text` and `rows` on `/api/settings`. The 1.54
  is unchanged.
- The chips page no longer calls the AMOLEDs' FT3168 touch chip missing when it only sleeps:
  it stops answering I2C some seconds after the last touch, so the page gives the ID it read
  before, with "-" for ok or missing (`"ok": null` in `/api/chips`). "Last touch" before any
  touch is "-".
- The AMOLEDs' real-time clock (PCF85063) is set from NTP, and at boot the clock starts from
  it when it holds a time (a warm boot, or a battery on the clock), until NTP answers. The
  chips page shows its time, or "-" while it was never set.
- The chips page lists the memories in a section of their own: flash (maker, ID, mode),
  PSRAM, SRAM, RTC RAM and ROM, with their clocks and peak bandwidths, what is free now, and
  the flash's partitions; `/api/chips` gives them as `memory` and `partitions`.
- The chips page shows the board's version after its name (V1 or V2 on the AMOLED-1.8)
  instead of a Version row that said "only one" on the other boards.
- The status and chips pages refresh once a minute (they did every 3 s and every second), and
  not at all in a hidden tab, but at once when it shows again: every open tab asks the board.

## v0.9.2 (2026-11-30)

- Settings → Saver (and the web page, `/api/settings?saver=`): after a minute untouched the
  menus give way to the clock (as before), dim to 10 %, go dark, or stay as they are; on USB as
  on battery. A touch only wakes them.
- Settings → Clock (`clockbright=`): the backlight while the clock shows, 10 to 100 %,
  20 by default; it used to stay at the Backlight level.
- `/api/status` gives the backlight's level now (`backlight`), and `/api/touch` on the
  screensaver only takes it away, as a finger does.

## v0.9.1 (2026-11-30)

- Faster video, and Fill on the AMOLED-2.06 at 24 fps (it was about 20):
  - Video is drawn straight from the decoder's frames instead of a copy of each. The decoder
    (VideoJet a8fee45, `vj_decoder_set_hold_frames`) keeps the five the player queues, so
    decoding is faster and playback takes less PSRAM.
  - Sideways, the picture's rows are written where the panel wants them instead of being moved
    over afterwards.
- README and the release notes: flashing the full image at `0x0` resets the settings; how to
  write it over USB without losing them.

## v0.9.0 (2026-11-30)

- The Waveshare ESP32-S3-Touch-AMOLED-2.06 (410x502, CO5300 and FT3168): the same image runs on
  it, told apart from the AMOLED-1.8 at start-up, with everything the AMOLED-1.8 does. Sideways it
  asks the bridge for 502x282 (16:9), 502x376 (4:3) or 502x410 (Fill); 16:9 plays at 24 fps.
- Faster sideways video on a picture whose width isn't a multiple of 8 (502 on the AMOLED-2.06):
  the fast colour conversion takes any even width and column now. The same output, bit for bit.
- The centre 4:3 on the AMOLEDs comes at its size on the screen (448x336 on the 1.8, 502x376 on
  the 2.06), not 320x240 stretched.
- OTA updates work on the AMOLED-2.06: its flash chip runs at 120 MHz without the high
  performance mode IDF has for others.
- The web page's Picture choices show the sizes this board gets, from `/api/status`
  (`bridge.sizes`); they always said the 1.54's.
- The screenshot (`/api/screen` and the web page): the screen's own size and shape (it was
  squeezed into a square), landscape while video plays sideways, and no longer slanted on a
  410-wide screen.
- Version & board shows the flash chip's own size.

## v0.8.0 (2026-11-29)

- A clock: menus left untouched for a minute show the time, HH:MM, in a new place each minute
  and turned with the board. The time zone is a menuconfig setting, Pacific by default.
- The board sets its clock over SNTP, from the NTP server DHCP names or else `pool.ntp.org`.
- Every web answer names the board: `Server`, `X-Board`, `X-Board-Id` and `X-Uptime`, and a
  `Date` once the clock is set.
- The web page has an icon (`/favicon.ico`).
- Fixed: setting the brightness from `/api/settings` during playback could crash the board.

## v0.7.2 (2026-11-29)

- Faster deblocking in the decoder: smoother worst-case frames. The decoder change is in VideoJet:
  https://github.com/hdhrgit/VideoJet/compare/a8f4290...3cac92e

## v0.7.1 (2026-11-27)

- Fixed: the picture slowed to one frame every 2 s after about 13 hours on one channel. Long plays
  now stay right past 24 days too.
- A picture stuck on its keyframes restarts its clock within about 10 s (`clock_resets` in
  `/api/status`).
- `/api/status`: `fps_recent`, the frame rate over the last 10 s.
- Latency stays right when the packet count wraps after weeks on one channel.

## v0.7.0 (2026-11-20)

- Flash and PSRAM at 120 MHz (were 80): a faster picture. This needs a new bootloader, which an
  OTA update can't bring: flash `channelstv-v0.7.0-full.bin` over USB once; OTA works as before
  after that. Don't send this OTA image to a board on v0.6.0 or earlier; from now on, a board on
  the old bootloader refuses OTA images and says why.
- AMOLED-1.8: 24 fps by default on Fill screen too.
- Auto bitrate, AMOLED-1.8: higher rates for the full screen and for 16:9 sideways.
- Wi-Fi: after three failed tries the board scans and joins the strongest access point; it moves
  off a very weak one sooner, while playing too. `/api/status` counts the drops and gives the last
  one's reason.

## v0.6.0 (2026-11-16)

- AMOLED-1.8: faster sideways picture, 24 fps at full size; the frame rate is 24 by default, 20 on
  Fill screen.
- Settings → Bitrate: Auto (by the picture's size and frame rate) or a fixed rate.
- AMOLED-1.8 BOOT key: a tap mutes, held it turns the volume down, tapped then held up.
- Board name; the number pad in folders of numbered items; volume in steps of 5; one page per
  swipe, and a touch stops a slide.
- Upscaling is gone: the full picture now plays smoothly.
- Fixed: a dotted line across the sideways picture; restarts from `/api/screen` at full size or
  while a picture started.

## v0.5.0 (2026-11-12)

- The Waveshare ESP32-S3-Touch-AMOLED-1.8 (V1: SH8601 and FT3168; V2: CO5300 and CST816), with
  the same image as the 1.54: the board is told apart at start-up. Its panel, touch, AXP2101
  power chip (battery, charging, power-off), IO expander and keys are set up for it.
- On the AMOLED-1.8 the menus are scaled to its screen, six rows a page under a heading as tall as
  a row. The board asks the bridge for its screen's size and lets the bridge fit the picture
  (`fit=width`, or `fit=height` for a picture cropped to the screen's shape), so the picture is
  drawn one pixel per pixel.
- On the AMOLED-1.8 video turns sideways with the board, across the panel's whole height; the
  menus stay upright. Video frames are written behind the panel's refresh, timed by its
  tearing-effect line; `/api/settings?tesync=0|1` switches that until the next start.
- AMOLED-1.8 Picture setting: 16:9, 4:3 centre, or Fill screen (the middle of the picture,
  cropped to the screen's shape: the whole screen sideways). Also on the web page and in
  `/api/settings` (`picture=16x9|4x3|full`).
- AMOLED-1.8 Upscaling setting: off, 1.5x or 2x. The board asks the bridge for a smaller picture
  and scales it up, for a smoother frame rate on a busy channel. Also on the web page and in
  `/api/settings` (`scale=1|1.5|2`).
- AMOLED-1.8 keys: PWR stops playback or goes back, held 3 s powers off, and switches the board on;
  BOOT also goes back, and held steps the volume down and round, stopping at 50 % the second time.
- H.264 decoding with [VideoJet](https://github.com/hdhrgit/VideoJet) (Apache-2.0), fetched by
  the component manager from git, pinned to a commit; `esp_h264` stays selectable in
  menuconfig. `/api/perf` shows the decoder's timings.
- Settings → Version & board: the board, its display and each chip with its ID, the firmware build,
  the Wi-Fi signal and channel, the battery, free memory, uptime and why it last started. The web
  page links a Board and chips page (`/chips`, `/api/chips`); `/api/status` names the board.
- A quick flick slides through many pages, with the page number large, and fetches only the page
  it stops on; a tap stops it.
- The last page of a folder shows its last full page of rows, and coming back up from a folder
  keeps each folder's own count.
- A page turn keeps the rows on the screen until the next page comes, instead of blanking them.
- The heading's page number, battery and Wi-Fi take only the room their text needs.
- Wi-Fi joins the strongest access point of its network, moves to a much stronger one when weak
  and idle, and the signal shown is smoothed.
- A recording whose stream ends before its last minute keeps its place to resume from.
- AMOLED-1.8 Frame rate setting: 24, 20 or 15 fps (default 15), also on the web page and in
  `/api/settings` (`fps=`). The board asks the bridge for that rate (`fps=` on every stream
  request). The 1.54 always asks for 24 fps and has no Frame rate or Upscaling setting.
- Faster video on both boards: the decoder hands its frame over while it decodes the next, the
  colour conversion and the sideways turn use the chip's vector instructions, and the drawing
  runs from internal memory.
- A board that can't keep up with a stream slows its picture down instead of dropping it: a late
  frame still shows when no newer one is waiting, and half a second behind it skips to the next
  keyframe. The web page keeps answering while it does.
- A slow stream no longer freezes the picture at its first frame.
- The AMOLED-1.8 checks that the bridge can fit its picture (the fits in the bridge's
  `/api/caps`, or its version where it has none). With an older bridge it plays nothing and
  says "Update dlna-bridge to 0.99.12 or later", on the screen, on the web page and in
  `/api/status` (`bridge.update`).
- The Wi-Fi setup hotspot (with its QR code) opens two minutes after start only if the board
  hasn't been on its network at all since. The board keeps its saved network and keeps trying
  it, and leaves the setup by itself when it joins. A network lost later is only rejoined.
- `/api/perf` also reports the largest free block of PSRAM (`psram_largest`).
- Builds without warnings.
- Needs: on the AMOLED-1.8, dlna-bridge 0.99.12 or later (for `fit=width` and `fit=height`), with
  0.99.13 or later recommended when several players watch the same channel. The 1.54 asks the
  bridge as before and works with older bridges (v0.99.10 or later).

## v0.4.1 (2026-11-12)

- With no bridge found (or not answering), the top screen still has a Settings row under the
  note, so Web control can be set to full and the bridge's address entered on the web page.
- With no bridge found, the note says to install dlna-bridge.

## v0.4.0 (2026-11-08)

- The centre 4:3 picture comes from the `esp32` profile with the bridge's stream overrides
  (`w=240&h=192&fit=crop43`); the bridge needs only the `esp32` client, and the `esp32_4x3` one
  can go.
- `/api/settings` takes `picture=16x9|4x3` instead of `profile=`; `/api/status` says
  `bridge.picture` and no longer `bridge.profiles`. The 4:3 choice starts over at 16:9.
- The screen refreshes at 48 Hz, twice the video's 24 fps. The picture is turned in software,
  so the panel is always written along its own scan, whichever way the board is held.
- While charging, the heading shows the battery level next to the charge symbol. On the charger
  the voltage reads high, so it maps through a charging curve: the level only rises and stays
  at 99 % until charging ends.
- Settings: Backlight (20 to 100 %, default 80), and on battery Dim (30 s, 1, 5 or 10 min, or
  never; default 1 min) and Off (1, 5, 10 or 30 min, or never; default 5 min), also on the web
  page and in `/api/settings` (`brightness=`, `dim=`, `off=`).
- The dim timer starts when USB power goes, so unplugging no longer turns the screen off at
  once; plugging in doesn't wake a dimmed or dark screen.
- Settings: About is now Version, with the version on the row; tapping it opens a page headed
  with the version, showing the board's address and the bridge's address, version, how it was
  found and its whole name (a long name scrolls once). The web page shows both versions, and
  `/api/status` the bridge's.
- The heading's title no longer runs into the page number, and the bridge's name scrolls once,
  slowly, when the top menu appears.
- The board accepts the `esp32` profile built into newer bridges when the bridge's settings have
  no `esp32` client of their own.
- Needs: dlna-bridge v0.99.10 or later, for the 4:3 picture.

## v0.3.0 (2026-11-07)

- Web page: search the titles of recordings, movies and shows, with the bridge's UPnP Search
  where it has one (every episode too), else the page's own; a result plays on the board (a
  recording with its seek keys and position) or opens the show's episodes.
- Resume shared with the DVR's other players: a recording starts where the bridge says it was
  left (`upnp:lastPlaybackPosition`, H:MM:SS(.mmm) or seconds), else where the board left it.
- Recordings not watched yet (`upnp:playbackCount` 0) carry a dot, on the screen and the page.
- README: the web page and the API, with what answers while Web control is read-only.
- Builds leave out LVGL's bundled examples and demos.
- Needs: search, the shared resume and the dots need a bridge that offers them; older bridges
  still work (the page then searches Movies, Recent recordings and TV Shows itself).

## v0.2.1 (2026-11-06)

- Settings → Web control: full, read-only (the default, also after updating) or off. Read-only
  serves the status page and `/api/status` only; off runs no web server. Only a finger on the
  board loosens it. OTA updates keep their own switch; the setup hotspot's page always works.
- The battery in the screen's heading: percentage and symbol (the charge symbol while charging),
  red at 15 % and under; `/api/status` says whether a battery reads.
- The heading's title, page number and battery no longer cut or wrap each other (the number
  pad's typed channel shows again).
- README: a demo GIF of the board.

## v0.2.0 (2026-11-06)

- Release images from GitHub Actions: `full.bin` (first install at `0x0`, USB or the browser),
  `ota.bin` (updates over Wi-Fi) and `SHA256SUMS`; reproducible builds.
- First boot: the board opens the hotspot `channelstv-setup` with a QR code to join it; its page
  picks the Wi-Fi network. The hotspot also opens if the saved network is gone for two minutes.
- The board checks the bridge's `esp32` and `esp32_4x3` client profiles and says what's wrong
  instead of a black screen.
- Recordings: ⏮ 30 s / ⏭ 30 s in the playback controls (DLNA time seek), a position bar in
  Info, and resume where a recording was left.
- The screen turns with the board (auto, or a fixed rotation in Settings).
- OTA updates are off until turned on in Settings on the board.

Needs: the DLNA bridge for Channels DVR with the `esp32` client profiles (README, Bridge setup);
seeking needs the bridge's client set to seek by time.

Limits: the Waveshare ESP32-S3-Touch-LCD-1.54 only; the setup hotspot is open (no password)
while it runs; the web page and API have no login.

## v0.1.0

- Finds the bridge, browses its folders and plays live TV and recordings with sound.
