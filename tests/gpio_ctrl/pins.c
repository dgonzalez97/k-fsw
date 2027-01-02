/* native_sim fixture. Only the emulator can be driven by this command. */
#include <zephyr/kernel.h>
#include <zephyr/drivers/gpio/gpio_emul.h>
#include <zephyr/shell/shell.h>
#include <string.h>

#if !defined(CONFIG_BOARD_NATIVE_SIM) || !defined(CONFIG_GPIO_EMUL)
#error Only native_sim with emulated GPIO is allowed
#endif

static const struct gpio_dt_spec button = GPIO_DT_SPEC_GET(DT_NODELABEL(button), gpios);
static const struct gpio_dt_spec green = GPIO_DT_SPEC_GET(DT_NODELABEL(green), gpios);
static const struct gpio_dt_spec blue = GPIO_DT_SPEC_GET(DT_NODELABEL(blue), gpios);
static const struct gpio_dt_spec red = GPIO_DT_SPEC_GET(DT_NODELABEL(red), gpios);

static int sim_pins(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	if (!strcmp(argv[1], "raw")) {
		shell_print(sh, "raw GBR %d %d %d", gpio_emul_output_get_dt(&green),
			    gpio_emul_output_get_dt(&blue), gpio_emul_output_get_dt(&red));
		return 0;
	}
	if (!strcmp(argv[1], "bounce")) {
		int rc = gpio_emul_input_set(button.port, button.pin, 0);
		if (rc != 0) {
			return rc;
		}
		k_msleep(5);
		rc = gpio_emul_input_set(button.port, button.pin, 1);
		if (rc != 0) {
			return rc;
		}
		k_msleep(5);
	} else if (strcmp(argv[1], "up") && strcmp(argv[1], "down") && strcmp(argv[1], "hold")) {
		return -EINVAL;
	}
	if (strcmp(argv[1], "hold")) {
		int rc = gpio_emul_input_set(button.port, button.pin, !strcmp(argv[1], "up"));
		if (rc != 0) {
			return rc;
		}
	}
	k_msleep(CONFIG_KFSW_GPIO_CTRL_DEBOUNCE_MS + 20);
	shell_print(sh, "injected %s", argv[1]);
	return 0;
}
SHELL_CMD_ARG_REGISTER(sim_pins, NULL, "native_sim test fixture", sim_pins, 2, 0);
