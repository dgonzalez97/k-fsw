#include <zephyr/sys/util.h>

#include <kfsw/comms/can.h>
#include <kfsw/comms/csp.h>
#if CONFIG_KFSW_CSP_KISS_UART
#include <kfsw/comms/uart.h>
#endif
#if CONFIG_KFSW_RADIO_UHF_CRYPTO
#include <kfsw/modules/radio_uhf.h>
#endif
#include <kfsw/services/authority.h>
#include <kfsw/services/boot.h>
#if CONFIG_KFSW_COMMAND_CSP
#include <kfsw/services/command.h>
#endif
#if CONFIG_KFSW_FTP
#include <kfsw/services/ftp.h>
#endif
#if CONFIG_KFSW_FWU_LITE_CSP
#include <kfsw/services/fwu_lite.h>
#endif
#define KFSW_LOG_MODULE KFSW_LOG_MODULE_APP
#include <kfsw/services/log.h>
#if CONFIG_KFSW_LOG_REMOTE
#include <kfsw/services/log_remote.h>
#endif
#if CONFIG_KFSW_PARAM
#include "parameters/tables.h"
#endif
#if CONFIG_KFSW_REMEXEC
#include "remexec/remexec_allowlist.h"
#endif
#include "startup.h"

/* A node that lost one link still runs on the others, but it is not healthy. */
static void report_links(struct startup *startup)
{
	struct kfsw_csp_info info;

	(void)kfsw_csp_get_info(&info);
	if (info.failed_links > 0U) {
		startup->failures++;
		kfsw_log_error("%u CSP links did not open; %u routes left out", info.failed_links,
			       info.skipped_routes);
	}
}

/* Apply stored routes and start PARAM before the router can receive traffic. */
static void prepare_csp(struct startup *startup)
{
#if CONFIG_KFSW_PARAM || CONFIG_KFSW_PARAM_CSP
	int result;
#endif

	ARG_UNUSED(startup);
#if CONFIG_KFSW_PARAM
	result = kfsw_csp_parameters_apply_routes();
	if (result != 0) {
		startup->failures++;
	}
#endif

#if CONFIG_KFSW_CSP_KISS_UART
	struct kfsw_uart_info uart_info;

	(void)kfsw_uart_get_info(&uart_info);
	if (uart_info.receiver_opened) {
		kfsw_log_info("CSP KISS UART initialized on %s at %u baud", uart_info.device_name,
			      uart_info.baudrate);
	}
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

void kfsw_app_start_csp(struct startup *startup)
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
	prepare_csp(startup);
	report_links(startup);

	result = kfsw_csp_start();
	if (result != 0) {
		startup->failures++;
		kfsw_log_error("Failed to start CSP router: %d", result);
		return;
	}
	startup->csp_started = true;
	kfsw_log_info("CSP router started");
#if CONFIG_KFSW_CSP_CAN
	/* Router startup waits for any pending bitrate change and rollback. */
	struct kfsw_can_info can;

	(void)kfsw_can_get_info(&can);
	if (can.restart_required) {
		startup->failures++;
		kfsw_log_error("CAN bitrate rollback failed. Restart the node to restore CAN.");
	} else if (can.ready && !can.started) {
		kfsw_log_warning("CAN controller did not start. Retrying.");
	}
#endif
#if CONFIG_KFSW_RADIO_UHF_CRYPTO
	(void)kfsw_radio_uhf_crypto_connect();
#endif
#if CONFIG_KFSW_CSP_KISS_UART
	kfsw_log_info("CSP UART interface started");
#endif
}

/* The servers reached over CSP. Each starts only once the router runs. */
void kfsw_app_start_remote(struct startup *startup)
{
#if CONFIG_KFSW_LOG_REMOTE || CONFIG_KFSW_FTP || CONFIG_KFSW_FWU_LITE_CSP ||                       \
	CONFIG_KFSW_REMEXEC || CONFIG_KFSW_COMMAND_CSP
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
