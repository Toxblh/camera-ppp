/* Copies the factory calibration out of the camera modules (root). The rear one keeps it in a memory chip next to the sensor, the front one inside the sensor.
   otp rear FILE: only reads, never sends the chip an address, so nothing can be written by mistake. otp front FILE: loads the memory into the sensor's buffer as Rockchip's driver does.
   The sensor must have power: echo on > /sys/bus/i2c/devices/1-001a/power/control (1-0036 for the front), auto afterwards. */
#include <fcntl.h>
#include <linux/i2c-dev.h>
#include <linux/i2c.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
static int f;
static int rd(int at, unsigned char *q, int n) { struct i2c_msg m = { at, I2C_M_RD, n, q }; struct i2c_rdwr_ioctl_data d = { &m, 1 }; return ioctl(f, I2C_RDWR, &d) < 0 ? -1 : 0; }
static int reg(int r) { unsigned char w[2] = { r >> 8, r }, q = 0; struct i2c_msg m[2] = { { 0x36, 0, 2, w }, { 0x36, I2C_M_RD, 1, &q } }; struct i2c_rdwr_ioctl_data d = { m, 2 }; return ioctl(f, I2C_RDWR, &d) < 0 ? -1 : q; }
static int set(int r, int v) { unsigned char w[3] = { r >> 8, r, v }; struct i2c_msg m = { 0x36, 0, 3, w }; struct i2c_rdwr_ioctl_data d = { &m, 1 }; return ioctl(f, I2C_RDWR, &d) < 0 ? -1 : 0; }
int main(int c, char **v)
{
	if (c < 3 || (f = open("/dev/i2c-1", O_RDWR)) < 0) { perror("i2c-1"); return 1; }
	static unsigned char b[32768]; int n = 0;
	if (!strcmp(v[1], "rear")) {
		for (int a = 0x50; a < 0x58; a++) printf("%02x %s\n", a, rd(a, b, 1) ? "-" : "answers");
		for (; n < (int)sizeof b; n += 64) if (rd(0x50, b + n, 64)) { perror("read"); break; }
	} else {
		printf("id %02x%02x%02x revision %02x\n", reg(0x300a), reg(0x300b), reg(0x300c), reg(0x302a));
		int stream = reg(0x100), lens = reg(0x5002); if (stream < 0 || lens < 0) { perror("sensor"); return 1; }
		set(0x100, 1); set(0x5002, lens & ~8); set(0x3d84, 0xc0); set(0x3d88, 0x70); set(0x3d89, 0x10); set(0x3d8a, 0x72); set(0x3d8b, 0x0a); set(0x3d81, 1); usleep(20000);
		for (int r = 0x7010; r <= 0x720a; r++) b[n++] = reg(r);
		set(0x5002, lens); set(0x100, stream);
	}
	FILE *o = fopen(v[2], "wb"); if (!o) return 1; fwrite(b, 1, n, o); fclose(o); printf("%d bytes\n", n); return 0;
}
