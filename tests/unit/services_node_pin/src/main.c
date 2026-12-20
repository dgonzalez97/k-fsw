#include <errno.h>
#include <string.h>
#include <zephyr/ztest.h>
#include "command_retry.h"

static unsigned int calls;
static struct kfsw_command_retry_cache cache;
static int handler(const struct kfsw_command_arg *args, size_t count,
		   const struct kfsw_command_source *source, struct kfsw_command_result *result)
{
	ARG_UNUSED(args);
	ARG_UNUSED(count);
	ARG_UNUSED(source);
	calls++;
	result->status = KFSW_COMMAND_ACCEPTED;
	return 0;
}
static void *setup(void)
{
	static const enum kfsw_command_type types[] = {KFSW_COMMAND_TYPE_TEXT};
	static const struct kfsw_command_definition definitions[] = {
		{.id = 1,
		 .name = "protected",
		 .flags = KFSW_COMMAND_FLAG_PIN | KFSW_COMMAND_FLAG_IRREVERSIBLE,
		 .arg_count = 1,
		 .arg_types = types,
		 .handler = handler},
		{.id = 2,
		 .name = "other",
		 .flags = KFSW_COMMAND_FLAG_PIN | KFSW_COMMAND_FLAG_IRREVERSIBLE,
		 .arg_count = 1,
		 .arg_types = types,
		 .handler = handler},
	};
	static const struct kfsw_command_definition_set set = {definitions,
							       ARRAY_SIZE(definitions)};
	const struct kfsw_command_definition_set *sets[] = {&set};
	zassert_ok(kfsw_command_init(sets, 1));
	return NULL;
}
static int invoke(uint16_t id, const char *pin)
{
	struct kfsw_command_arg arg = {.type = KFSW_COMMAND_TYPE_TEXT, .value.text = pin};
	const struct kfsw_command_source source = {
		.node = 42, .via_csp = true, .interface = "UNKNOWN"};
	struct kfsw_command_result result;
	int rc = kfsw_command_invoke_id(id, pin != NULL ? &arg : NULL, pin != NULL ? 1 : 0, &source,
					&result);
	zassert_equal(result.status, rc == 0 ? KFSW_COMMAND_ACCEPTED
					     : (rc == -EBUSY    ? KFSW_COMMAND_BUSY
						: rc == -EINVAL ? KFSW_COMMAND_INVALID_ARGUMENT
								: KFSW_COMMAND_DENIED));
	zassert_is_null(strstr(result.detail, CONFIG_KFSW_NODE_PIN));
	return rc;
}
ZTEST(node_pin, test_correct_pin_is_independent_of_source_and_ingress)
{
	const uint16_t nodes[] = {1, 16, 42};
	const char *interfaces[] = {"CAN", "KISS", "UNKNOWN", NULL};
	struct kfsw_command_arg arg = {.type = KFSW_COMMAND_TYPE_TEXT,
				       .value.text = CONFIG_KFSW_NODE_PIN};
	struct kfsw_command_result result;
	k_sleep(K_MSEC(1010));
	for (size_t n = 0; n < ARRAY_SIZE(nodes); n++) {
		for (size_t i = 0; i < ARRAY_SIZE(interfaces); i++) {
			struct kfsw_command_source source = {
				.node = nodes[n], .interface = interfaces[i], .via_csp = true};
			zassert_ok(kfsw_command_invoke_id(1, &arg, 1, &source, &result));
			source.authenticated = true;
			zassert_ok(kfsw_command_invoke_id(1, &arg, 1, &source, &result));
		}
	}
	zassert_ok(kfsw_command_invoke("protected", &arg, 1, &result));
}

