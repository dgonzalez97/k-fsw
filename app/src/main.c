#include <errno.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/reboot.h>
#include <zephyr/sys/util.h>

#if CONFIG_KFSW_CSP
#include <kfsw/comms/can.h>
#include <kfsw/comms/csp.h>
#endif
#if CONFIG_KFSW_CSP_KISS_UART
#include <kfsw/comms/uart.h>
#endif
#if CONFIG_KFSW_STORAGE
#include <kfsw/platform/storage.h>
#endif
#if CONFIG_KFSW_WATCHDOG
#include <kfsw/platform/watchdog.h>
#endif
#if CONFIG_KFSW_RADIO_UHF
#include <kfsw/modules/radio_uhf.h>
#endif
#if CONFIG_KFSW_BUTTON_TEST
#include <kfsw/modules/button_test.h>
#endif
#if CONFIG_KFSW_TEMP_EXAMPLE
#include <kfsw/modules/temperature_sensor_example.h>
#endif
#if CONFIG_KFSW_FBO
#include <kfsw/services/fbo.h>
#endif
#if CONFIG_KFSW_LASTWORDS
#include <kfsw/platform/lastwords.h>
#endif
#if CONFIG_KFSW_JOURNAL
#include <kfsw/services/journal.h>
#endif
#if CONFIG_KFSW_TABLE
#include <kfsw/services/table.h>
#endif
#include <kfsw/services/authority.h>
#include <kfsw/services/boot.h>
#include <kfsw/services/boot_budget.h>
#if CONFIG_KFSW_COMMAND
#include <kfsw/services/command.h>

#include "commands/command_definitions.h"
#endif
#if CONFIG_KFSW_CSP_LIVENESS
#include "csp_liveness.h"
#endif
#if CONFIG_KFSW_EVENT
#include <kfsw/services/event.h>
#endif
#if CONFIG_KFSW_GNDWDT
#include <kfsw/services/gndwdt.h>
#endif
#if CONFIG_KFSW_REMEXEC
#include <kfsw/services/remexec.h>

#include "remexec/remexec_allowlist.h"
#endif
#if CONFIG_KFSW_RESMON
#include <kfsw/services/resmon.h>
#endif
#if CONFIG_KFSW_SCRUB
#include <kfsw/services/scrub.h>
#endif
#if CONFIG_KFSW_LIMITS
#include <kfsw/services/limits.h>
#endif
#if CONFIG_KFSW_HK
#include <kfsw/services/hk.h>
#endif
#if CONFIG_KFSW_FTP
#include <kfsw/services/ftp.h>
#endif
#if CONFIG_KFSW_FWU
#include <kfsw/services/fwu.h>
#endif
#if CONFIG_KFSW_FWU_LITE_CSP
#include <kfsw/services/fwu_lite.h>
#endif
#if CONFIG_KFSW_HEALTH
#include <kfsw/services/health.h>
#endif
#define KFSW_LOG_MODULE KFSW_LOG_MODULE_APP
#include <kfsw/services/golden.h>
#include <kfsw/services/log.h>
#if CONFIG_KFSW_LOG_REMOTE
#include <kfsw/services/log_remote.h>
#endif
#if CONFIG_KFSW_PARAM
#include <kfsw/services/parameter.h>
#if CONFIG_KFSW_PARAM_TEST_DEFINITIONS
#include <kfsw/testing/parameter_definitions.h>
#endif

#include "parameters/tables.h"
#endif

#if CONFIG_KFSW_CSP && CONFIG_BOARD_NATIVE_SIM
#include "clock_host.h"
#endif

/* The prompt and echo only need the shell, not the parameter service. */
#if CONFIG_KFSW_DEBUG_SHELL
#include "shell/shell_prompt.h"
#if CONFIG_KFSW_COMMAND
#include "shell/shell_echo.h"
#endif
#endif

/* What start-up carries from one stage to the next. */
struct startup {
	uint32_t failures;
	bool stability_started;
	bool stability_error_reported;
	bool csp_started;
	bool health_watching;
	uint8_t health_handle;
};

