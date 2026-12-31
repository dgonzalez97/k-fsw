#include <errno.h>
#include <string.h>
#include <zephyr/ztest.h>
#include <csp/csp.h>
#include <kfsw/comms/csp.h>
#include "command_admission.h"
#include "command_internal.h"

static csp_packet_t tx;
static csp_packet_t rx;
static unsigned int prepares;
static unsigned int executions;
static unsigned int lose_prepares;
static bool lose_execution;
static bool fail_connect;
static bool fail_allocation;
static bool pending;
static uint8_t response_status;
static uint32_t connect_timeout_ms;
static uint32_t read_timeout_ms;
static uint32_t timeout_after_connect;
static int32_t budget_ms;
static int32_t connect_ms;
static int32_t allocation_ms;
static int32_t read_ms;
static unsigned int closes;
static unsigned int unsent_frees;

static int32_t remaining_ms(struct kfsw_command_window *window, bool sent)
{
	ARG_UNUSED(window);
	zassert_equal(sent, executions != 0U);
	return budget_ms;
}

static struct kfsw_command_window window = {.remaining_ms = remaining_ms};

int __wrap_kfsw_csp_get_info(struct kfsw_csp_info *info)
{
	*info = (struct kfsw_csp_info){.address = 1U, .initialized = true, .router_running = true};
	return 0;
}

int __wrap_kfsw_command_retry_random(uint64_t *value)
{
	*value = 42U;
	return 0;
}

csp_conn_t *__wrap_csp_connect(uint8_t priority, uint16_t node, uint8_t port, uint32_t timeout,
			       uint32_t options)
{
	ARG_UNUSED(priority);
	ARG_UNUSED(port);
	ARG_UNUSED(options);
	zassert_equal(node, 2U);
	budget_ms -= connect_ms;
	connect_timeout_ms = timeout;
	if (timeout_after_connect != 0U) {
		zassert_ok(kfsw_command_set_timeout_ms(timeout_after_connect));
		timeout_after_connect = 0U;
	}
	return fail_connect ? NULL : (csp_conn_t *)&tx;
}

int __wrap_csp_close(csp_conn_t *connection)
{
	zassert_equal_ptr(connection, &tx);
	closes++;
	return 0;
}

csp_packet_t *__wrap_csp_buffer_get(size_t size)
{
	ARG_UNUSED(size);
	budget_ms -= allocation_ms;
	return fail_allocation ? NULL : &tx;
}

void __wrap_csp_buffer_free(void *packet)
{
	if (packet == &tx) {
		unsent_frees++;
		return;
	}
	zassert_equal_ptr(packet, &rx);
}

void __wrap_csp_send(csp_conn_t *connection, csp_packet_t *packet)
{
	struct kfsw_command_message request;
	zassert_equal_ptr(connection, &tx);
	zassert_equal_ptr(packet, &tx);
	zassert_ok(kfsw_command_protocol_decode(packet->data, packet->length, &request));
	struct kfsw_command_message reply = request;
	reply.arg_count = 0U;
	reply.payload_size = 0U;
	reply.payload = NULL;
	reply.status = response_status;
	pending = true;
	if (request.opcode == KFSW_COMMAND_OP_PREPARE) {
		prepares++;
		reply.opcode = KFSW_COMMAND_OP_TICKET;
		reply.status = KFSW_COMMAND_OK;
		reply.token = 123U;
		if (prepares <= lose_prepares) {
			pending = false;
		}
	} else {
		executions++;
		reply.opcode = KFSW_COMMAND_OP_RESULT;
		pending = !lose_execution;
	}
	size_t size;
	zassert_ok(kfsw_command_protocol_encode(rx.data, sizeof(rx.data), &reply, &size));
	rx.length = (uint16_t)size;
}

csp_packet_t *__wrap_csp_read(csp_conn_t *connection, uint32_t timeout)
{
	budget_ms -= read_ms;
	read_timeout_ms = timeout;
	zassert_equal_ptr(connection, &tx);
	if (!pending) {
		return NULL;
	}
	pending = false;
	return &rx;
}

