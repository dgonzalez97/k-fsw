#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <csp/csp_error.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/util.h>

#include <kfsw/comms/csp.h>
#if CONFIG_KFSW_CSP_UART_IRQ_TRANSPORT
#include <kfsw/comms/uart.h>
#endif
#define KFSW_LOG_MODULE KFSW_LOG_MODULE_CSP
#include <kfsw/services/log.h>
#if CONFIG_KFSW_BOOT_STORE
#include <kfsw/platform/boot_store.h>
#endif
#include <kfsw/services/parameter.h>

#include "tables.h"

/* Interface counters, summed over all interfaces. */
struct csp_totals {
	uint32_t tx_packets;
	uint32_t rx_packets;
	uint32_t tx_errors;
	uint32_t rx_errors;
	uint32_t dropped;
	uint8_t interfaces;
};

static uint32_t csp_tx_packets;
static uint32_t csp_rx_packets;
static uint32_t csp_tx_errors;
static uint32_t csp_rx_errors;
static uint32_t csp_dropped;
static uint8_t csp_interfaces;
static uint8_t csp_router_running;

/* PARAM holds the request for next boot. The boot record independently names
 * the confirmed table and the request that already used its one trial boot.
 */
static char csp_route_table[KFSW_CSP_ROUTE_TABLE_MAX_LENGTH + 1U] = CONFIG_KFSW_CSP_ROUTE_TABLE;

BUILD_ASSERT(KFSW_PARAM_STRING_MAX >= sizeof(csp_route_table),
	     "KFSW_PARAM_STRING_MAX must fit the CSP route table including its terminator");
BUILD_ASSERT(sizeof(CONFIG_KFSW_CSP_ROUTE_TABLE) <= sizeof(csp_route_table),
	     "KFSW_CSP_ROUTE_TABLE is too long");

static const char *compiled_routes(void)
{
	return (CONFIG_KFSW_CSP_ROUTE_TABLE[0] == '\0') ? "0/0 LOOP" : CONFIG_KFSW_CSP_ROUTE_TABLE;
}

#if CONFIG_KFSW_BOOT_STORE
BUILD_ASSERT(KFSW_BOOT_STORE_ROUTES_SIZE == sizeof(csp_route_table),
	     "Boot and PARAM route capacities must match");
static struct kfsw_boot_routes boot_routes;

/* Only a successful mount followed by an absent record permits migration. */
static int read_history(void)
{
	int result = kfsw_boot_store_open();

	if (result != 0) {
		kfsw_log_error("Boot store unavailable (%d), keeping compiled routes", result);
		return -ENODEV;
	}
	result = kfsw_boot_store_read_routes(&boot_routes);
	if (result != 0 && result != -ENOENT) {
		kfsw_log_error("Route history unreadable (%d), keeping compiled routes", result);
	}
	return result;
}
#endif

#if !CONFIG_KFSW_GOLDEN_IMAGE
/* Syntax only: interfaces are resolved when the routes are applied at boot. */
static int validate_route_table(const char *text)
{
	if (text[0] == '\0') {
		return 0; /* empty selects the compiled routes */
	}
	return kfsw_csp_route_table_syntax_check(text, NULL) == CSP_ERR_NONE ? 0 : -EINVAL;
}

static int set_wanted_routes(const char *text)
{
	struct kfsw_param_value value = {.type = KFSW_PARAM_STRING};

	value.size = strlen(text) + 1U;
	memcpy(value.text, text, value.size);
	return kfsw_param_set_volatile("csp_route_table", &value);
}
#endif

/* kfsw_csp_init() has already loaded the compiled routes. */
static bool is_compiled(const char *table)
{
	return table[0] == '\0' || strcmp(table, compiled_routes()) == 0;
}

/* -ENOLINK: loaded without the routes of a link that did not open.
 * -ENODEV: no link of the table opened, and the routes before stay.
 */
