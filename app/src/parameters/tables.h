#ifndef KFSW_APP_PARAMETERS_TABLES_H
#define KFSW_APP_PARAMETERS_TABLES_H

#include <stdint.h>

#if CONFIG_KFSW_HEALTH
#define KFSW_APP_REPORT_MS_DEFAULT (CONFIG_KFSW_APP_HEALTH_DEADLINE_MS / 4U)
#else
#define KFSW_APP_REPORT_MS_DEFAULT 1000U
#endif

#if CONFIG_KFSW_PARAM
#include <kfsw/services/parameter.h>

/**
 * @file
 * Core parameter tables, IDs 1 to 24. They are in the application because the
 * platform and comms layers can't depend on the parameter service.
 */

/** Table 1: identity and the composition switches that decide reachability. */
#define KFSW_PARAM_TABLE_BOARD 1U
#define KFSW_PARAM_TABLE_BOARD_NAME "board"

/** Table 2: mission configuration the application itself applies. */
#define KFSW_PARAM_TABLE_SYSTEM 2U
#define KFSW_PARAM_TABLE_SYSTEM_NAME "system"

/** Table 3: sampled read-only housekeeping. */
#define KFSW_PARAM_TABLE_TELEMETRY 3U
#define KFSW_PARAM_TABLE_TELEMETRY_NAME "telemetry"

/**
 * Apply the stored route_table after kfsw_csp_init() and before the router starts.
 * With a boot store a changed table gets one start and then needs
 * kfsw_csp_parameters_keep_routes(); without it the next start goes back to the
 * kept table. Golden only adopts the kept table when its recovery paths survive.
 * Rejected routes leave the kept or the compiled table in effect. Returns 0 when
 * usable routes are in effect.
 */
int kfsw_csp_parameters_apply_routes(void);

/** Call when no route entry was restored, even if other parameters were loaded. */
void kfsw_csp_parameters_without_snapshot(void);

/**
 * Confirm the table on trial, for later starts and for Golden.
 * -ENOENT when none is on trial, another error when the boot store failed.
 */
int kfsw_csp_parameters_keep_routes(void);

/** Table 4: CSP router and interface totals. */
#define KFSW_PARAM_TABLE_CSP 4U
#define KFSW_PARAM_TABLE_CSP_NAME "csp"

/** Table 5: filesystem capacity and state. */
#define KFSW_PARAM_TABLE_STORAGE 5U
#define KFSW_PARAM_TABLE_STORAGE_NAME "storage"

/** Table 6: watchdog configuration and feeding. */
#define KFSW_PARAM_TABLE_WATCHDOG 6U
#define KFSW_PARAM_TABLE_WATCHDOG_NAME "watchdog"

extern const struct kfsw_param_definition_set kfsw_board_param_definitions;
extern const struct kfsw_param_definition_set kfsw_system_param_definitions;
extern const struct kfsw_param_definition_set kfsw_telemetry_param_definitions;
#if CONFIG_KFSW_CSP
extern const struct kfsw_param_definition_set kfsw_csp_param_definitions;
#endif
#if CONFIG_KFSW_STORAGE
extern const struct kfsw_param_definition_set kfsw_storage_param_definitions;
#endif
#if CONFIG_KFSW_WATCHDOG
extern const struct kfsw_param_definition_set kfsw_watchdog_param_definitions;
#endif

/** Boot delay in milliseconds read from table 2, applied before services start. */
uint16_t kfsw_system_boot_delay_ms(void);

/** Current health reporting period, available without taking the parameter lock. */
uint16_t kfsw_system_app_report_ms(void);
#else
static inline uint16_t kfsw_system_app_report_ms(void)
{
	return KFSW_APP_REPORT_MS_DEFAULT;
}
#endif

#endif