static int handler(const struct kfsw_command_arg *args, size_t count,
		   const struct kfsw_command_source *source, struct kfsw_command_result *result)
{
	ARG_UNUSED(args);
	ARG_UNUSED(count);
	ARG_UNUSED(source);
	ARG_UNUSED(result);
	zassert_unreachable("remote request executed locally");
	return -EIO;
}

static const enum kfsw_command_type pin_types[] = {KFSW_COMMAND_TYPE_TEXT};
static const struct kfsw_command_arg pin = {.type = KFSW_COMMAND_TYPE_TEXT, .value.text = "1234"};

static void *setup(void)
{
	static const struct kfsw_command_definition commands[] = {
		{.id = 1U,
		 .name = "reboot",
		 .flags = KFSW_COMMAND_FLAG_IRREVERSIBLE | KFSW_COMMAND_FLAG_PIN,
		 .authority = KFSW_AUTHORITY_REBOOT,
		 .arg_count = 1U,
		 .arg_types = pin_types,
		 .handler = handler},
		{.id = 2U,
		 .name = "activate",
		 .flags = KFSW_COMMAND_FLAG_IRREVERSIBLE | KFSW_COMMAND_FLAG_PIN,
		 .authority = KFSW_AUTHORITY_ACTIVATION,
		 .arg_count = 1U,
		 .arg_types = pin_types,
		 .handler = handler},
		{.id = 3U, .name = "read", .handler = handler},
	};
	static const struct kfsw_command_definition_set definitions = {commands,
								       ARRAY_SIZE(commands)};
	const struct kfsw_command_definition_set *sets[] = {&definitions};
	zassert_ok(kfsw_command_init(sets, ARRAY_SIZE(sets)));
	return NULL;
}

static void before(void *unused)
{
	ARG_UNUSED(unused);
	prepares = 0U;
	executions = 0U;
	lose_prepares = 0U;
	lose_execution = false;
	fail_connect = false;
	fail_allocation = false;
	pending = false;
	response_status = KFSW_COMMAND_ACCEPTED;
	connect_timeout_ms = 0U;
	read_timeout_ms = 0U;
	timeout_after_connect = 0U;
	budget_ms = 100;
	connect_ms = 0;
	allocation_ms = 0;
	read_ms = 0;
	closes = 0U;
	unsent_frees = 0U;
}

ZTEST(command_client, test_expiry_before_legacy_send_releases_the_packet_and_connection)
{
	struct kfsw_command_result result;

	connect_ms = 101;
	zassert_equal(
		kfsw_command_invoke_remote_window(2U, "reboot", NULL, 0U, false, &result, &window),
		-ETIME);
	zassert_equal(connect_timeout_ms, 100U);
	zassert_equal(executions, 0U);
	zassert_equal(closes, 1U);
	zassert_equal(unsent_frees, 1U);
	zassert_equal(result.status, KFSW_COMMAND_UNAVAILABLE);
}

ZTEST(command_client, test_expiry_during_the_last_failed_prepare_connection)
{
	struct kfsw_command_result result;

	fail_connect = true;
	connect_ms = 34;
	zassert_equal(
		kfsw_command_invoke_remote_window(2U, "read", NULL, 0U, true, &result, &window),
		-ETIME);
	zassert_equal(connect_timeout_ms, 32U);
	zassert_equal(closes, 0U);
	zassert_equal(prepares, 0U);
	zassert_equal(executions, 0U);
	zassert_equal(result.status, KFSW_COMMAND_UNAVAILABLE);
}