static int apply_table(const char *table)
{
	int result = is_compiled(table) ? CSP_ERR_NONE : kfsw_csp_route_table_apply(table);

	if (result == CSP_ERR_NONE) {
#if CONFIG_KFSW_BOOT_STORE
		struct kfsw_csp_info info;

		if (kfsw_csp_get_info(&info) != 0 || info.skipped_routes != 0U) {
			kfsw_log_error("Routes only partially loaded, a link did not open");
			return -ENOLINK;
		}
#endif
		return 0;
	}
	if (result == CSP_ERR_DRIVER) {
		kfsw_log_error("Stored routes need a link that did not open");
		return -ENODEV;
	}
	kfsw_log_error("Stored routes rejected (%d)", result);
	return -EINVAL;
}

/* A missing link is refused before libcsp changes the original table. */
static int use_compiled(int refusal)
{
	int result =
		refusal == -ENODEV ? CSP_ERR_NONE : kfsw_csp_route_table_apply(compiled_routes());

	kfsw_log_error("Using compiled routes %s", compiled_routes());
	if (result != CSP_ERR_NONE) {
		kfsw_log_error("Compiled routes could not be applied: %d", result);
		return -EIO;
	}
	return 0;
}

#if CONFIG_KFSW_BOOT_STORE && !CONFIG_KFSW_GOLDEN_IMAGE
static bool no_snapshot = !IS_ENABLED(CONFIG_KFSW_PARAM_PERSISTENCE);
static int store_result;
static atomic_t trial_pending;
static uint8_t csp_routes_trial;

static void sample_routes_trial(void *value)
{
	*(uint8_t *)value = (uint8_t)atomic_get(&trial_pending);
}

void kfsw_csp_parameters_without_snapshot(void)
{
	no_snapshot = true;
}

/* A snapshot can hold other parameters only. The value in RAM is then the
 * compiled default, which nobody asked for.
 */
static bool request_saved(void)
{
#if CONFIG_KFSW_PARAM_PERSISTENCE
	return !no_snapshot && kfsw_param_persist_restored("csp_route_table");
#else
	return false;
#endif
}

static void clear_trial(void)
{
	if (boot_routes.tried[0] != '\0') {
		boot_routes.tried[0] = '\0';
		int result = kfsw_boot_store_write_routes(&boot_routes);

		if (result != 0) {
			kfsw_log_error("Route trial record could not be cleared: %d", result);
		}
	}
}

static int update_request(const char *table, bool save)
{
	int result = set_wanted_routes(table);

#if CONFIG_KFSW_PARAM_PERSISTENCE
	if (result == 0 && save) {
		result = kfsw_param_persist_save_one("csp_route_table");
	}
#else
	ARG_UNUSED(save);
#endif
	if (result != 0) {
		kfsw_log_error("Route parameter update failed: %d", result);
	}
	return result;
}

/* Route selection must survive a refused RAM write or a full filesystem. */
static int use_kept(bool rollback)
{
	int result = apply_table(boot_routes.kept);

	/* The links that work keep their confirmed routes. */
	if (result != 0 && result != -ENOLINK) {
		return use_compiled(result);
	}
	if (strcmp(csp_route_table, boot_routes.kept) == 0) {
		return 0;
	}
	result = update_request(boot_routes.kept, rollback);
	if (result == 0 && rollback) {
		clear_trial();
	}
	return 0;
}

/* An unusable legacy request must not leave the next change exempt from trial.
 * A link that is down now says nothing about the table, so that one is kept.
 */
static int adopt_routes(const char *wanted)
{
	int result = apply_table(wanted);

	if (result != 0 && result != -ENOLINK) {
		if (use_compiled(result) != 0) {
			return -EIO;
		}
		if (result != -ENODEV) {
			wanted = compiled_routes();
		}
	}
	strcpy(boot_routes.kept, wanted);
	boot_routes.tried[0] = '\0';
	store_result = kfsw_boot_store_write_routes(&boot_routes);
	if (store_result != 0) {
		kfsw_log_error("Initial routes not recorded: %d", store_result);
		return use_compiled(-EIO);
	}
	return 0;
}

