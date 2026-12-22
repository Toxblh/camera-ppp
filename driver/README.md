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
