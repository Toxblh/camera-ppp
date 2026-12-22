/* Reads or writes a register of the front sensor while it runs (root): ov-reg REG [VALUE], hex. The sensor forgets it when the camera is closed. */
#include <fcntl.h>
#include <linux/i2c-dev.h>
#include <linux/i2c.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
int main(int c, char **v)
{
	if (c < 2) return 1; int f = open("/dev/i2c-1", O_RDWR), r = strtol(v[1], 0, 16); unsigned char w[3] = { r >> 8, r, c > 2 ? strtol(v[2], 0, 16) : 0 }, q = 0; if (f < 0) { perror("i2c"); return 1; }
	struct i2c_msg a = { 0x36, 0, 3, w }, b[2] = { { 0x36, 0, 2, w }, { 0x36, I2C_M_RD, 1, &q } }; struct i2c_rdwr_ioctl_data d = { &a, 1 }, e = { b, 2 };
	if (c > 2 && ioctl(f, I2C_RDWR, &d) < 0) { perror("write"); return 1; } if (ioctl(f, I2C_RDWR, &e) < 0) { perror("read"); return 1; } printf("%04x = %02x\n", r, q); return 0;
}