/* Nothing in a damaged record is trusted. Start again from the compiled table
 * with the request already spent, so that only a later change gets a trial.
 */
static void repair_history(void)
{
	memset(&boot_routes, 0, sizeof(boot_routes));
	strcpy(boot_routes.kept, compiled_routes());
	if (request_saved() && !is_compiled(csp_route_table)) {
		strcpy(boot_routes.tried, csp_route_table);
	}
	int result = kfsw_boot_store_write_routes(&boot_routes);

	if (result != 0) {
		kfsw_log_error("Damaged route history could not be replaced: %d", result);
	} else {
		kfsw_log_warning("Damaged route history replaced, compiled routes kept");
	}
}

static int flight_routes(void)
{
	store_result = read_history();
	if (store_result == -EBADMSG) {
		repair_history();
		return 0;
	}
	if (store_result != 0 && store_result != -ENOENT) {
		return 0;
	}
	bool first = store_result == -ENOENT;

	if (!request_saved()) {
		return first ? adopt_routes(compiled_routes()) : use_kept(false);
	}
	/* Freeze an explicit default request before marking the trial. A cut
	 * between these writes leaves a staged request for the next start.
	 */
	if (csp_route_table[0] == '\0' && update_request(compiled_routes(), true) != 0) {
		return first ? adopt_routes(compiled_routes()) : use_kept(false);
	}
	const char *wanted = csp_route_table;

	if (first) {
		return adopt_routes(wanted);
	}
	if (strcmp(wanted, boot_routes.kept) == 0) {
		clear_trial();
		return use_kept(false);
	}
	if (strcmp(wanted, boot_routes.tried) == 0) {
		kfsw_log_warning("Routes unconfirmed, returning to the kept table");
		return use_kept(true);
	}

	strcpy(boot_routes.tried, wanted);
	int result = kfsw_boot_store_write_routes(&boot_routes);

	if (result != 0) {
		store_result = result;
		kfsw_log_error("Route trial not recorded: %d", result);
		return use_kept(true);
	}
	result = apply_table(wanted);
	if (result != 0) {
		/* A partial load may have displaced the compiled table. The kept
		 * one can work even if the compiled one does not.
		 */
		(void)use_compiled(result);
		return use_kept(true);
	}
	atomic_set(&trial_pending, 1);
	kfsw_log_warning("Routes on trial for one start, confirm with routes_keep");
	return 0;
}

int kfsw_csp_parameters_keep_routes(void)
{
	struct kfsw_boot_routes routes = boot_routes;
	int result;

	if (!atomic_get(&trial_pending)) {
		return store_result != 0 ? store_result : -ENOENT;
	}
	/* A later PARAM write may already be waiting for the next boot. */
	strcpy(routes.kept, routes.tried);
	routes.tried[0] = '\0';
	result = kfsw_boot_store_open();
	if (result == 0) {
		result = kfsw_boot_store_write_routes(&routes);
	}
	if (result == 0) {
		boot_routes = routes;
		atomic_clear(&trial_pending);
	}
	return result;
}
#endif

#if CONFIG_KFSW_BOOT_STORE && CONFIG_KFSW_GOLDEN_IMAGE
struct recovery_check {
	bool loaded;
	bool has_destination;
	bool default_matches;
	int result;
};

/* The visitor walks a snapshot of the compiled routes outside the router lock.
 * Load once, then check the actual outgoing path for each recovery destination.
 */
static bool check_recovery_path(const struct kfsw_csp_route_info *required, void *context)
{
	struct recovery_check *check = context;
	struct kfsw_csp_route_info path;

	if (!check->loaded) {
		check->result = apply_table(boot_routes.kept);
		if (check->result != 0) {
			return false;
		}
		check->loaded = true;
	}
	bool matches =
		kfsw_csp_route_lookup(required->address, &path) == 0 && !path.multiple_interfaces &&
		strcmp(path.interface_name, required->interface_name) == 0 &&
		path.has_via == required->has_via && (!path.has_via || path.via == required->via);

	/* Host routes define the recovery peers. A default-only profile
	 * needs its default link. A subnet cannot be proven from one lookup.
	 */
	if (required->prefix_length == 0U) {
		check->default_matches = matches && path.prefix_length == 0U;
		return true;
	}
	check->has_destination = true;
	if (!matches || required->prefix_length != KFSW_CSP_HOST_BITS) {
		check->result = -EHOSTUNREACH;
		return false;
	}
	return true;
}