#if CONFIG_KFSW_APP_STARTUP_SUPERVISION
/* Startup stage IDs; they only move forward, and a disabled stage is skipped. */
enum startup_stage {
	STAGE_IDENTITY = 1,
	STAGE_STORAGE,
	STAGE_BOOT,
	STAGE_TMP,
	STAGE_PARAM_INIT,
	STAGE_PARAM_RESTORE,
	STAGE_BOOT_DELAY,
	STAGE_SETUP,
	STAGE_CSP,
	STAGE_REMOTE,
	STAGE_MONITORS,
	STAGE_READY,
};

/* End the current stage and time the next one against its budget. */
static void startup_stage(uint8_t id, const char *name, uint32_t budget_ms, uint32_t *failures)
{
	int result = kfsw_health_startup_next(id, name, budget_ms);

	if (result != 0) {
		(*failures)++;
		kfsw_log_error("Startup stage %s: %d", name, result);
	}
}
#define STARTUP_STAGE(startup, id, name, budget)                                                   \
	startup_stage((id), (name), (budget), &(startup)->failures)
#else
#define STARTUP_STAGE(startup, id, name, budget)
#endif

static void start_watchdog(struct startup *startup)
{
	ARG_UNUSED(startup);
#if CONFIG_KFSW_WATCHDOG
	/* Armed before the flash and filesystem work, where a fault would
	 * otherwise stop the node for good: neither the boot budget nor the
	 * ground watchdog can act on a core that has halted. The IWDG cannot be
	 * retimed or stopped once started, so it is armed once, here, and the
	 * keep-alive runs on the system workqueue above this thread and feeds
	 * through a slow start-up on its own. */
	int result = kfsw_platform_watchdog_init();

	if (result == -ENODEV) {
		kfsw_log_info("No watchdog device bound; running unguarded");
	} else if (result != 0) {
		startup->failures++;
		kfsw_log_error("Failed to initialize the watchdog: %d", result);
	} else if (IS_ENABLED(CONFIG_KFSW_WATCHDOG_AUTO_START)) {
		result = kfsw_platform_watchdog_start();
		if (result != 0) {
			startup->failures++;
			kfsw_log_error("Failed to start the watchdog: %d", result);
		} else {
			kfsw_log_info("Watchdog armed with a %d ms timeout",
				      CONFIG_KFSW_WATCHDOG_TIMEOUT_MS);
		}
	}
#endif
}

static void begin_supervision(struct startup *startup)
{
	ARG_UNUSED(startup);
#if CONFIG_KFSW_APP_STARTUP_SUPERVISION
	/* Supervision starts right after arming, before the flash and filesystem
	 * work: health takes the watchdog over from the keep-alive and times
	 * every stage from here. A missing watchdog or a failed takeover latches
	 * a startup failure; no stage after it can clear that. */
	int result = kfsw_health_startup_begin(STAGE_IDENTITY, "identity",
					       CONFIG_KFSW_APP_STAGE_IDENTITY_MS);

	if (result != 0) {
		startup->failures++;
		kfsw_log_error("Startup supervision unavailable: %d", result);
	}
#endif
}

static void stage_identity(struct startup *startup)
{
	ARG_UNUSED(startup);
#if CONFIG_KFSW_RADIO_UHF
	struct kfsw_radio_uhf_info radio_info;
	int result = kfsw_radio_uhf_get_info(&radio_info);

	if (result != 0) {
		startup->failures++;
		kfsw_log_error("Failed to read UHF radio composition: %d", result);
	} else {
		kfsw_log_info("UHF radio selected: %s; expected serial %u baud",
			      radio_info.implementation, radio_info.expected_serial_baud);
	}
#endif
}

static void stage_storage(struct startup *startup)
{
	ARG_UNUSED(startup);
#if CONFIG_KFSW_STORAGE
	int result = kfsw_storage_init();

	if (result == 0) {
		result = kfsw_storage_mount();
	}
	if (result != 0) {
		startup->failures++;
		kfsw_log_error("Failed to mount storage: %d", result);
	} else {
		kfsw_log_info("Storage mounted at %s", KFSW_STORAGE_MOUNT_POINT);
	}
#endif
}