ZTEST(command_client, test_failed_allocation_reports_expiry_only_after_the_deadline)
{
	struct kfsw_command_result result;

	fail_allocation = true;
	allocation_ms = 100;
	zassert_equal(
		kfsw_command_invoke_remote_window(2U, "reboot", NULL, 0U, false, &result, &window),
		-ENOMEM);
	zassert_equal(closes, 1U);
	budget_ms = 100;
	allocation_ms = 101;
	zassert_equal(
		kfsw_command_invoke_remote_window(2U, "reboot", NULL, 0U, false, &result, &window),
		-ETIME);
	zassert_equal(closes, 2U);
	zassert_equal(unsent_frees, 0U);
	zassert_equal(executions, 0U);
	zassert_equal(result.status, KFSW_COMMAND_UNAVAILABLE);
}

ZTEST(command_client, test_late_ticket_cannot_authorize_execution)
{
	struct kfsw_command_result result;

	read_ms = 101;
	zassert_equal(
		kfsw_command_invoke_remote_window(2U, "reboot", NULL, 0U, true, &result, &window),
		-ETIME);
	zassert_equal(prepares, 1U);
	zassert_equal(executions, 0U);
	zassert_equal(read_timeout_ms, 100U);
	zassert_equal(result.status, KFSW_COMMAND_UNAVAILABLE);
}

ZTEST(command_client, test_prepare_retries_share_the_remaining_budget)
{
	struct kfsw_command_result result;

	lose_prepares = 3U;
	read_ms = 60;
	zassert_equal(
		kfsw_command_invoke_remote_window(2U, "read", NULL, 0U, true, &result, &window),
		-ETIME);
	zassert_equal(prepares, 2U);
	zassert_equal(executions, 0U);
	zassert_equal(connect_timeout_ms, 40U);
	zassert_equal(read_timeout_ms, 40U);
	zassert_equal(closes, 2U);
}

ZTEST(command_client, test_execution_at_the_limit_keeps_its_late_reply)
{
	struct kfsw_command_result result;

	read_ms = 100;
	zassert_ok(
		kfsw_command_invoke_remote_window(2U, "reboot", NULL, 0U, true, &result, &window));
	zassert_equal(connect_timeout_ms, 0U);
	zassert_equal(read_timeout_ms, kfsw_command_get_timeout_ms());
	zassert_equal(executions, 1U);
	zassert_equal(result.status, KFSW_COMMAND_ACCEPTED);
	zassert_equal(result.ticket, 123U);
}

ZTEST(command_client, test_missing_irreversible_reply_after_expiry_stays_unknown)
{
	struct kfsw_command_result result;

	read_ms = 60;
	lose_execution = true;
	zassert_equal(
		kfsw_command_invoke_remote_window(2U, "reboot", NULL, 0U, true, &result, &window),
		-ETIMEDOUT);
	zassert_equal(executions, 1U);
	zassert_equal(result.status, KFSW_COMMAND_OUTCOME_UNKNOWN);
	zassert_equal(result.ticket, 123U);
}

ZTEST(command_client, test_expiry_stops_retries_without_erasing_the_first_execution)
{
	struct kfsw_command_result result;

	read_ms = 60;
	lose_execution = true;
	zassert_equal(
		kfsw_command_invoke_remote_window(2U, "read", NULL, 0U, true, &result, &window),
		-ETIMEDOUT);
	zassert_equal(executions, 1U);
	zassert_equal(result.status, KFSW_COMMAND_UNAVAILABLE);
	zassert_equal(result.ticket, 123U);
}

ZTEST(command_client, test_timeout_change_applies_to_the_next_invocation)
{
	struct kfsw_command_result result;
	uint32_t initial = kfsw_command_get_timeout_ms();

	zassert_ok(kfsw_command_set_timeout_ms(KFSW_COMMAND_TIMEOUT_MIN_MS));
	timeout_after_connect = KFSW_COMMAND_TIMEOUT_MAX_MS;
	lose_prepares = 1U;
	zassert_ok(kfsw_command_invoke_remote_retry(2U, "read", NULL, 0U, &result));
	zassert_equal(prepares, 2U);
	zassert_equal(executions, 1U);
	zassert_equal(connect_timeout_ms, KFSW_COMMAND_TIMEOUT_MIN_MS);
	zassert_equal(read_timeout_ms, KFSW_COMMAND_TIMEOUT_MIN_MS);

	zassert_equal(kfsw_command_set_timeout_ms(KFSW_COMMAND_TIMEOUT_MAX_MS + 1U), -ERANGE);
	zassert_equal(kfsw_command_get_timeout_ms(), KFSW_COMMAND_TIMEOUT_MAX_MS);
	zassert_ok(kfsw_command_invoke_remote(2U, "read", NULL, 0U, &result));
	zassert_equal(connect_timeout_ms, KFSW_COMMAND_TIMEOUT_MAX_MS);
	zassert_equal(read_timeout_ms, KFSW_COMMAND_TIMEOUT_MAX_MS);
	zassert_ok(kfsw_command_set_timeout_ms(initial));
}