static int golden_routes(void)
{
	struct recovery_check check = {0};
	struct kfsw_csp_info info;

	if (read_history() != 0 || is_compiled(boot_routes.kept)) {
		return 0;
	}
	if (kfsw_csp_get_info(&info) != 0 || info.skipped_routes != 0U) {
		kfsw_log_warning("Compiled recovery routes incomplete, ignoring stored routes");
		return 0;
	}
	kfsw_csp_visit_routes(check_recovery_path, &check);
	if (check.result != 0 || !check.loaded ||
	    (!check.has_destination && !check.default_matches)) {
		kfsw_log_error("Stored routes do not preserve Golden recovery paths");
		return use_compiled(check.result);
	}
	strcpy(csp_route_table, boot_routes.kept);
	return 0;
}
#endif

int kfsw_csp_parameters_apply_routes(void)
{
#if CONFIG_KFSW_GOLDEN_IMAGE
#if CONFIG_KFSW_BOOT_STORE
	return golden_routes();
#else
	return 0;
#endif
#elif CONFIG_KFSW_BOOT_STORE
	return flight_routes();
#else
	int result = apply_table(csp_route_table);

	if (result == -EINVAL) {
		(void)set_wanted_routes(CONFIG_KFSW_CSP_ROUTE_TABLE);
	}
	return result == 0 ? 0 : use_compiled(result);
#endif
}

static bool accumulate_interface(const struct kfsw_csp_interface_info *info, void *context)
{
	struct csp_totals *totals = context;

	totals->tx_packets += info->tx_packets;
	totals->rx_packets += info->rx_packets;
	totals->tx_errors += info->tx_errors;
	totals->rx_errors += info->rx_errors;
	totals->dropped += info->dropped_packets;
	if (totals->interfaces < UINT8_MAX) {
		totals->interfaces++;
	}
	return true;
}

static void sample_totals(void)
{
	struct csp_totals totals = {0};

	kfsw_csp_visit_interfaces(accumulate_interface, &totals);
	csp_tx_packets = totals.tx_packets;
	csp_rx_packets = totals.rx_packets;
	csp_tx_errors = totals.tx_errors;
	csp_rx_errors = totals.rx_errors;
	csp_dropped = totals.dropped;
	csp_interfaces = totals.interfaces;
}

static void sample_tx_packets(void *value)
{
	sample_totals();
	*(uint32_t *)value = csp_tx_packets;
}

static void sample_rx_packets(void *value)
{
	sample_totals();
	*(uint32_t *)value = csp_rx_packets;
}

static void sample_tx_errors(void *value)
{
	sample_totals();
	*(uint32_t *)value = csp_tx_errors;
}

static void sample_rx_errors(void *value)
{
	sample_totals();
	*(uint32_t *)value = csp_rx_errors;
}

static void sample_dropped(void *value)
{
	sample_totals();
	*(uint32_t *)value = csp_dropped;
}

static void sample_interfaces(void *value)
{
	sample_totals();
	*(uint8_t *)value = csp_interfaces;
}

/* The reliable transport's own verbosity, which the ground may need to raise
 * for one pass. Not persistent: a reset returns to quiet.
 */
static uint8_t csp_rdp_trace;

static void sample_rdp_trace(void *value)
{
	*(uint8_t *)value = kfsw_csp_get_rdp_trace();
}

static int validate_rdp_trace(const union kfsw_param_scalar *value)
{
	return (value->u8 > 2U) ? -ERANGE : 0;
}

static void apply_rdp_trace(const union kfsw_param_scalar *value)
{
	(void)kfsw_csp_set_rdp_trace(value->u8);
}

