#include <string.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/sys/util.h>

#include <kfsw/services/parameter.h>

#include "tables.h"

#if CONFIG_KFSW_HEALTH
#define KFSW_APP_REPORT_MS_DEFAULT (CONFIG_KFSW_APP_HEALTH_DEADLINE_MS / 4U)
/* The report period must be below half the health deadline, or one late cycle
 * would look like a stopped thread and reset the board.
 */
#define KFSW_APP_REPORT_MS_MAX (CONFIG_KFSW_APP_HEALTH_DEADLINE_MS / 2U)
#else
#define KFSW_APP_REPORT_MS_DEFAULT 1000U
#define KFSW_APP_REPORT_MS_MAX UINT16_MAX
#endif

/* Read once at start-up, before any service runs. Takes effect at the next boot. */
static uint16_t system_boot_delay_ms;
static uint16_t system_app_report_ms = KFSW_APP_REPORT_MS_DEFAULT;

static char system_reboot_pin[KFSW_SYSTEM_REBOOT_PIN_SIZE];
static void sample_pin_state(void *value)
{
	strcpy(value, strcmp(CONFIG_KFSW_NODE_PIN, "0000") == 0 ? "default" : "set");
}

static int validate_app_report_ms(const union kfsw_param_scalar *value)
{
	if (value->u16 == 0U) {
		return -ERANGE;
	}
#if KFSW_APP_REPORT_MS_MAX < UINT16_MAX
	if (value->u16 > KFSW_APP_REPORT_MS_MAX) {
		return -ERANGE;
	}
#endif
	return 0;
}

static const struct kfsw_param_definition system_param_definitions[] = {
	{
		.offset = 0x10U,
		.type = KFSW_PARAM_STRING,
		.capacity = KFSW_SYSTEM_REBOOT_PIN_SIZE,
		.flags = KFSW_PARAM_FLAG_READ_ONLY,
		.name = "reboot_pin",
		.description = "Build PIN state: default or set",
		.value = system_reboot_pin,
		.sample = sample_pin_state,
	},
	{
		.offset = 0x00U,
		.type = KFSW_PARAM_U16,
		.flags = KFSW_PARAM_FLAG_CONFIGURATION | KFSW_PARAM_FLAG_PERSISTENT,
		.name = "boot_delay_ms",
		.unit = "ms",
		.description = "Delay before services start on the next boot",
		.value = &system_boot_delay_ms,
		.default_value = {.u16 = 0U},
	},
	{
		.offset = 0x02U,
		.type = KFSW_PARAM_U16,
		/* Live without a callback: the application reads it every cycle. */
		.flags = KFSW_PARAM_FLAG_CONFIGURATION | KFSW_PARAM_FLAG_PERSISTENT |
			 KFSW_PARAM_FLAG_LIVE,
		.name = "app_report_ms",
		.unit = "ms",
		.description = "How often the application thread reports it is running",
		.value = &system_app_report_ms,
		.default_value = {.u16 = KFSW_APP_REPORT_MS_DEFAULT},
		.validate = validate_app_report_ms,
	},
};

KFSW_PARAM_TABLE_FITS_THE_LINK(system_param_definitions);

const struct kfsw_param_definition_set kfsw_system_param_definitions = {
	.table = KFSW_PARAM_TABLE_SYSTEM,
	.name = KFSW_PARAM_TABLE_SYSTEM_NAME,
	.description = "Boot delay, report period, reboot pin",
	.definitions = system_param_definitions,
	.count = ARRAY_SIZE(system_param_definitions),
};

uint16_t kfsw_system_boot_delay_ms(void)
{
	return system_boot_delay_ms;
}

uint16_t kfsw_system_app_report_ms(void)
{
	return system_app_report_ms;
}
