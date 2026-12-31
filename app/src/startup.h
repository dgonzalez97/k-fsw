#ifndef KFSW_APP_STARTUP_H
#define KFSW_APP_STARTUP_H

#include <stdbool.h>
#include <stdint.h>

/* What start-up carries from one stage to the next. */
struct startup {
	uint32_t failures;
	bool stability_started;
	bool stability_error_reported;
	bool csp_started;
	bool health_watching;
	uint8_t health_handle;
};

#if CONFIG_KFSW_CSP
/** Apply routes and start the router. Sets csp_started only after success. */
void kfsw_app_start_csp(struct startup *startup);

/** Load the allowlist even if the router failed. Start servers only if it runs. */
void kfsw_app_start_remote(struct startup *startup);
#endif

/** Start housekeeping and monitors, then register the app for health checks. */
void kfsw_app_start_monitors(struct startup *startup);

#endif
