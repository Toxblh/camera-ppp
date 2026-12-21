# Controls: what the big cameras do, and what Camera-PPP takes from them

Checked in December 2026. Sources at the end. Quoted words come from the pages listed; what is marked "(from use)" is
how the apps behave in the hand and was not found written down. The Apple quotes are from the iOS 13 edition of the
guide; the gestures are the same today.
Tools: `tools/ui-shots.sh` draws the interface on a computer around a camera that is not there.

## Decisions

| Thing | Decision | Why |
|---|---|---|
| Zoom chips | 1 · 2 · 4, the active chip shows the present value (`1,7×`). A tap goes there with a short glide. A tap on the chip that already shows its own value opens the ruler. | All three apps keep chips above the shutter and write the live value into the active one. 8× stays off the chips: it is 1/64 of the sensor. |
| Ruler | Press and hold (0.28 s) or drag along the chips. Logarithmic 1–8, stops at 1, 2, 4, 8 catch the mark within 7 px and buzz once. The finger moves the value from where it was, so it never has to reach the ends: about 95 px is one doubling. Value in a yellow tag beside the ruler, outside the thumb. Closes 1.7 s after the last touch. | Apple: touch and hold the zoom control, then drag. Pixel: swipe across the zoom buttons, long-press or pinch shows the slider, and it stays for a few seconds. Samsung: swipe on the presets. Same gesture everywhere, so no learning. A fixed scale with a moving mark (Pixel) was preferred to Apple's turning wheel: it is a flat strip, cheap to draw, and a tap on `4` works. |
| Pinch | Shows the same ruler and value, closes by itself. | Pixel does exactly this. |
| Double tap | 1× ↔ 2× with the glide. | Pixel's "double-tap action: zoom". Costs nothing; the first tap still focuses. |
| Zoom from the shutter | Not taken. | Samsung and Apple use a drag off the shutter for bursts or locked recording, not zoom; with the ruler one thumb-width away it adds nothing but accidents. |
| Lying on its side | The screen rotates (phosh): shutter column on the right, zoom chips and ruler upright on the right edge of the picture next to it (more = up), modes and quick settings on the far side. The screen does not rotate (rotation lock): the layout stays, icons, numbers and the thumbnail turn on the spot. | On iPhone and Pixel nothing moves in landscape, glyphs rotate in place, so the thumb of the hand at the shutter end finds everything where it was. With a rotating shell the same result needs the mirror-free relayout: whichever way the phone is turned, the shutter is under the right thumb. Modes went to the far side because the zoom is used far more often and a swipe over the picture changes modes anyway. |
| Modes | Five words, all visible, 44 px tall targets; swipe over the picture. | iOS 26 hides all but Photo and Video behind a swipe and is criticised for exactly that ("invisible by default"). |
| Quick settings | Top bar (left column when lying): torch, timer (off/3/10 s), brightness, grid, settings. Everything else in the settings page: details, RAW, volume keys, stabilisation level, calibration. | Samsung: a quick row of flash, timer, ratio, exposure with the full settings behind a gear. iOS 26 moved these into a menu and reviewers miss them. Stabilisation level left the picture: it is chosen once and it covered the lower third of the film. |
| Brightness | A button opens the same ruler as zoom, −2…+2, stops at whole steps. A second tap on the button: back to 0. The sun beside the focus ring still works. A tap on a new spot resets it, as before. | iOS 26 "Exposure" and Pixel's brightness slider are one tap away; the sun alone needs a tap first and is hard to find. |
| Hold focus and exposure | Press and hold in the picture: yellow frame instead of the ring, it does not fade, yellow note "Фокус и экспозиция" at the top, one buzz. Any tap lets go and focuses there. | Apple: "touch and hold the focus area until you see AE/AF Lock; tap the screen to unlock". Pixel has a lock icon on the focus ring; Apple's gesture needs no extra target. |
| Volume keys | Shutter, as a setting that is off by default. | See "Volume keys under phosh" below: it has a price. |
| Long shots | One place (top of the picture), one grammar. On choosing the mode, 3 s: "Ночь: 2–3 с, держите ровно", "Штатив: 3–4 с на опоре", "Звёзды: около минуты на опоре". While exposing: "Держите ровно · ещё 4 с" / "Не трогайте телефон · ещё 0:42", the ring on the shutter fills, a buzz at the end. A dark Photo says "Темно, держите ровно". | Pixel: "Hold still for a few seconds", a countdown for astrophotography. iPhone: the Night control shows the seconds and counts them down. The note moved from the middle of the picture to its top: the middle is the subject. |
| Last photo | Unchanged: round thumbnail opposite the camera switch, rough picture at once, spinner while developing. | Same place in all three. |