static void stage_boot(struct startup *startup)
{
	ARG_UNUSED(startup);
#if CONFIG_BOOTLOADER_MCUBOOT && CONFIG_MCUBOOT_IMG_MANAGER && !CONFIG_KFSW_GOLDEN_IMAGE
	int result = kfsw_boot_diagnostics_start();

	if (result != 0) {
		startup->failures++;
		kfsw_log_error("Boot trial diagnostics unavailable: %d", result);
	}
#endif
}

static void stage_tmp(struct startup *startup)
{
	ARG_UNUSED(startup);
#if CONFIG_KFSW_STORAGE_TMP
	int result = kfsw_storage_tmp_mount();

	if (result != 0) {
		startup->failures++;
		kfsw_log_error("Failed to mount %s: %d", KFSW_STORAGE_TMP_MOUNT_POINT, result);
	}
#endif
}

#if CONFIG_KFSW_PARAM
/* Core tables first, then services, then modules, in band order. */
static const struct kfsw_param_definition_set *const parameter_sets[] = {
	&kfsw_board_param_definitions,        &kfsw_system_param_definitions,
	&kfsw_telemetry_param_definitions,
#if CONFIG_KFSW_CSP
	&kfsw_csp_param_definitions,
#endif
#if CONFIG_KFSW_STORAGE
	&kfsw_storage_param_definitions,
#endif
#if CONFIG_KFSW_WATCHDOG
	&kfsw_watchdog_param_definitions,
#endif
#if CONFIG_KFSW_PARAM_TEST_DEFINITIONS
	&kfsw_test_param_definitions,
#endif
	&kfsw_log_param_definitions,          &kfsw_param_param_definitions,
	&kfsw_boot_param_definitions,
#if CONFIG_KFSW_EVENT
	&kfsw_event_param_definitions,
#endif
#if CONFIG_KFSW_GNDWDT
	&kfsw_gndwdt_param_definitions,
#endif
#if CONFIG_KFSW_RESMON
	&kfsw_resmon_param_definitions,
#endif
#if CONFIG_KFSW_SCRUB
	&kfsw_scrub_param_definitions,
#endif
#if CONFIG_KFSW_LIMITS
	&kfsw_limits_param_definitions,
#endif
#if CONFIG_KFSW_HK
	&kfsw_hk_param_definitions,
#endif
#if CONFIG_KFSW_FBO
	&kfsw_fbo_param_definitions,
#endif
#if CONFIG_KFSW_COMMAND
	&kfsw_command_param_definitions,
#endif
#if CONFIG_KFSW_FTP
	&kfsw_ftp_param_definitions,
#endif
#if CONFIG_KFSW_FWU
	&kfsw_fwu_param_definitions,
#endif
#if CONFIG_KFSW_HEALTH
	&kfsw_health_param_definitions,
#endif
#if CONFIG_KFSW_TABLE
	&kfsw_table_param_definitions,
#endif
#if CONFIG_KFSW_REMEXEC
	&kfsw_remexec_param_definitions,
#endif
#if CONFIG_KFSW_RADIO_UHF
	&kfsw_radio_uhf_param_definitions,
#endif
#if CONFIG_KFSW_BUTTON_TEST
	&kfsw_button_test_param_definitions,
#endif
#if CONFIG_KFSW_TEMP_EXAMPLE
	&kfsw_temp_example_param_definitions,
#endif
};