/* The packet dump, under the same rule as the verbosity above. */
static uint8_t csp_packet_trace;

static void sample_packet_trace(void *value)
{
	*(uint8_t *)value = kfsw_csp_get_packet_trace() ? 1U : 0U;
}

static int validate_packet_trace(const union kfsw_param_scalar *value)
{
	return (value->u8 > 1U) ? -ERANGE : 0;
}

static void apply_packet_trace(const union kfsw_param_scalar *value)
{
	kfsw_csp_set_packet_trace(value->u8 != 0U);
}

/* libcsp's own error counters, sampled together. */
static uint8_t csp_buffer_out;
static uint8_t csp_conn_out;
static uint8_t csp_conn_ovf;
static uint8_t csp_conn_noroute;
static uint8_t csp_invalid_reply;
static uint8_t csp_last_error;
static uint8_t csp_last_can_error;

static void sample_counters(void)
{
	struct kfsw_csp_counters counters;

	(void)kfsw_csp_get_counters(&counters);
	csp_buffer_out = counters.buffer_out;
	csp_conn_out = counters.conn_out;
	csp_conn_ovf = counters.conn_overflow;
	csp_conn_noroute = counters.conn_noroute;
	csp_invalid_reply = counters.invalid_reply;
	csp_last_error = counters.last_error;
	csp_last_can_error = counters.last_can_error;
}

static void sample_buffer_out(void *value)
{
	sample_counters();
	*(uint8_t *)value = csp_buffer_out;
}

static void sample_conn_out(void *value)
{
	sample_counters();
	*(uint8_t *)value = csp_conn_out;
}

static void sample_conn_ovf(void *value)
{
	sample_counters();
	*(uint8_t *)value = csp_conn_ovf;
}

static void sample_conn_noroute(void *value)
{
	sample_counters();
	*(uint8_t *)value = csp_conn_noroute;
}

static void sample_invalid_reply(void *value)
{
	sample_counters();
	*(uint8_t *)value = csp_invalid_reply;
}

static void sample_last_error(void *value)
{
	sample_counters();
	*(uint8_t *)value = csp_last_error;
}

static void sample_last_can_error(void *value)
{
	sample_counters();
	*(uint8_t *)value = csp_last_can_error;
}

static void sample_router_running(void *value)
{
	struct kfsw_csp_info info;

	(void)kfsw_csp_get_info(&info);
	*(uint8_t *)value = info.router_running ? 1U : 0U;
}

/* Stays 0 on a build without the interrupt transport. */
static uint8_t csp_kiss_tx_stopped;

#if CONFIG_KFSW_CSP_UART_IRQ_TRANSPORT
static bool count_stopped_tx(const struct kfsw_uart_info *info, void *context)
{
	*(uint8_t *)context += (info->tx_last_error != 0) ? 1U : 0U;
	return true;
}

static void sample_kiss_tx_stopped(void *value)
{
	uint8_t stopped = 0U;

	kfsw_uart_visit(count_stopped_tx, &stopped);
	*(uint8_t *)value = stopped;
}
#endif