ZTEST(command_client, test_lost_irreversible_reply_is_unknown_and_sent_once)
{
	const char *names[] = {"reboot", "activate"};
	for (size_t i = 0U; i < ARRAY_SIZE(names); i++) {
		struct kfsw_command_result result;
		executions = 0U;
		lose_execution = true;
		zassert_equal(kfsw_command_invoke_remote_retry(2U, names[i], &pin, 1U, &result),
			      -ETIMEDOUT);
		zassert_equal(executions, 1U);
		zassert_equal(result.status, KFSW_COMMAND_OUTCOME_UNKNOWN);
		zassert_not_equal(result.request_id, 0U);
		zassert_equal(result.ticket, 123U);
	}
}

ZTEST(command_client, test_prepare_retries_then_reports_accepted_with_identity)
{
	struct kfsw_command_result result;
	lose_prepares = 2U;
	zassert_ok(kfsw_command_invoke_remote_retry(2U, "reboot", &pin, 1U, &result));
	zassert_equal(prepares, 3U);
	zassert_equal(executions, 1U);
	zassert_equal(result.status, KFSW_COMMAND_ACCEPTED);
	zassert_equal(result.ticket, 123U);
}

ZTEST(command_client, test_pre_send_failure_does_not_claim_unknown_effect)
{
	struct kfsw_command_result result;
	fail_connect = true;
	zassert_equal(kfsw_command_invoke_remote(2U, "reboot", &pin, 1U, &result), -ECONNREFUSED);
	zassert_equal(executions, 0U);
	zassert_equal(result.status, KFSW_COMMAND_UNAVAILABLE);
}

ZTEST(command_client, test_legacy_lost_reboot_reply_is_unknown)
{
	struct kfsw_command_result result;
	lose_execution = true;
	zassert_equal(kfsw_command_invoke_remote(2U, "reboot", &pin, 1U, &result), -ETIMEDOUT);
	zassert_equal(executions, 1U);
	zassert_equal(result.status, KFSW_COMMAND_OUTCOME_UNKNOWN);
	zassert_equal(result.ticket, 0U);
}

ZTEST(command_client, test_completed_failed_and_unknown_responses_are_preserved)
{
	const uint8_t statuses[] = {KFSW_COMMAND_OK, KFSW_COMMAND_FAILED,
				    KFSW_COMMAND_OUTCOME_UNKNOWN};
	for (size_t i = 0U; i < ARRAY_SIZE(statuses); i++) {
		struct kfsw_command_result result;
		response_status = statuses[i];
		zassert_ok(kfsw_command_invoke_remote_retry(2U, "activate", &pin, 1U, &result));
		zassert_equal(result.status, statuses[i]);
	}
	zassert_equal(executions, 3U);
}

ZTEST(command_client, test_reversible_execution_retains_ticket_retries)
{
	struct kfsw_command_result result;
	lose_execution = true;
	zassert_equal(kfsw_command_invoke_remote_retry(2U, "read", NULL, 0U, &result), -ETIMEDOUT);
	zassert_equal(executions, 3U);
	/* The ticket was granted, which must not read as the command's own success. */
	zassert_equal(result.status, KFSW_COMMAND_UNAVAILABLE);
}

ZTEST_SUITE(command_client, NULL, setup, before, NULL, NULL);