/* Restore the snapshot, then carry the restart count on from it. */
static void restore_parameters(struct startup *startup)
{
#if CONFIG_KFSW_PARAM_PERSISTENCE
	bool had_snapshot;
	int result = kfsw_param_persist_load();

	had_snapshot = (result == 0);

	if (result == -ENOENT) {
		kfsw_log_info("No parameter snapshot; using compiled defaults");
	} else if (result != 0) {
		startup->failures++;
		kfsw_log_error("Parameter snapshot restore failed (%d); using defaults", result);
	} else {
		kfsw_log_info("Persistent parameters restored");
	}
#else
	ARG_UNUSED(startup);
#endif
	/* Apply restored settings before starting network services.
	 */
	/* After the snapshot, so the count continues from the saved value. */
	kfsw_boot_count_restart();
#if CONFIG_KFSW_PARAM_PERSISTENCE
	/* Written back or the count never leaves RAM and every boot reads
	 * the saved value plus one. Only when a snapshot was already there,
	 * so a cleared one stays cleared and the node keeps its defaults.
	 */
	if (had_snapshot) {
		result = kfsw_param_persist_save();
		if (result != 0) {
			startup->failures++;
			kfsw_log_error("Could not record the restart count (%d)", result);
		}
	}
#endif
}

static void delay_boot(void)
{
	if (kfsw_system_boot_delay_ms() != 0U) {
		kfsw_log_info("Delaying service start by %u ms", kfsw_system_boot_delay_ms());
		k_sleep(K_MSEC(kfsw_system_boot_delay_ms()));
	}
}
#endif

/* The parameter stages: init, then restore and the boot delay only once the
 * table exists.
 */
static void stage_parameters(struct startup *startup)
{
	ARG_UNUSED(startup);
#if CONFIG_KFSW_PARAM
	STARTUP_STAGE(startup, STAGE_PARAM_INIT, "param_init", CONFIG_KFSW_APP_STAGE_PARAM_INIT_MS);
	int result = kfsw_param_init(parameter_sets, ARRAY_SIZE(parameter_sets));

	if (result != 0) {
		startup->failures++;
		kfsw_log_error("Failed to initialize parameters: %d", result);
		return;
	}
	kfsw_log_info("Parameter table initialized");
	STARTUP_STAGE(startup, STAGE_PARAM_RESTORE, "param_restore",
		      CONFIG_KFSW_APP_STAGE_PARAM_RESTORE_MS);
	restore_parameters(startup);

	/* The restored delay (at most 65535 ms) plus a fixed allowance. */
	STARTUP_STAGE(startup, STAGE_BOOT_DELAY, "boot_delay",
		      (uint32_t)kfsw_system_boot_delay_ms() +
			      CONFIG_KFSW_APP_STAGE_BOOT_DELAY_ALLOWANCE_MS);
	delay_boot();
#endif
}

#if CONFIG_KFSW_COMMAND
static const struct kfsw_command_definition_set *const command_sets[] = {
	&kfsw_app_command_definitions,
#if CONFIG_KFSW_FBO
	&kfsw_fbo_command_definitions,
#endif
#if CONFIG_KFSW_GNDWDT
	&kfsw_gndwdt_command_definitions,
#endif
#if CONFIG_KFSW_TEMP_EXAMPLE
	&kfsw_temp_example_command_definitions,
#endif
};
#endif

static void stage_setup(struct startup *startup)
{
	ARG_UNUSED(startup);
#if CONFIG_KFSW_BUTTON_TEST || CONFIG_KFSW_FBO || CONFIG_KFSW_TEMP_EXAMPLE || CONFIG_KFSW_COMMAND
	int result;
#endif

#if CONFIG_KFSW_BUTTON_TEST
	result = kfsw_button_test_init();
	if (result != 0) {
		startup->failures++;
		kfsw_log_error("Failed to initialize button_test: %d", result);
	} else {
		kfsw_log_info("button_test initialized");
	}
#endif

#if CONFIG_KFSW_FBO
	result = kfsw_fbo_init();
	if (result != 0) {
		startup->failures++;
		kfsw_log_error("Failed to initialize file based operations: %d", result);
	}
#endif

#if CONFIG_KFSW_TEMP_EXAMPLE
	result = kfsw_temp_example_init();
	if (result != 0) {
		startup->failures++;
		kfsw_log_error("Failed to initialize the temperature example: %d", result);
	} else {
		kfsw_log_info("Temperature example initialized");
	}
#endif

#if CONFIG_KFSW_COMMAND
	result = kfsw_command_init(command_sets, ARRAY_SIZE(command_sets));
	if (result != 0) {
		startup->failures++;
		kfsw_log_error("Failed to initialize commands: %d", result);
	} else {
		kfsw_log_info("Command registry initialized");
	}
#endif
}