ZTEST(node_pin, test_sources_and_global_cooldown)
{
	k_sleep(K_MSEC(1010));
	unsigned int before = calls;
	zassert_ok(invoke(1, CONFIG_KFSW_NODE_PIN));
	zassert_equal(calls, before + 1);
	zassert_equal(invoke(1, "9999"), -EACCES);
	k_sleep(K_MSEC(600));
	zassert_equal(invoke(2, CONFIG_KFSW_NODE_PIN), -EBUSY);
	k_sleep(K_MSEC(410));
	zassert_ok(invoke(2, CONFIG_KFSW_NODE_PIN));
	zassert_equal(calls, before + 2);
}
ZTEST(node_pin, test_missing_malformed_and_leading_zero)
{
	const char *invalid[] = {"", "7", "00000", "abcd", "123x"};
	for (size_t i = 0; i < ARRAY_SIZE(invalid); i++) {
		k_sleep(K_MSEC(1010));
		zassert_equal(invoke(1, invalid[i]), -EACCES);
		zassert_equal(invoke(2, CONFIG_KFSW_NODE_PIN), -EBUSY);
	}
}
ZTEST(node_pin, test_prepare_does_not_authorize_effect_and_retry_is_cached)
{
	const struct kfsw_command_source source = {
		.node = 42, .via_csp = true, .interface = "LOOP"};
	struct kfsw_command_message request = {.version = 2,
					       .opcode = KFSW_COMMAND_OP_PREPARE,
					       .command_id = 1,
					       .request_id = 1,
					       .token = 123};
	struct kfsw_command_arg arg = {.type = KFSW_COMMAND_TYPE_TEXT,
				       .value.text = CONFIG_KFSW_NODE_PIN};
	struct kfsw_command_result result;
	uint64_t ticket;
	k_sleep(K_MSEC(1010));
	memset(&cache, 0, sizeof(cache));
	uint8_t payload[KFSW_COMMAND_MAX_PAYLOAD_SIZE];
	request.payload = payload;
	request.arg_count = 1;
	zassert_ok(
		kfsw_command_encode_args(&arg, 1, payload, sizeof(payload), &request.payload_size));
	unsigned int before = calls;
	kfsw_command_retry_dispatch(&cache, &source, &request, 456, 0, &ticket, &result);
	zassert_equal(result.status, KFSW_COMMAND_OK);
	zassert_equal(calls, before);
	zassert_equal(invoke(2, "9999"), -EACCES);
	request.opcode = KFSW_COMMAND_OP_EXECUTE;
	request.token = ticket;
	kfsw_command_retry_dispatch(&cache, &source, &request, 0, 1, &ticket, &result);
	zassert_true(kfsw_command_is_pin_cooldown(&result));
	zassert_equal(calls, before);
	k_sleep(K_MSEC(1010));
	kfsw_command_retry_dispatch(&cache, &source, &request, 0, 2, &ticket, &result);
	zassert_equal(result.status, KFSW_COMMAND_ACCEPTED);
	kfsw_command_retry_dispatch(&cache, &source, &request, 0, 2, &ticket, &result);
	zassert_equal(result.status, KFSW_COMMAND_ACCEPTED);
	zassert_equal(calls, before + 1);
}
static K_THREAD_STACK_DEFINE(other_stack, 2048);
static struct k_thread other_thread;
static int other_result;

static void other_entry(void *pin, void *unused_a, void *unused_b)
{
	ARG_UNUSED(unused_a);
	ARG_UNUSED(unused_b);
	other_result = invoke(1, pin);
}

static void invoke_from_other_thread(const char *pin)
{
	k_thread_create(&other_thread, other_stack, K_THREAD_STACK_SIZEOF(other_stack), other_entry,
			(void *)pin, NULL, NULL, 0, 0, K_NO_WAIT);
	zassert_ok(k_thread_join(&other_thread, K_SECONDS(2)));
}

ZTEST(node_pin, test_only_admitted_commands_intrude_on_shared_claim)
{
	struct kfsw_command_claim_state state;
	k_sleep(K_MSEC(1010));
	zassert_ok(kfsw_command_claim_acquire(KFSW_COMMAND_CLAIM_SHARED, "procedure"));
	invoke_from_other_thread("9999");
	zassert_equal(other_result, -EACCES);
	zassert_ok(kfsw_command_claim_get(&state));
	zassert_equal(state.intrusions, 0);
	k_sleep(K_MSEC(1010));
	invoke_from_other_thread(CONFIG_KFSW_NODE_PIN);
	zassert_ok(other_result);
	zassert_ok(kfsw_command_claim_get(&state));
	zassert_equal(state.intrusions, 1);
	zassert_ok(kfsw_command_claim_release());
}

ZTEST_SUITE(node_pin, NULL, setup, NULL, NULL, NULL);

ZTEST(node_pin, test_wrong_pin_count_and_cooldown_does_not_count_or_extend)
{
	k_sleep(K_MSEC(1010));
	uint32_t before = kfsw_authority_refusals();
	zassert_equal(invoke(1, "9999"), -EACCES);
	zassert_equal(kfsw_authority_refusals(), before + 1U);
	zassert_equal(invoke(2, "9999"), -EBUSY);
	zassert_equal(kfsw_authority_refusals(), before + 1U);
	zassert_equal(invoke(1, NULL), -EINVAL);
	k_sleep(K_MSEC(1010));
	zassert_ok(invoke(1, CONFIG_KFSW_NODE_PIN));
}
ZTEST(node_pin, test_mask_quoted_pin_and_preserve_arguments)
{
	char text[80];
	zassert_ok(kfsw_command_mask_line("protected '1234'", text, sizeof(text)));
	zassert_str_equal(text, "protected ****");
	zassert_ok(kfsw_command_mask_line("unknown 1234", text, sizeof(text)));
	zassert_str_equal(text, "unknown ****");
}
