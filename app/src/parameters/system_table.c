#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include <kfsw/services/parameter.h>

#include "tables.h"

#if CONFIG_KFSW_HEALTH
/* Leave at least half the health deadline for a late cycle. */
#define KFSW_APP_REPORT_MS_MAX (CONFIG_KFSW_APP_HEALTH_DEADLINE_MS / 2U)
#else
#define KFSW_APP_REPORT_MS_MAX UINT16_MAX
#endif

/* Read once at start-up, before any service runs. Takes effect at the next boot. */
static uint16_t system_boot_delay_ms;
static uint16_t system_app_report_ms;

/* The health loop must be able to report even when the parameter lock is held
 * or the registry failed to initialize.
 */
static atomic_t live_report_ms = ATOMIC_INIT(KFSW_APP_REPORT_MS_DEFAULT);

static void publish_report_ms(const union kfsw_param_scalar *value)
{
	atomic_set(&live_report_ms, value->u16);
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
		.flags = KFSW_PARAM_FLAG_CONFIGURATION | KFSW_PARAM_FLAG_PERSISTENT |
			 KFSW_PARAM_FLAG_LIVE,
		.name = "app_report_ms",
		.unit = "ms",
		.description = "How often the application thread reports it is running",
		.value = &system_app_report_ms,
		.default_value = {.u16 = KFSW_APP_REPORT_MS_DEFAULT},
		.validate = validate_app_report_ms,
		.changed = publish_report_ms,
	},
};

KFSW_PARAM_TABLE_FITS_THE_LINK(system_param_definitions);

const struct kfsw_param_definition_set kfsw_system_param_definitions = {
	.table = KFSW_PARAM_TABLE_SYSTEM,
	.name = KFSW_PARAM_TABLE_SYSTEM_NAME,
	.description = "Boot delay, report period",
	.definitions = system_param_definitions,
	.count = ARRAY_SIZE(system_param_definitions),
};

uint16_t kfsw_system_boot_delay_ms(void)
{
	return system_boot_delay_ms;
}

uint16_t kfsw_system_app_report_ms(void)
{
	return (uint16_t)atomic_get(&live_report_ms);
}
