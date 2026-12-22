# Front camera driver with a switch for the sensor's pixel filter

The stock `ov8858` driver turns on the sensor's correction of lone pixels. At high gain it rewrites most of the picture:
noise is smeared along the rows, fabric and hair lose their texture, dark areas turn green. The patch (against Linux 6.18.29)
adds the V4L2 control "Pixel Correction", on by default, so other programs see no change. Camera-PPP turns it off for photos
if the control is there, and works without the patch as well.

Built as a module of its own from the kernel's `drivers/media/i2c/ov8858.c`, installed as
`/lib/modules/$(uname -r)/updates/luch/ov8858.ko`, then `depmod -a` and a restart. The stock module stays in place: to go
back, delete that file, `depmod -a`, restart. To be built again for every new kernel.
