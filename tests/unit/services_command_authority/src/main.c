#include <errno.h>
#include <string.h>
#include <zephyr/ztest.h>
#include <kfsw/services/event.h>
#include <kfsw/services/log_history.h>
#include <zephyr/sys/byteorder.h>
#include "command_internal.h"
#include "command_retry.h"

static unsigned int calls;
static enum kfsw_command_status handler_status;
static struct kfsw_command_retry_cache cache;

static int handler(const struct kfsw_command_arg *args, size_t count,
		   const struct kfsw_command_source *source, struct kfsw_command_result *result)
{
	ARG_UNUSED(args);
	ARG_UNUSED(count);
	ARG_UNUSED(source);
	calls++;
	result->status = handler_status;
	return handler_status == KFSW_COMMAND_FAILED ? -EIO : 0;
}

static const enum kfsw_command_type pin_types[] = {KFSW_COMMAND_TYPE_TEXT};

static void *setup(void)
{
	static const struct kfsw_command_definition commands[] = {
		{.id = 1,
		 .name = "first",
		 .flags = KFSW_COMMAND_FLAG_IRREVERSIBLE,
		 .authority = KFSW_AUTHORITY_ACTIVATION,
		 .handler = handler},
		{.id = 2,
		 .name = "activate",
		 .flags = KFSW_COMMAND_FLAG_IRREVERSIBLE,
		 .authority = KFSW_AUTHORITY_ACTIVATION,
		 .handler = handler},
		{.id = 3,
		 .name = "adopt",
		 .flags = KFSW_COMMAND_FLAG_IRREVERSIBLE,
		 .authority = KFSW_AUTHORITY_TABLE,
		 .handler = handler},
		{.id = 4,
		 .name = "other",
		 .flags = KFSW_COMMAND_FLAG_IRREVERSIBLE,
		 .handler = handler},
		{.id = 5,
		 .name = "reboot",
		 .flags = KFSW_COMMAND_FLAG_IRREVERSIBLE | KFSW_COMMAND_FLAG_PIN,
		 .authority = KFSW_AUTHORITY_REBOOT,
		 .arg_count = 1U,
		 .arg_types = pin_types,
		 .handler = handler},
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
	calls = 0U;
	handler_status = KFSW_COMMAND_OK;
	memset(&cache, 0, sizeof(cache));
	kfsw_event_clear();
}

ZTEST(command_authority, test_each_default_ingress_and_class)
{
	const struct kfsw_command_source origins[] = {
		{.shell = true},
		{.node = CONFIG_KFSW_AUTHORITY_GROUND_NODE, .via_csp = true, .interface = "CAN"},
		{.node = CONFIG_KFSW_AUTHORITY_GROUND_NODE, .via_csp = true, .interface = "KISS"},
		{.node = CONFIG_KFSW_AUTHORITY_GROUND_NODE, .via_csp = true, .interface = "ZMQ"},
		{.node = CONFIG_KFSW_AUTHORITY_OBC_NODE, .via_csp = true, .interface = "CAN"},
	};
	struct kfsw_command_result result;
	for (uint16_t id = 1U; id <= 4U; id++) {
		for (size_t i = 0U; i < ARRAY_SIZE(origins); i++) {
			zassert_ok(kfsw_command_invoke_id(id, NULL, 0U, &origins[i], &result));
			zassert_equal(result.status, KFSW_COMMAND_OK);
		}
	}
	zassert_equal(calls, 20U);
}

ZTEST(command_authority, test_authentication_address_shell_and_authority_are_separate)
{
	struct kfsw_command_source source = {.node = CONFIG_KFSW_AUTHORITY_GROUND_NODE,
					     .via_csp = true,
					     .authenticated = true,
					     .interface = "LOOP"};
	struct kfsw_command_result result;
	uint32_t previous = kfsw_authority_refusals();
	for (uint16_t id = 1U; id <= 4U; id++) {
		source.interface = "LOOP";
		source.node = CONFIG_KFSW_AUTHORITY_GROUND_NODE;
		zassert_equal(kfsw_command_invoke_id(id, NULL, 0U, &source, &result), -EACCES);
		zassert_equal(result.status, KFSW_COMMAND_DENIED);
		source.interface = "KISS";
		source.node = CONFIG_KFSW_AUTHORITY_OBC_NODE;
		zassert_equal(kfsw_command_invoke_id(id, NULL, 0U, &source, &result), -EACCES);
		source.node = 31U;
		source.interface = "CAN";
		zassert_equal(kfsw_command_invoke_id(id, NULL, 0U, &source, &result), -EACCES);
		source.interface = NULL;
		zassert_equal(kfsw_command_invoke_id(id, NULL, 0U, &source, &result), -EACCES);
		zassert_equal(kfsw_command_invoke_id(id, NULL, 0U, NULL, &result), -EACCES);
	}
	zassert_equal(calls, 0U);
	zassert_equal(kfsw_authority_refusals() - previous, 20U);
	struct kfsw_event_record event;
	zassert_ok(kfsw_event_get(1U, &event));
	zassert_equal(event.source, KFSW_EVENT_SOURCE_COMMAND);
	zassert_equal(event.id, KFSW_EVENT_COMMAND_AUTHORITY_REFUSED);
	source = (struct kfsw_command_source){
		.shell = true, .via_csp = true, .node = 16U, .interface = "LOOP"};
	zassert_equal(kfsw_command_invoke_id(1U, NULL, 0U, &source, &result), -EACCES);
	source = (struct kfsw_command_source){.shell = true};
	zassert_ok(kfsw_command_invoke_id(1U, NULL, 0U, &source, &result));
	source = (struct kfsw_command_source){.node = 16U, .via_csp = true, .interface = "KISS"};
	zassert_ok(kfsw_command_invoke_id(1U, NULL, 0U, &source, &result));
	source.authenticated = true;
	zassert_ok(kfsw_command_invoke_id(1U, NULL, 0U, &source, &result));
}

ZTEST(command_authority, test_procedure_is_not_debug_shell)
{
	struct kfsw_command_result result;
	zassert_equal(kfsw_command_invoke("first", NULL, 0U, &result), -EACCES);
	/* Nor does the PIN help a procedure. */
	const struct kfsw_command_arg pin = {.type = KFSW_COMMAND_TYPE_TEXT, .value.text = "1234"};
	zassert_equal(kfsw_command_invoke("reboot", &pin, 1U, &result), -EACCES);
	zassert_equal(result.status, KFSW_COMMAND_DENIED);
	zassert_equal(calls, 0U);
}

ZTEST(command_authority, test_pin_command_runs_for_any_node_with_the_pin)
{
	const struct kfsw_command_source sources[] = {
		{.node = 17U, .via_csp = true, .interface = "CAN"},
		{.node = 99U, .via_csp = true, .interface = "KISS"},
		{.shell = true},
	};
	struct kfsw_command_arg pin = {.type = KFSW_COMMAND_TYPE_TEXT};
	struct kfsw_command_result result;
	for (size_t i = 0U; i < ARRAY_SIZE(sources); i++) {
		pin.value.text = "0001";
		zassert_equal(kfsw_command_invoke_id(5U, &pin, 1U, &sources[i], &result), -EACCES);
		zassert_equal(result.status, KFSW_COMMAND_DENIED);
		zassert_str_equal(result.detail, "wrong pin");
		zassert_equal(calls, i);
		pin.value.text = "1234";
		zassert_ok(kfsw_command_invoke_id(5U, &pin, 1U, &sources[i], &result));
		zassert_equal(calls, i + 1U);
	}
	zassert_equal(kfsw_command_invoke_id(5U, NULL, 0U, &sources[0], &result), -EINVAL);
}

ZTEST(command_authority, test_wrong_pin_gets_no_ticket_and_the_right_one_runs_once)
{
	const struct kfsw_command_source source = {
		.node = 17U, .via_csp = true, .interface = "CAN"};
	const char *const pins[] = {NULL, "0001", "1234"};
	for (size_t i = 0U; i < ARRAY_SIZE(pins); i++) {
		const struct kfsw_command_arg pin = {.type = KFSW_COMMAND_TYPE_TEXT,
						     .value.text = pins[i]};
		struct kfsw_command_message request = {.version = 2U,
						       .opcode = KFSW_COMMAND_OP_PREPARE,
						       .command_id = 5U,
						       .request_id = 5U,
						       .token = 10U};
		struct kfsw_command_result result;
		uint8_t payload[16];
		uint64_t ticket;
		if (pins[i] != NULL) {
			request.arg_count = 1U;
			zassert_ok(kfsw_command_encode_args(&pin, 1U, payload, sizeof(payload),
							    &request.payload_size));
			request.payload = payload;
		}
		kfsw_command_retry_dispatch(&cache, &source, &request, 100U, 0, &ticket, &result);
		if (i < 2U) {
			zassert_equal(result.status, KFSW_COMMAND_DENIED);
			zassert_equal(cache.entries[0].ticket, 0U, "a refused sender got a ticket");
			continue;
		}
		zassert_equal(result.status, KFSW_COMMAND_OK);
		request.opcode = KFSW_COMMAND_OP_EXECUTE;
		request.token = ticket;
		kfsw_command_retry_dispatch(&cache, &source, &request, 0U, 1, &ticket, &result);
		zassert_equal(result.status, KFSW_COMMAND_OK);
		kfsw_command_retry_dispatch(&cache, &source, &request, 0U, 2, &ticket, &result);
		zassert_equal(calls, 1U, "a repeated request ran again");
	}
}

ZTEST(command_authority, test_counter_is_appended_without_moving_old_parameters)
{
	const struct kfsw_param_definition_set *set = &kfsw_command_param_definitions;
	const uint16_t offsets[] = {0, 4, 8, 12, 16, 24, 28};
	zassert_equal(set->count, ARRAY_SIZE(offsets));
	for (size_t i = 0U; i < set->count; i++) {
		zassert_equal(set->definitions[i].offset, offsets[i]);
	}
	const struct kfsw_param_definition *counter = &set->definitions[set->count - 1U];
	uint32_t value = 0U;
	counter->sample(&value);
	zassert_equal(value, kfsw_authority_refusals());
}

ZTEST(command_authority, test_outcomes_and_interruption_never_repeat_effect)
{
	struct kfsw_command_source source = {.node = 16U, .via_csp = true, .interface = "KISS"};
	for (uint16_t id = 1U; id <= 2U; id++) {
		struct kfsw_command_message request = {.version = 2U,
						       .opcode = KFSW_COMMAND_OP_PREPARE,
						       .command_id = id,
						       .request_id = id,
						       .token = 10U};
		struct kfsw_command_result result;
		uint64_t ticket;
		memset(&cache, 0, sizeof(cache));
		kfsw_command_retry_dispatch(&cache, &source, &request, 100U, 0, &ticket, &result);
		zassert_equal(result.status, KFSW_COMMAND_OK);
		request.opcode = KFSW_COMMAND_OP_EXECUTE;
		request.token = ticket;
		handler_status = KFSW_COMMAND_ACCEPTED;
		unsigned int previous = calls;
		kfsw_command_retry_dispatch(&cache, &source, &request, 0U, 1, &ticket, &result);
		zassert_equal(result.status, KFSW_COMMAND_ACCEPTED);
		zassert_equal(calls, previous + 1U);
		source.interface = "LOOP";
		kfsw_command_retry_dispatch(&cache, &source, &request, 0U, 2, &ticket, &result);
		zassert_equal(result.status, KFSW_COMMAND_DENIED);
		source.interface = "KISS";
		cache.entries[0].complete = false;
		kfsw_command_retry_dispatch(&cache, &source, &request, 0U, 3, &ticket, &result);
		zassert_equal(result.status, KFSW_COMMAND_OUTCOME_UNKNOWN);
		memset(&cache, 0, sizeof(cache));
		kfsw_command_retry_dispatch(&cache, &source, &request, 0U, 4, &ticket, &result);
		zassert_equal(result.status, KFSW_COMMAND_OUTCOME_UNKNOWN);
		zassert_equal(calls, previous + 1U);
		handler_status = KFSW_COMMAND_FAILED;
		zassert_equal(kfsw_command_invoke_id(id, NULL, 0U, &source, &result), -EIO);
		zassert_equal(result.status, KFSW_COMMAND_FAILED);
		handler_status = KFSW_COMMAND_OK;
		zassert_ok(kfsw_command_invoke_id(id, NULL, 0U, &source, &result));
		zassert_equal(result.status, KFSW_COMMAND_OK);
	}
}

ZTEST(command_authority, test_refusal_event_and_log_preserve_ingress_facts)
{
	const struct kfsw_command_source source = {
		.node = 16U, .via_csp = true, .authenticated = true, .interface = "LOOP"};
	struct kfsw_command_result result;
	zassert_equal(kfsw_command_invoke_id(1U, NULL, 0U, &source, &result), -EACCES);
	struct kfsw_event_record event;
	zassert_ok(kfsw_event_get(1U, &event));
	zassert_equal(event.id, KFSW_EVENT_COMMAND_AUTHORITY_REFUSED);
	zassert_equal(sys_get_be16(event.payload), 1U);
	zassert_equal(sys_get_be16(event.payload + 2), 16U);
	zassert_equal(event.payload[5], KFSW_AUTHORITY_ACTIVATION);
	zassert_equal(event.payload[6], 3U);
	zassert_mem_equal(event.payload + 7, "LOOP", 4U);
	struct kfsw_log_history_window window;
	struct kfsw_log_record log;
	zassert_ok(kfsw_log_history_window(1U, &window));
	zassert_equal(window.count, 1U);
	zassert_ok(kfsw_log_history_get(window.sequences[0], &log));
	zassert_not_null(
		strstr(log.text, "Authority refused class 2 command 1 node 16 ingress LOOP"));
	zassert_equal(log.module, KFSW_LOG_MODULE_COMMAND);
	zassert_equal(calls, 0U);
}

/* Logs are readable without a PIN, so a scheduled line must not show one. */
ZTEST(command_authority, test_log_length_leaves_a_pin_out)
{
	zassert_equal(kfsw_command_log_length("reboot 1234"), 6);
	zassert_equal(kfsw_command_log_length("  reboot\t1234"), 8);
	zassert_equal(kfsw_command_log_length("elsewhere 1234"), 9,
		      "an unknown command may take a PIN on its own node");
	zassert_equal(kfsw_command_log_length("reboo 1234"), 5);
	zassert_equal(kfsw_command_log_length("other 7 on"), 10);
	zassert_equal(kfsw_command_log_length(""), 0);
}

ZTEST_SUITE(command_authority, NULL, setup, before, NULL, NULL);
