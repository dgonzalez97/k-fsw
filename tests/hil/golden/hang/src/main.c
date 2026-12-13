#include <zephyr/init.h>

static int hang_before_drivers(void)
{
	for (;;) {
	}
	return 0;
}

SYS_INIT(hang_before_drivers, PRE_KERNEL_1, 0);

int main(void)
{
	return 0;
}