static const struct kfsw_param_definition csp_param_definitions[] = {
	{
		.offset = 0x00U,
		.type = KFSW_PARAM_U32,
		.flags = KFSW_PARAM_FLAG_READ_ONLY,
		.name = "csp_tx_packets",
		.former_name = "tx_packets",
		.description = "Packets sent across every interface",
		.value = &csp_tx_packets,
		.default_value = {.u32 = 0U},
		.sample = sample_tx_packets,
	},
	{
		.offset = 0x04U,
		.type = KFSW_PARAM_U32,
		.flags = KFSW_PARAM_FLAG_READ_ONLY,
		.name = "csp_rx_packets",
		.former_name = "rx_packets",
		.description = "Packets received across every interface",
		.value = &csp_rx_packets,
		.default_value = {.u32 = 0U},
		.sample = sample_rx_packets,
	},
	{
		.offset = 0x08U,
		.type = KFSW_PARAM_U32,
		.flags = KFSW_PARAM_FLAG_READ_ONLY,
		.name = "csp_tx_errors",
		.former_name = "tx_errors",
		.description = "Transmit errors across every interface",
		.value = &csp_tx_errors,
		.default_value = {.u32 = 0U},
		.sample = sample_tx_errors,
	},
	{
		.offset = 0x0cU,
		.type = KFSW_PARAM_U32,
		.flags = KFSW_PARAM_FLAG_READ_ONLY,
		.name = "csp_rx_errors",
		.former_name = "rx_errors",
		.description = "Receive errors across every interface",
		.value = &csp_rx_errors,
		.default_value = {.u32 = 0U},
		.sample = sample_rx_errors,
	},
	{
		.offset = 0x10U,
		.type = KFSW_PARAM_U32,
		.flags = KFSW_PARAM_FLAG_READ_ONLY,
		.name = "csp_dropped",
		.former_name = "dropped",
		.description = "Packets dropped across every interface",
		.value = &csp_dropped,
		.default_value = {.u32 = 0U},
		.sample = sample_dropped,
	},
	{
		.offset = 0x14U,
		.type = KFSW_PARAM_U8,
		.flags = KFSW_PARAM_FLAG_READ_ONLY,
		.name = "csp_interfaces",
		.former_name = "interfaces",
		.description = "Interfaces registered with the router",
		.value = &csp_interfaces,
		.default_value = {.u8 = 0U},
		.sample = sample_interfaces,
	},
	{
		.offset = 0x16U,
		.type = KFSW_PARAM_U8,
		.flags = KFSW_PARAM_FLAG_READ_ONLY,
		.name = "csp_buffer_out",
		.former_name = "buffer_out",
		.description = "Times no packet buffer was free",
		.value = &csp_buffer_out,
		.default_value = {.u8 = 0U},
		.sample = sample_buffer_out,
	},
	{
		.offset = 0x17U,
		.type = KFSW_PARAM_U8,
		.flags = KFSW_PARAM_FLAG_READ_ONLY,
		.name = "csp_conn_out",
		.former_name = "conn_out",
		.description = "Times no connection slot was free",
		.value = &csp_conn_out,
		.default_value = {.u8 = 0U},
		.sample = sample_conn_out,
	},
	{
		.offset = 0x18U,
		.type = KFSW_PARAM_U8,
		.flags = KFSW_PARAM_FLAG_READ_ONLY,
		.name = "csp_conn_ovf",
		.former_name = "conn_ovf",
		.description = "Packets dropped by a full connection queue",
		.value = &csp_conn_ovf,
		.default_value = {.u8 = 0U},
		.sample = sample_conn_ovf,
	},
	{
		.offset = 0x19U,
		.type = KFSW_PARAM_U8,
		.flags = KFSW_PARAM_FLAG_READ_ONLY,
		.name = "csp_conn_noroute",
		.former_name = "conn_noroute",
		.description = "Packets dropped with no route to the destination",
		.value = &csp_conn_noroute,
		.default_value = {.u8 = 0U},
		.sample = sample_conn_noroute,
	},
	{
		.offset = 0x1aU,
		.type = KFSW_PARAM_U8,
		.flags = KFSW_PARAM_FLAG_READ_ONLY,
		.name = "csp_invalid_reply",
		.former_name = "invalid_reply",
		.description = "Replies that matched no open connection",
		.value = &csp_invalid_reply,
		.default_value = {.u8 = 0U},
		.sample = sample_invalid_reply,
	},
	{
		.offset = 0x1bU,
		.type = KFSW_PARAM_U8,
		.flags = KFSW_PARAM_FLAG_READ_ONLY,
		.name = "csp_last_error",
		.former_name = "last_error",
		.description = "Code of the last libcsp error",
		.value = &csp_last_error,
		.default_value = {.u8 = 0U},
		.sample = sample_last_error,
	},
	{
		.offset = 0x1cU,
		.type = KFSW_PARAM_U8,
		.flags = KFSW_PARAM_FLAG_READ_ONLY,
		.name = "csp_last_can_error",
		.former_name = "last_can_error",
		.description = "Code of the last CAN framing error",
		.value = &csp_last_can_error,
		.default_value = {.u8 = 0U},
		.sample = sample_last_can_error,
	},
	{
		.offset = 0x1dU,
		.type = KFSW_PARAM_U8,
		.flags = KFSW_PARAM_FLAG_CONFIGURATION | KFSW_PARAM_FLAG_LIVE,
		.name = "csp_rdp_trace",
		.former_name = "rdp_trace",
		.description = "RDP detail: 0 off, 1 errors, 2 with the protocol",
		.value = &csp_rdp_trace,
		.default_value = {.u8 = 0U},
		.validate = validate_rdp_trace,
		.changed = apply_rdp_trace,
		.sample = sample_rdp_trace,
	},
	{
		.offset = 0x1eU,
		.type = KFSW_PARAM_U8,
		.flags = KFSW_PARAM_FLAG_CONFIGURATION | KFSW_PARAM_FLAG_LIVE,
		.name = "csp_packet_trace",
		.former_name = "packet_trace",
		.description = "Packet dump: 0 off, 1 on",
		.value = &csp_packet_trace,
		.default_value = {.u8 = 0U},
		.validate = validate_packet_trace,
		.changed = apply_packet_trace,
		.sample = sample_packet_trace,
	},
	{
		.offset = 0x20U,
		.type = KFSW_PARAM_STRING,
		.capacity = KFSW_CSP_ROUTE_TABLE_MAX_LENGTH + 1U,
#if !CONFIG_KFSW_GOLDEN_IMAGE
		.flags = KFSW_PARAM_FLAG_CONFIGURATION | KFSW_PARAM_FLAG_PERSISTENT,
		.description = "Routes in libcsp CIDR syntax; applied at the next boot",
		.validate_text = validate_route_table,
#else
		.flags = KFSW_PARAM_FLAG_READ_ONLY,
		.description = "Routes in effect, in libcsp CIDR syntax",
#endif
		.name = "csp_route_table",
		.former_name = "route_table",
		.value = csp_route_table,
		.default_text = CONFIG_KFSW_CSP_ROUTE_TABLE,
	},
#if CONFIG_KFSW_BOOT_STORE && !CONFIG_KFSW_GOLDEN_IMAGE
	{
		.offset = 0x84U,
		.type = KFSW_PARAM_U8,
		.flags = KFSW_PARAM_FLAG_READ_ONLY,
		.name = "csp_routes_trial",
		.description = "1 while the routes wait for routes_keep",
		.value = &csp_routes_trial,
		.sample = sample_routes_trial,
		.default_value = {.u8 = 0U},
	},
#endif
	{
		.offset = 0x15U,
		.type = KFSW_PARAM_U8,
		.flags = KFSW_PARAM_FLAG_READ_ONLY,
		.name = "csp_router_running",
		.former_name = "router_running",
		.description = "Whether the CSP router thread is running",
		.value = &csp_router_running,
		.default_value = {.u8 = 0U},
		.sample = sample_router_running,
	},
	{
		.offset = 0x1fU,
		.type = KFSW_PARAM_U8,
		.flags = KFSW_PARAM_FLAG_READ_ONLY,
		.name = "csp_kiss_tx_stopped",
		.description = "KISS links that stopped sending until reboot",
		.value = &csp_kiss_tx_stopped,
		.default_value = {.u8 = 0U},
#if CONFIG_KFSW_CSP_UART_IRQ_TRANSPORT
		.sample = sample_kiss_tx_stopped,
#endif
	},
};

KFSW_PARAM_TABLE_FITS_THE_LINK(csp_param_definitions);

const struct kfsw_param_definition_set kfsw_csp_param_definitions = {
	.table = KFSW_PARAM_TABLE_CSP,
	.name = KFSW_PARAM_TABLE_CSP_NAME,
	.description = "CSP counters and the route table",
	.definitions = csp_param_definitions,
	.count = ARRAY_SIZE(csp_param_definitions),
};
