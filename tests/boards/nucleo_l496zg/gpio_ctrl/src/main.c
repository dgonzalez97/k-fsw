#include <errno.h>

#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/shell/shell_dummy.h>

#include <kfsw/modules/button_test.h>
#include <kfsw/modules/gpio_ctrl.h>
#include <kfsw/services/parameter.h>

static const struct gpio_dt_spec leds[] = {
	GPIO_DT_SPEC_GET(DT_NODELABEL(green_led_1), gpios),
	GPIO_DT_SPEC_GET(DT_NODELABEL(blue_led_2), gpios),
	GPIO_DT_SPEC_GET(DT_NODELABEL(red_led_3), gpios),
};
static const char *const params[] = {"gpio_green", "gpio_blue", "gpio_red"};
static const struct gpio_dt_spec button = GPIO_DT_SPEC_GET(DT_NODELABEL(user_button), gpios);

/* Read the MCU input register independently of the driver's output cache. */
static int check_levels(unsigned int mask)
{
	for (size_t i = 0; i < ARRAY_SIZE(leds); i++) {
		struct kfsw_param_value value;
		int expected = (mask & BIT(i)) != 0;
		int raw = gpio_pin_get_raw(leds[i].port, leds[i].pin);

		printk("%s raw %d expected %d\n", params[i], raw, expected);
		if (raw != expected || kfsw_param_get(params[i], &value) != 0 ||
		    value.scalar.u8 != expected) {
			return -EIO;
		}
	}
	return 0;
}

static int exercise(void)
{
	const struct shell *sh = shell_backend_dummy_get_ptr();
	const char *const commands[] = {"gpio green on", "gpio blue on", "gpio red on"};
	struct kfsw_param_value level = {.type = KFSW_PARAM_U8, .size = 1};
	struct kfsw_param_value sample;

	if (check_levels(0) != 0 || shell_execute_cmd(sh, "gpio list") != 0 ||
	    shell_execute_cmd(sh, "gpio button on") != -EACCES ||
	    shell_execute_cmd(sh, "gpio missing on") != -ENOENT ||
	    kfsw_param_set("gpio_button", &level) != -EACCES ||
	    kfsw_param_get("gpio_button", &sample) != 0 ||
	    gpio_pin_get_dt(&button) != sample.scalar.u8) {
		return -EIO;
	}
	printk("USER input %u, input and unknown writes refused\n", sample.scalar.u8);
	for (size_t i = 0; i < ARRAY_SIZE(leds); i++) {
		if (shell_execute_cmd(sh, commands[i]) != 0) {
			return -EIO;
		}
		k_msleep(250);
		level.scalar.u8 = 2;
		if (kfsw_param_set(params[i], &level) != -ERANGE || check_levels(BIT(i)) != 0) {
			return -EIO;
		}
		level.scalar.u8 = 0;
		if (kfsw_param_set(params[i], &level) != 0 || check_levels(0) != 0) {
			return -EIO;
		}
	}
	return 0;
}

int main(void)
{
	const struct kfsw_param_definition_set *const tables[] = {
		&kfsw_button_test_param_definitions,
		&kfsw_gpio_ctrl_param_definitions,
	};
	int result = kfsw_param_init(tables, ARRAY_SIZE(tables));

	if (result == 0) {
		result = kfsw_gpio_ctrl_init();
	}
	if (result == 0) {
		k_msleep(100);
		result = exercise();
		for (size_t i = 0; i < ARRAY_SIZE(leds); i++) {
			(void)kfsw_button_test_set_led((enum kfsw_button_test_led)i, false);
		}
	}
	printk("GPIO HIL %s (%d)\n", result == 0 ? "PASS" : "FAIL", result);
	return result;
}