#if CONFIG_KFSW_CSP
/* Everything that needs CSP initialized and must be in place before the
 * router starts: stored routes, then the parameter server.
 */
static void prepare_csp(struct startup *startup)
{
#if CONFIG_KFSW_PARAM || CONFIG_KFSW_PARAM_CSP
	int result;
#endif

	ARG_UNUSED(startup);
#if CONFIG_KFSW_PARAM
	/* Stored routes take effect here, before the router starts. */
	result = kfsw_csp_parameters_apply_routes();
	if (result != 0) {
		startup->failures++;
	}
#endif

#if CONFIG_KFSW_CSP_KISS_UART
	struct kfsw_uart_info uart_info;

	(void)kfsw_uart_get_info(&uart_info);
	kfsw_log_info("CSP KISS UART initialized on %s at %u baud", uart_info.device_name,
		      uart_info.baudrate);
#endif

#if CONFIG_KFSW_PARAM_CSP
	result = kfsw_param_server_start();
	if (result != 0) {
		startup->failures++;
		kfsw_log_error("Failed to start parameter server: %d", result);
	} else {
		kfsw_log_info("Parameter server started on CSP port %d", CONFIG_KFSW_PARAM_PORT);
	}
#endif
}

static void stage_csp(struct startup *startup)
{
	int result;

	/* Set the revision before CSP starts, so csp ident reports this build. */
	kfsw_csp_set_revision(kfsw_boot_get_image_version());

#if CONFIG_KFSW_RADIO_UHF_CRYPTO
	result = kfsw_radio_uhf_crypto_init();
	if (result != 0) {
		startup->failures++;
		kfsw_log_error("Radio protection initialization: %d", result);
	}
#endif

	result = kfsw_csp_set_clock_authorizer(kfsw_authority_clock_write);
	if (result != 0) {
		startup->failures++;
		kfsw_log_error("Failed to register CMP clock authority: %d", result);
		return;
	}
	result = kfsw_csp_init();
	if (result != 0) {
		startup->failures++;
		kfsw_log_error("Failed to initialize CSP: %d", result);
		return;
	}
	kfsw_log_info("CSP initialized as node %d", CONFIG_KFSW_CSP_ADDRESS);
#if CONFIG_KFSW_CSP_CAN
	struct kfsw_can_info can;

	(void)kfsw_can_get_info(&can);
	if (!can.started) {
		kfsw_log_warning("CAN controller did not start; trying again");
	}
#endif
	prepare_csp(startup);

	result = kfsw_csp_start();
	if (result != 0) {
		startup->failures++;
		kfsw_log_error("Failed to start CSP router: %d", result);
		return;
	}
	startup->csp_started = true;
	kfsw_log_info("CSP router started");
#if CONFIG_KFSW_RADIO_UHF_CRYPTO
	(void)kfsw_radio_uhf_crypto_connect();
#endif
#if CONFIG_KFSW_CSP_KISS_UART
	kfsw_log_info("CSP UART interface started");
#endif
}

