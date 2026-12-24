# 60 pictures a second from the rear sensor: what it gives and how the app would use it

Date: 2026-12-23. The driver is ready in `driver/imx258/` (see `driver/README.md`) and has **not run on the phone yet**. Everything below about
the new modes is worked out from the register settings; what was measured says so.

## What the fast mode is

The binned mode of today with the pixel clock of the full size: 2104x1480, a row every 10.93 us instead of 20.84, 60.0 frames a second.
With a longer pause between frames it gives any lower rate, and the rows stay twice as fast. So there are two gains, and the first one is
free of charge:

**1. Half the jelly at 30 a second.** The top and the bottom of a frame are 16.2 ms apart instead of 32.5. GPU, encoder, light: as now.
**2. 50 or 60 frames.**

What is left of the bending after the film's correction (straight line between the camera's positions of neighbouring frames), worked out from the
gyroscope records of 23 December at 1600 px focal length, px of the canvas. It counts only what the straight line misses, not the errors of the measured movement:

| | bend before correction, median | left, rms | worst row, 95 % of frames |
|---|---|---|---|
| waved about on purpose, 25 s: now | 5.9 | .89 | 2.6 |
| fast rows, 30 a second | 2.8 | .57 | 1.9 |
| 60 a second | 2.8 | .23 | .66 |
| film in a calm hand, 9 s: now | 1.7 | .15 | .43 |
| fast rows, 30 a second | .8 | .10 | .30 |
| 60 a second | .8 | .04 | .11 |

What it may cost: the sensor reads a row in half the time, which can raise the read noise. The full size reads at this speed already.
To be measured first (`tools/noise.c` is for RAW; for films "... of the noise left" in the log of a film of the same dark scene in both modes).

## Budget at 60 (16.7 ms a frame)

| | measured now | at 60 |
|---|---|---|
| Sensor link | 1224 Mbit/s a lane at full size | the same |
| ISP | front film 240 Mpixel/s, full size experiment 381 | 187 |
| Memory written by the ISP | 140 MB/s | 273 (front film 160, full size experiment 565) |
| GPU, film frame | 5.2 ms, with the noise filter 11.4 (`tools/film-bench.c`, warm phone) | a third or two thirds of all its time, before the viewfinder |
| Encoder, 1920x1080 | **16.5 to 16.8 ms**, whatever the number of buffers inside | **none left: 59 to 61 a second at most** |
| Encoder, 1664x936 | 12.5 ms | 75 % |
| Encoder, 1280x720 | 8.6 ms | 52 % |
| Processor (movement, exposure, focus), viewfinder not drawn | 7.3 ms a frame, 22 % of one core | the same a frame, 44 % |

The encoder decides. 1080p at 60 would drop frames at the first hiccup. Two ways out:

- **1080p at 50.** 20 ms a frame leaves the encoder 17 % of slack. And a lamp on 50 Hz mains pulses 100 times a second: at 50 frames the exposure can be
  20 ms, two whole pulses, no flicker and twice the light of the 10 ms that 60 a second allows. The camera program's own steps of 10 ms give this by themselves
  (20 ms of exposure and 16 rows of margin: 49.5 a second). **This is the one to try first.**
- 1664x936 at 60: the window of the stabiliser is 1843 px of the canvas, so some 10 % of the detail go.

## Light

Films now expose up to 30 ms. At 60 it is 16.5 ms at most, 10 ms without flicker: 1.6 stops less in a room. At 50 it is 20 ms, .6 stops less.
The room of the live recordings (20 ms x6) is at the edge for 50 and too dark for 60. So the fast rate belongs to a switch in the settings, and
when `tev` stays above some 120000 (20 ms x6) the film goes down to 30: only `V4L2_CID_VBLANK` changes, the stream goes on, the file has true time stamps.
Going down is quick (1 s), up slow (5 s), so that the rate does not hunt.

## Steps in the code

Step 1, fast rows at 30. Small, and only to be done if the noise of a dark film does not grow: in a calm hand the straight line already leaves no more
than .15 px, and .05 px less will not be seen; the gain is in pans, on foot and wherever the measured movement is wrong (the whole bend is then left, half as much):

1. `Model`: `vw, vh` 2104x1480, `sw, sh` 2048x1480, and the old numbers to fall back to: the driver without the mode answers 2104x1560. `fmt_set`
   compares the width only, so today that is noticed when the stream does not start (tried on the phone); it has to compare the height, and
   `ppp_setup` to try the fast one, then the old one.
2. `ppp_expose`: the least pause for 30 a second, 1e6 / 30 / line - rows (as `PPP_RATE` does).
3. Lens table of the ISP: it spans the frame, and now 40 rows are missing at the top and the bottom. Interpolate the 17 rows of `lens_table` at
   (40 + y x 1480) / 1560; the same shift where `measure` divides by the table.
4. The stabiliser's room stays: 91 px sideways and 146 up and down, the limit being the width (`room()`). In 2000x1128 it would be 44 up and down.

Step 2, 50 a second. What counts in frames must count in time (`rate` instead of 30):

| where | now | at 50 |
|---|---|---|
| `rho` | of 1/30 s | of the frame's own time: done for `PPP_RATE`; when the rate changes on the go, from the stamps |
| `AHEAD` 12, `NB` 22 | .4 s | 20 frames and 32 buffers, all that V4L2 gives by default; 4.5 MB each, 45 MB more |
| `steady_smooth` 6 / 11, `follow` .07 / .035 | frames | x 1.67, and / 1.67; `HIST` 128 |
| `glide` -18 ... 12, 5.5 | frames | x 1.67 |
| `measure` every 2nd and 12th frame, `focus` waits 2 and 3 | frames | measure every 4th; focus waits stay, they are the sensor's delay, so it gets faster |
| `c->speed` | px / 33 | px / frame time |
| upper limit of exposure 30000 | us | 1e6 / rate |
| encoder: `timeperframe`, `GOP_SIZE`, caps, duration, level 4.0 | 30 | rate, level 4.2, 25 Mbit/s |
| `KEEP` .75 | the past 4 frames | the same: a frame has less light, and the past is nearer |
| viewfinder while filming | every frame | every other one, if the GPU is short of time |

Step 3, only then: every other frame short, for burnt out lights (EDR, `plan-2026-12.md`). At 60 in, 30 out the encoder has half its time free. The driver
writes exposure and gain one after another, not as a group (0x0104), so a pair may fall into two frames; to be solved in the driver first.

## Trying it

`PPP_RATE=30`, `50` or `60` in the environment starts the rear film mode with the fast mode at this rate; without it nothing changes. It covers sensor, pause and
row correction only, not step 2, so it is good for the picture, the rate and the budget, not for judging calmness. In this order:

1. New module, no `PPP_RATE`: photo and film as before, the same frame rate, nothing new in `dmesg`.
2. `PPP_RATE=30`: colours as usual, no stripes, no torn rows, `dmesg` without errors of rkisp1. A pole at the edge of the picture while turning the phone fast: it leans half as much.
3. The same dark scene with and without `PPP_RATE=30`: noise.
4. `PPP_RATE=50`, 10 s of film: "film: ... ms per frame" and lost frames; then 60.

If the picture is broken in 2: first the receiver's setting (`driver/README.md`, 508800000). Then `2000x1128` in the driver is Samsung's very window (change the four numbers in `ppp_camera_new`, canvas 1984x1128); if that is
broken as well, the difference is in registers 0x7421, 0x9104 and 0x7bcd, which Samsung sets to 0x5c, 0x04 and 1, and in its separate clock for the link (0x0310 = 1).
