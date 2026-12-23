# Front camera driver with a switch for the sensor's pixel filter

The stock `ov8858` driver turns on the sensor's correction of lone pixels. At high gain it rewrites most of the picture:
noise is smeared along the rows, fabric and hair lose their texture, dark areas turn green. The patch (against Linux 6.18.29)
adds the V4L2 control "Pixel Correction", on by default, so other programs see no change. Camera-PPP turns it off for photos
if the control is there, and works without the patch as well.

Built as a module of its own from the kernel's `drivers/media/i2c/ov8858.c`, installed as
`/lib/modules/$(uname -r)/updates/luch/ov8858.ko`, then `depmod -a` and a restart. The stock module stays in place: to go
back, delete that file, `depmod -a`, restart. To be built again for every new kernel.

## Proposal, not tried: hold the black level
The sensor measures its black level again after every change of exposure or gain (register 0x4000 is 0xf1 in the driver) and then keeps it. Each
measurement is off by a different fraction of a step for every colour. Frames without light, which should tell the true level, are a change of exposure, so
they get a level of their own. Camera-PPP averages this over a burst. Holding one level through the burst and the frames without light would remove it.

The driver names two of the bits of 0x4000 only; that bits 5 and 4 are the triggers by gain and by exposure is an assumption. To check it, as root, with
`tools/level 54 16 14 12` running: `ov-reg 4000 c1`. If the level then stays the same from one block of lines to the next, a control like "Pixel Correction" that
clears these bits while a burst is taken is worth adding.

Measured on the phone: with the level held (one exposure throughout) the frames agree within .08 steps; with the exposure changed by one line they jump by
.4 to .6 steps at gain 16, and 19 of 20 changes give a new level. A rear camera streaming at the same time is far worse: the level jumps by 6 steps and the
noise of the rows is five times as strong. No other camera program may be open while the front sensor is measured. The backlight and a busy processor change nothing.

# Rear camera driver with 60 pictures a second (`imx258/`)

**Not yet run on the phone.** It builds without warnings for 6.18.29-pine-alt1. The code that sets the modes was run on a computer
against stubs: for the old modes both drivers write the same registers and values in the same order and report the same controls.

`imx258.c` is the driver of the phone's kernel, ALT's `kernel-image-pine` 6.18.29-alt1, with two modes added (GPL-2.0, headers kept).
Not the one of plain Linux: that one runs the link at 1272 Mbit/s a lane, and the PinePhone Pro patches in ALT's kernel lower it to 1224,
as the phone cannot do more; they also add the reset line and the supply of the I2C bus. A module built from plain 6.18.29 would lose all that.
Checked: the unchanged source (the commit before the modes) builds into the same code and tables, byte for byte, as `imx258.ko` in ALT's package.

| mode | read from the sensor | rows, with the pause | row | frames a second |
|---|---|---|---|---|
| 4208x3120, as before | all | 3120, 3152 | 10.93 us | 29.0 |
| 2104x1560, as before | all, 2x2 | 1560, 1592 | 20.84 us | 30.1 |
| 1048x780, as before | all, 4x4 | 780, 844 | 20.84 us | 56.9 |
| **2104x1480** | all columns, rows 80 to 3039, 2x2 | 1480, 1524 | 10.93 us | 60.0 |
| **2000x1128** | columns 102 to 4101, rows 432 to 2687, 2x2 | 1128, 1524 | 10.93 us | 60.0 |

- What Samsung does (`is-cis-imx258-setA.h`, flop_s5e8825_kernel, commit bcd38a9): binning, scaler and line length (5352) of its 60 a second
  modes are those of the present 2104x1560; only the pixel clock is that of the full size, so a row takes half the time. Samsung's own clocks
  (26 MHz, 520 Mpixel/s, link 1109 Mbit/s, frame of 1616 lines, 60.1 a second) do not fit here: this board gives the sensor 24 MHz, so the new
  modes take the clock setup that the full size already runs with on this phone, and 1524 lines.
- Clocks: 24 MHz / 4 x 204 = 1224 MHz; / (5 x 2) x 4 pixels at once = 489.6 Mpixel/s; 489.6e6 / 5352 / 1524 = 60.03. The link: 1224 Mbit/s
  on 4 lanes, 4.9 Gbit/s; a row of 2104 samples of 10 bits every 10.93 us needs 1.9. The device tree allows 636 MHz (4 lanes), the 24 MHz table's
  first entry, and that is the one used.
- One thing is new for the phone: its receiver is tuned by the pixel rate the driver states. For the full size that is 1272 Mbit/s (step 0x3b of
  the receiver's table), for the new modes the true 1224 (step 0x2b, up to 1249), which has never been in use here. If there are link errors or no picture,
  state 508800000 in `fast_modes` first: the receiver then works as in the full size, only the row time is 3.9 % off.
- 2104x1560 does not fit into 1/60 s at this clock (57.5 a second), hence 80 rows less. 2000x1128 is Samsung's window, a fallback: it saves the ISP
  a quarter of the pixels but leaves the stabiliser hardly any room up and down. Samsung's 2000x1500 has nothing over 2104x1480.
- In the present full size mode the driver states 508.8 Mpixel/s while the sensor runs at 489.6: every row and every exposure is 3.9 % longer than
  programs think ("10 ms" is 10.4; measured: 34455 us a frame, 10.931 us a row, the driver says 10.519). Left as it is here. The new modes state the true rate.
- The new modes are not in the list of sizes: only a program that asks for exactly this size gets them, others see what they saw before.
- Slower than 60: longer pause (`V4L2_CID_VBLANK`), 1568 for 30 a second. The rows are still read twice as fast.

Build, on the phone, without root: `driver/imx258/build.sh` (fetches two files that ALT's `kernel-headers` lack from kernel.org).

Try for one session, with no camera program open. wireplumber keeps the camera nodes open, so it has to stop for a moment, and sound with it:

    systemctl --user stop wireplumber
    sudo sh -c 'rmmod rockchip_isp1 && rmmod imx258 && insmod driver/imx258/imx258.ko; modprobe rockchip_isp1; dmesg | tail'
    systemctl --user start wireplumber

Back: the same with `modprobe imx258` in place of `insmod ...`, or just restart. If `rmmod` says "in use", something still holds a camera node;
nothing has changed then. To keep it: copy to `/lib/modules/$(uname -r)/updates/luch/`, `depmod -a`, restart; delete and `depmod -a` to go back. To be built
again for every new kernel, from the driver of that kernel.