/* The servers reached over CSP. Each starts only once the router runs. */
static void stage_remote(struct startup *startup)
{
#if CONFIG_KFSW_LOG_REMOTE || CONFIG_KFSW_FWU_FILES || CONFIG_KFSW_FTP ||                          \
	CONFIG_KFSW_FWU_LITE_CSP || CONFIG_KFSW_REMEXEC || CONFIG_KFSW_COMMAND_CSP
	int result;
#endif

	ARG_UNUSED(startup);
#if CONFIG_KFSW_LOG_REMOTE
	if (startup->csp_started) {
		result = kfsw_log_remote_server_start();
		if (result != 0) {
			startup->failures++;
			kfsw_log_error("Failed to start the remote log server: %d", result);
		}
	}
#endif

#if CONFIG_KFSW_FWU_FILES
	result = kfsw_fwu_files_mount();
	if (result != 0) {
		startup->failures++;
		kfsw_log_error("Failed to mount firmware slots: %d", result);
	}
#endif

#if CONFIG_KFSW_FTP
	if (startup->csp_started) {
		result = kfsw_ftp_init();
		if (result == 0) {
			result = kfsw_ftp_start();
		}
		if (result != 0) {
			startup->failures++;
			kfsw_log_error("Failed to start FTP service: %d", result);
		} else {
			kfsw_log_info("FTP service started on CSP port %d",
				      CONFIG_KFSW_FTP_CSP_PORT);
		}
	}
#endif

#if CONFIG_KFSW_FWU_LITE_CSP
	if (startup->csp_started) {
		result = kfsw_fwu_lite_server_start();
		if (result != 0) {
			startup->failures++;
			kfsw_log_error("Failed to start the firmware upload server: %d", result);
		} else {
			kfsw_log_info("Firmware upload server started on CSP port %d",
				      CONFIG_KFSW_FWU_LITE_CSP_PORT);
		}
	}
#endif

#if CONFIG_KFSW_REMEXEC
	/* The allowlist is adopted whether or not CSP came up: a node that
	 * cannot be reached must still refuse by the same list if it is.
	 */
	result = kfsw_remexec_init(&kfsw_app_remexec_allowlist);
	if (result != 0) {
		startup->failures++;
		kfsw_log_error("Remote execution allowlist refused: %d", result);
	} else if (startup->csp_started) {
		result = kfsw_remexec_server_start();
		if (result != 0) {
			startup->failures++;
			kfsw_log_error("Failed to start the remote execution server: %d", result);
		} else {
			kfsw_log_info("Remote execution server started on CSP port %d",
				      CONFIG_KFSW_REMEXEC_CSP_PORT);
		}
	}
#endif

#if CONFIG_KFSW_COMMAND_CSP
	if (startup->csp_started) {
		result = kfsw_command_server_start();
		if (result != 0) {
			startup->failures++;
			kfsw_log_error("Failed to start command server: %d", result);
		} else {
			kfsw_log_info("Command server started on CSP port %d",
				      CONFIG_KFSW_COMMAND_CSP_PORT);
		}
	}
#endif
}
#endif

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
static void start_health(struct startup *startup)
{
	/* Register the application thread with health supervision.
	 */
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

static void stage_monitors(struct startup *startup)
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
	start_health(startup);
#endif
}

#if CONFIG_KFSW_BOOT_BUDGET
static void start_stability(struct startup *startup)
{
	if (startup->stability_started) {
		return;
	}
#if CONFIG_KFSW_HEALTH
	struct kfsw_health_startup_status health;

	if (kfsw_health_get_startup_status(&health) != 0 ||
	    health.phase != KFSW_HEALTH_PHASE_RUNTIME) {
		return;
	}
#endif
	int result = kfsw_boot_budget_runtime_start();

	if (result == 0 || result == -EALREADY) {
		startup->stability_started = true;
	} else if (!startup->stability_error_reported) {
		startup->stability_error_reported = true;
		startup->failures++;
		kfsw_log_error("Could not start stability qualification: %d", result);
	}
}
#endif