Not taken: turning wheel, blur behind the ruler, animated opening (the Mali-T860 pays for every layer), hidden modes, a second floating shutter, choosing the night time by hand (the engine meters it better than a guess).

## What they do

**Zoom.** Apple: tap a chip; "to zoom in beyond 2x, touch and hold the zoom control, then drag the slider"; on Pro models the wheel shows focal lengths, lights yellow at each lens and goes away when the finger leaves. Pixel: chips above the shutter; "pinch the screen or swipe across the zoom buttons to show the zoom slider"; long-press opens it too; coloured segments mark the lens stops; the slider stays a few seconds. Samsung: tap a preset (One UI 7 shows more presets after a tap), swipe on the presets for a slider. Clicks in the hand at the stops (from use).

**Volume keys.** Pixel: shutter by default, a setting changes them to zoom. Samsung: "take pictures or record video, zoom in or out, or control sound volume". Apple: shutter, hold for a burst or a film (third-party guides; Apple's own page was not readable).

**Lying on its side.** The layout is the portrait one, only glyphs turn (from use; no page describes it).

**Modes.** Apple iOS 26: two words, the rest by swipe, settings behind the mode name and a menu button. Pixel: a "photo mode carousel", with a photo/video switch under it (the switch: from use). Samsung: a carousel with "More" (from use).

**Focus and exposure.** Apple: tap, drag the sun, hold for AE/AF Lock. Pixel: tap, sliders for brightness and shadows, a lock icon. Samsung: tap, a sun slider, hold to lock (from use).

**Night.** Pixel: Night Sight turns on by itself in the dark; "Hold still for a few seconds"; astrophotography needs a stand, "your phone shows a countdown timer", "to stop taking a photo, tap Stop". iPhone: Night mode by itself, seconds on the button, a slider up to Max, counts down.

## Volume keys under phosh

phoc gives a key to the shell first when the shell subscribed to it, and phosh subscribes to the volume keys; the app sees
them only if nothing handled them. Read in the source, not tried on the phone (`phoc/src/keyboard.c`: `keyboard_execute_subscribed_binding` before
`wlr_seat_keyboard_notify_key`). The whole chain is skipped while the focused window holds a shortcut inhibitor
(`phoc_seat_shortcuts_inhibited`), which GTK asks for with `gdk_toplevel_inhibit_system_shortcuts`.

So: with "Снимать кнопками громкости" on, the window inhibits shortcuts while it is active and the keys arrive as
`XF86AudioRaiseVolume` / `XF86AudioLowerVolume`. The price is that every other shell key arrives too, the power key among
them if phosh takes it the same way (not checked). The app passes it on (`org.gnome.ScreenSaver.SetActive(true)`). Whether that blanks the screen as the key does
must be tried on the phone; if it does not, leave the setting off.

## Asked of the engine

1. **Hold** (camera.c, video.c). `void ppp_camera_set_lock(PppCamera *c, gboolean on);` in camera.h. On: the spot of the last
   `ppp_camera_focus_at` has no 15 s limit (`tap_until`) and does not ride along; when its seek ends the lens stays
   (no following in `focus_step`, no re-seek; in video no `ppp_video_focus` on lost contrast); once exposure has settled
   `meter` stops calling `ppp_expose` and the light estimate (`rg`, `bg`) stays. Off: as after `tap_until`.
   The interface is ready: meson defines `PPP_LOCK` when camera.h contains the name, and `Viewfinder.hold_at` calls it.
   Until then a hold ends after 15 s together with the engine's own.
2. **How long** (camera.c). `double ppp_camera_get_expected(PppCamera *c, PppMode mode);` seconds a shot would expose now,
   0 for an instant one. Then the mode note can say the real time, and Photo can show before the shutter that it will
   be a night shot (now `tev > 150000` is known only inside `ppp_camera_shoot`).
3. **Stop** a long shot early and keep what was gathered (Pixel has "Stop"). A minute of stars cannot be cancelled now
   except by leaving the mode.
4. **Zoom in video**, below.

## Zoom in video: cheap, by narrowing the stabiliser window

The film is a window of the ISP canvas (`sw × sh`: rear 2048×1518 from the 2104×1560 binned mode, front 2176×1632),
`CROP[level]` of its width, drawn to 1920×1080 by the GPU. Zoom is a smaller window; nothing else in the pipeline changes.

- `video.c`, `warp()`: `float k = CROP[v->level] / z;` with `z = CLAMP(c->zoom, 1, 4)`; `win[]` follows.
- `video.c`, `room()`: the same `k`. The margins grow with zoom, so the stabiliser gets more room exactly when the shake is magnified.
  `r[2]` (roll) is already capped at .035.
- Both run under `c->lock` (`ppp_video_render` takes it, `feed` runs in the camera thread inside it), where `c->zoom` is written. The film
  takes its window `AHEAD` = 12 frames after the viewfinder, so a zoom change lands 0.4 s early in the film; to be exact,
  keep `zoom[HIST]` beside `path[HIST]` and read `zoom[n % HIST]` in `warp`.
- `camera.c`, `ppp_camera_focus_at`: `mapping(c, c->video ? 1 : c->zoom, ...)` must become `c->video ? z / CROP[level] : c->zoom`,
  or taps land outside the window (today they already ignore `CROP`).
- `video.c` metering (`hist` over the whole canvas) should look at the window when `z > 1.5`, or a bright sky outside the film sets the exposure.
- Sharpness: at standard level the window is 1843 px wide, already below 1920. 2× is 922 px drawn to 1920: soft, like
  any digital zoom without the photo path's super-resolution. Beyond 2× the full-size sensor mode with an ISP crop would be the real answer, and that is not cheap.
- Interface: set `VIDEO_ZOOM = true` in window.vala; chips and ruler appear in video.

## Sources

- Apple, iPhone User Guide, "Take photos": https://support.apple.com/guide/iphone/take-photos-iph263472f78/13/ios (zoom: touch and hold, drag; AE/AF Lock; burst)
- Tom's Guide, iPhone camera tips (volume keys): https://www.tomsguide.com/features/hidden-iphone-camera-tips
- iPhone Life, Night mode seconds and slider: https://iphonelife.com/node/276946
- MacRumors, iOS 26 Camera guide: https://www.macrumors.com/guide/ios-26-camera-app/
- 9to5Mac, "iOS 26's Camera app hides key features": https://9to5mac.com/2025/10/30/ios-26s-camera-app-hides-key-features-heres-how-to-find-them/
- MacRumors, focal length wheel on iPhone 15 Pro: https://www.macrumors.com/how-to/adjust-camera-focal-length-iphone-15-pro
- Google, Pixel Camera help: https://support.google.com/pixelcamera/answer/14106982 (zoom slider, focus lock, settings)
- Google, Night Sight and astrophotography: https://support.google.com/pixelcamera/answer/9708795
- 9to5Google, the hidden zoom slider: https://9to5google.com/2021/01/29/pixel-google-camera-zoom/
- Android Police, Pixel 7 zoom interface: https://www.androidpolice.com/google-camera-zoom-tweak-pixel-7/
- Android Authority, volume keys as zoom: https://www.androidauthority.com/pixel-10-camera-volume-buttons-zoom-3592363/
- Samsung, Galaxy S25 camera: https://www.samsung.com/us/support/answer/ANS10004601 (volume keys, swipe on the shutter, quick controls)
- SamMobile, One UI 7 zoom presets: https://sammobile.com/news/one-ui-7-extra-zoom-levels-camera-assistant-not-required
- phoc, key routing: https://github.com/agx/phoc/blob/main/src/keyboard.c (mirror of gitlab.gnome.org/World/Phosh/phoc)
