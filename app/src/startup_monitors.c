#include <errno.h>

#include <zephyr/sys/util.h>

#if CONFIG_KFSW_GNDWDT
#include <kfsw/services/gndwdt.h>
#endif
#if CONFIG_KFSW_HEALTH
#include <kfsw/services/health.h>
#endif
#if CONFIG_KFSW_HK
#include <kfsw/services/hk.h>
#endif
#if CONFIG_KFSW_LIMITS
#include <kfsw/services/limits.h>
#endif
#define KFSW_LOG_MODULE KFSW_LOG_MODULE_APP
#include <kfsw/services/log.h>
#if CONFIG_KFSW_RESMON
#include <kfsw/services/resmon.h>
#endif
#if CONFIG_KFSW_SCRUB
#include <kfsw/services/scrub.h>
#endif

#if CONFIG_KFSW_CSP_LIVENESS
#include "csp_liveness.h"
#endif
#include "startup.h"

#if CONFIG_KFSW_HK
static void start_housekeeping(struct startup *startup)
{
	/* After the parameter tables and CSP, since definitions name both. */
	int result = kfsw_hk_init();

	if (result != 0) {
		startup->failures++;
		kfsw_log_error("Failed to initialize housekeeping: %d", result);
		return;
	}

	struct kfsw_hk_stats hk_status;

	(void)kfsw_hk_get_stats(&hk_status);
	if (hk_status.last_load_error == -EAGAIN) {
		/* Startup must not depend on another node; the HK thread asks it. */
		kfsw_log_info("HK: saved reports wait for another node");
	} else if (hk_status.last_load_error == -ESTALE) {
		/* A new image may drop a parameter. That must not keep it unconfirmed. */
		kfsw_log_warning("HK: a saved report names a missing parameter");
	} else if (hk_status.last_load_error != 0) {
		startup->failures++;
		kfsw_log_error("HK restore failed (%d); using defaults", hk_status.last_load_error);
	}
	result = kfsw_hk_start();
	if (result != 0) {
		startup->failures++;
		kfsw_log_error("Failed to start housekeeping: %d", result);
	}
#if CONFIG_KFSW_HK_CSP
	if (startup->csp_started) {
		result = kfsw_hk_server_start();
		if (result != 0) {
			startup->failures++;
			kfsw_log_error("Failed to start the housekeeping server: %d", result);
		}
	}
#endif
}
#endif

#if CONFIG_KFSW_HEALTH
static void register_health(struct startup *startup)
{
	int result = kfsw_health_register("app", CONFIG_KFSW_APP_HEALTH_DEADLINE_MS,
					  &startup->health_handle);

	if (result != 0) {
		startup->failures++;
		kfsw_log_error("Failed to register the application for health: %d", result);
	} else {
		startup->health_watching = true;
	}

#if CONFIG_KFSW_CSP_LIVENESS
	result = kfsw_csp_liveness_start();
	if (result != 0) {
		startup->failures++;
		kfsw_log_error("Failed to watch the CSP router for health: %d", result);
	}
#endif
}
#endif

void kfsw_app_start_monitors(struct startup *startup)
{
#if CONFIG_KFSW_RESMON || CONFIG_KFSW_SCRUB || CONFIG_KFSW_LIMITS || CONFIG_KFSW_GNDWDT
	int result;
#endif

	ARG_UNUSED(startup);
#if CONFIG_KFSW_HK
	start_housekeeping(startup);
#endif

#if CONFIG_KFSW_RESMON
	/* After the services have started, so their threads are in the first sweep. */
	result = kfsw_resmon_start();
	if (result != 0) {
		startup->failures++;
		kfsw_log_error("Failed to start the resource monitor: %d", result);
	}
#endif

#if CONFIG_KFSW_SCRUB
	/* After the persisted references are restored, or the first sweep would
	 * read every region as unlearned.
	 */
	result = kfsw_scrub_start();
	if (result != 0) {
		startup->failures++;
		kfsw_log_error("Failed to start the image scrub: %d", result);
	}
#endif

#if CONFIG_KFSW_LIMITS
	/* After the persisted switches are restored and the command registry is
	 * frozen, since a rule is checked against both when it is loaded.
	 */
	result = kfsw_limits_init();
	if (result != 0) {
		startup->failures++;
		kfsw_log_error("Failed to load the limits: %d", result);
	}
#endif

#if CONFIG_KFSW_GNDWDT
	result = kfsw_gndwdt_start();
	if (result != 0) {
		startup->failures++;
		kfsw_log_error("Failed to start the ground watchdog: %d", result);
	}
#endif

#if CONFIG_KFSW_HEALTH
	register_health(startup);
#endif
}