static void stage_ready(struct startup *startup)
{
#if CONFIG_KFSW_LASTWORDS || CONFIG_KFSW_JOURNAL || CONFIG_KFSW_HEALTH
	int result;
#endif

	ARG_UNUSED(startup);
#if CONFIG_KFSW_DEBUG_SHELL
	kfsw_shell_prompt_apply();
#if CONFIG_KFSW_COMMAND
	kfsw_shell_echo_apply();
#endif
#endif

#if CONFIG_KFSW_LASTWORDS
	/* Start supply monitoring. -ENOTSUP means no detector is available. */
	result = kfsw_lastwords_watch_supply();
	if (result == 0) {
		kfsw_log_info("Watching the supply");
	} else if (result != -ENOTSUP) {
		kfsw_log_warning("Supply watch unavailable: %d", result);
	}
#endif

#if CONFIG_KFSW_CSP && CONFIG_BOARD_NATIVE_SIM
	/* After every subsystem is up, because they reset the wall clock. */
	(void)kfsw_clock_from_host();
#endif

#if CONFIG_KFSW_JOURNAL
	result = kfsw_journal_start();
	if (result != 0) {
		startup->failures++;
		kfsw_log_error("Journal unavailable; writer will retry: %d", result);
	}
#endif

#if CONFIG_KFSW_HEALTH
	/* Runtime begins only once the readiness work has returned; the last
	 * stage is checked against its budget here. */
	result = kfsw_health_start();
	if (result != 0) {
		startup->failures++;
		kfsw_log_error("Failed to start health monitoring: %d", result);
	}
#endif

#if CONFIG_KFSW_BOOT_CONFIRM_AT_START
	bool confirm = startup->failures == 0U;
#if CONFIG_KFSW_HEALTH
	struct kfsw_health_startup_status health;

	confirm = confirm && kfsw_health_get_startup_status(&health) == 0 &&
		  health.phase == KFSW_HEALTH_PHASE_RUNTIME;
#endif
	if (confirm) {
		result = kfsw_boot_confirm_image();
		if (result != 0) {
			startup->failures++;
			kfsw_log_error("Could not confirm this image: %d", result);
		}
	}
#endif
#if CONFIG_KFSW_BOOT_BUDGET
	start_stability(startup);
#endif
}

/* Report to health and sleep, for good. */
static void run(struct startup *startup)
{
	ARG_UNUSED(startup);
	for (;;) {
#if CONFIG_KFSW_BOOT_BUDGET
		start_stability(startup);
#endif
#if CONFIG_KFSW_HEALTH
		if (startup->health_watching) {
			(void)kfsw_health_report(startup->health_handle);
		}
		/* Read every cycle so a change applies on the next one. */
#if CONFIG_KFSW_PARAM
		k_sleep(K_MSEC(kfsw_system_app_report_ms()));
#else
		k_sleep(K_MSEC(CONFIG_KFSW_APP_HEALTH_DEADLINE_MS / 4U));
#endif
#else
		k_sleep(K_SECONDS(60));
#endif
	}
}

/* The start-up order is the order of the calls below; each stage boundary
 * is where startup supervision times the next stage against its budget.
 */
int main(void)
{
	struct startup startup = {0};

	start_watchdog(&startup);
	begin_supervision(&startup);
	kfsw_log_info("K-FSW application starting");
	stage_identity(&startup);

	STARTUP_STAGE(&startup, STAGE_STORAGE, "storage", CONFIG_KFSW_APP_STAGE_STORAGE_MS);
	stage_storage(&startup);

	STARTUP_STAGE(&startup, STAGE_BOOT, "boot", CONFIG_KFSW_APP_STAGE_BOOT_MS);
	stage_boot(&startup);

	STARTUP_STAGE(&startup, STAGE_TMP, "tmp", CONFIG_KFSW_APP_STAGE_TMP_MS);
	stage_tmp(&startup);

	/* param_init, param_restore and boot_delay. */
	stage_parameters(&startup);

	STARTUP_STAGE(&startup, STAGE_SETUP, "setup", CONFIG_KFSW_APP_STAGE_SETUP_MS);
	stage_setup(&startup);

	STARTUP_STAGE(&startup, STAGE_CSP, "csp", CONFIG_KFSW_APP_STAGE_CSP_MS);
#if CONFIG_KFSW_CSP
	stage_csp(&startup);

	STARTUP_STAGE(&startup, STAGE_REMOTE, "remote", CONFIG_KFSW_APP_STAGE_REMOTE_MS);
	stage_remote(&startup);
#endif

	STARTUP_STAGE(&startup, STAGE_MONITORS, "monitors", CONFIG_KFSW_APP_STAGE_MONITORS_MS);
	stage_monitors(&startup);

	STARTUP_STAGE(&startup, STAGE_READY, "ready", CONFIG_KFSW_APP_STAGE_READY_MS);
	stage_ready(&startup);

	kfsw_log_marker("@SERVICES %s failures=%u", startup.failures == 0U ? "ok" : "degraded",
			startup.failures);
	kfsw_boot_service_start();

	run(&startup);

	return 0;
}
