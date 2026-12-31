/*
 * Housekeeping collection from a remote node, with the remote reads faked: no
 * reply, a missing parameter, and a failed read.
 */

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <zephyr/sys/byteorder.h>

#include <zephyr/fff.h>
#include <zephyr/ztest.h>

#include <kfsw/comms/csp.h>
#include <kfsw/services/hk.h>
#include <kfsw/services/parameter.h>

DEFINE_FFF_GLOBALS;

#define REMOTE_NODE 42U
#define REPORT_ID 0U
#define FIRST_ID KFSW_PARAM_ID(20U, 0U)
#define SECOND_ID KFSW_PARAM_ID(20U, 4U)

FAKE_VALUE_FUNC(int, __wrap_kfsw_param_remote_visit_table_until, uint16_t, uint8_t,
		kfsw_param_visitor_t, void *, int64_t);
// codechecker_false_positive [bugprone-sizeof-expression] fff records pointer arguments by value.
FAKE_VALUE_FUNC(int, __wrap_kfsw_param_remote_get_many_until, uint16_t, const char *const *, size_t,
		struct kfsw_param_value *, int64_t);

/* What the next visit fake offers, and what the next read hands back. */
static uint16_t offered_ids[17];
static char offered_names[17][16];
static size_t offered_count;
static enum kfsw_param_type offered_type = KFSW_PARAM_U32;
static uint32_t handed_values[17];

static int offer_parameters(uint16_t node, uint8_t table, kfsw_param_visitor_t visitor,
			    void *context, int64_t deadline)
{
	ARG_UNUSED(deadline);
	for (size_t index = 0U; index < offered_count; index++) {
		char *name = offered_names[index];
		struct kfsw_param_info info = {
			.node = node,
			.id = offered_ids[index],
			.table = (uint8_t)(offered_ids[index] >> 8),
			.offset = (uint8_t)offered_ids[index],
			.array_size = 1U,
			.type = offered_type,
			.name = name,
		};

		if (info.table != table) {
			continue;
		}
		(void)snprintf(name, sizeof(offered_names[index]), "remote%u", (unsigned int)index);
		if (!visitor(&info, context)) {
			break;
		}
	}
	return 0;
}

static int hand_values(uint16_t node, const char *const *names, size_t count,
		       struct kfsw_param_value *values, int64_t deadline)
{
	ARG_UNUSED(deadline);
	ARG_UNUSED(node);
	for (size_t index = 0U; index < count; index++) {
		size_t source = strtoul(names[index] + 6, NULL, 10);

		zassert_true(source < offered_count);
		values[index].type = KFSW_PARAM_U32;
		values[index].size = sizeof(uint32_t);
		values[index].scalar.u32 = handed_values[source];
	}
	return 0;
}

static void define_report(size_t entry_count)
{
	const struct kfsw_hk_entry entries[] = {
		{.node = REMOTE_NODE, .param_id = FIRST_ID},
		{.node = REMOTE_NODE, .param_id = SECOND_ID},
	};

	/* Defining a remote entry needs the node's descriptors. The fakes are
	 * cleared afterwards so each test sets what happens at collection.
	 */
	offered_ids[0] = FIRST_ID;
	offered_ids[1] = SECOND_ID;
	offered_count = 2U;
	__wrap_kfsw_param_remote_visit_table_until_fake.custom_fake = offer_parameters;

	zassert_ok(kfsw_hk_define(REPORT_ID, entries, entry_count));

	RESET_FAKE(__wrap_kfsw_param_remote_visit_table_until);
	FFF_RESET_HISTORY();
	memset(offered_ids, 0, sizeof(offered_ids));
	offered_count = 0U;
}

static void reset_fakes(void *fixture)
{
	ARG_UNUSED(fixture);

	RESET_FAKE(__wrap_kfsw_param_remote_visit_table_until);
	RESET_FAKE(__wrap_kfsw_param_remote_get_many_until);
	FFF_RESET_HISTORY();

	memset(offered_ids, 0, sizeof(offered_ids));
	memset(handed_values, 0, sizeof(handed_values));
	offered_count = 0U;
	offered_type = KFSW_PARAM_U32;

	(void)kfsw_hk_clear(REPORT_ID);
	zassert_ok(kfsw_hk_init());
}

ZTEST_SUITE(services_hk_remote, NULL, NULL, reset_fakes, NULL, NULL);

ZTEST(services_hk_remote, test_interleaved_tables_share_one_deadline_and_keep_sample_order)
{
	const struct kfsw_hk_entry entries[] = {
		{.node = REMOTE_NODE, .param_id = FIRST_ID},
		{.node = REMOTE_NODE, .param_id = KFSW_PARAM_ID(21U, 0U)},
		{.node = REMOTE_NODE, .param_id = SECOND_ID},
	};
	struct kfsw_hk_sample sample;

	offered_count = ARRAY_SIZE(entries);
	for (size_t i = 0U; i < offered_count; i++) {
		offered_ids[i] = entries[i].param_id;
		handed_values[i] = 100U + i;
	}
	__wrap_kfsw_param_remote_visit_table_until_fake.custom_fake = offer_parameters;
	__wrap_kfsw_param_remote_get_many_until_fake.custom_fake = hand_values;
	zassert_ok(kfsw_hk_define(REPORT_ID, entries, ARRAY_SIZE(entries)));
	zassert_equal(__wrap_kfsw_param_remote_visit_table_until_fake.call_count, 2U);
	zassert_equal(__wrap_kfsw_param_remote_visit_table_until_fake.arg4_history[0],
		      __wrap_kfsw_param_remote_visit_table_until_fake.arg4_history[1]);
	zassert_ok(kfsw_hk_collect(REPORT_ID));
	zassert_ok(kfsw_hk_get(REPORT_ID, 0U, &sample));
	zassert_equal(sample.flags & KFSW_HK_FLAG_INCOMPLETE, 0U);
	zassert_equal(__wrap_kfsw_param_remote_visit_table_until_fake.call_count, 4U);
	zassert_equal(__wrap_kfsw_param_remote_get_many_until_fake.call_count, 2U);
	for (size_t i = 0U; i < 2U; i++) {
		zassert_equal(__wrap_kfsw_param_remote_visit_table_until_fake.arg1_history[i + 2U],
			      20U + i);
		zassert_equal(__wrap_kfsw_param_remote_visit_table_until_fake.arg4_history[i + 2U],
			      __wrap_kfsw_param_remote_get_many_until_fake.arg4_history[0]);
		zassert_equal(__wrap_kfsw_param_remote_get_many_until_fake.arg4_history[i],
			      __wrap_kfsw_param_remote_get_many_until_fake.arg4_history[0]);
	}
	for (size_t i = 0U; i < offered_count; i++) {
		zassert_equal(sys_get_be32(&sample.data[KFSW_HK_HEADER_SIZE + i * 4U]),
			      handed_values[i]);
	}
}

static int widened_values(uint16_t node, const char *const *names, size_t count,
			  struct kfsw_param_value *values, int64_t deadline)
{
	int result = hand_values(node, names, count, values, deadline);

	values[0].type = KFSW_PARAM_U64;
	values[0].size = sizeof(uint64_t);
	values[0].scalar.u64 = UINT64_MAX;
	return result;
}

ZTEST(services_hk_remote, test_width_change_during_read_leaves_the_slot_empty)
{
	struct kfsw_hk_sample sample;

	define_report(2U);
	offered_ids[0] = FIRST_ID;
	offered_ids[1] = SECOND_ID;
	offered_count = 2U;
	handed_values[1] = 42U;
	__wrap_kfsw_param_remote_visit_table_until_fake.custom_fake = offer_parameters;
	__wrap_kfsw_param_remote_get_many_until_fake.custom_fake = widened_values;
	zassert_ok(kfsw_hk_collect(REPORT_ID));
	zassert_ok(kfsw_hk_get(REPORT_ID, 0U, &sample));
	zassert_true(sample.flags & KFSW_HK_FLAG_INCOMPLETE);
	zassert_equal(sys_get_be32(&sample.data[KFSW_HK_HEADER_SIZE]), 0U);
	zassert_equal(sys_get_be32(&sample.data[KFSW_HK_HEADER_SIZE + 4U]), 42U);
}

ZTEST(services_hk_remote, test_silent_node_fails_every_entry_it_owed)
{
	struct kfsw_hk_stats before;
	struct kfsw_hk_stats after;

	define_report(2U);
	kfsw_hk_get_stats(&before);

	__wrap_kfsw_param_remote_visit_table_until_fake.return_val = -ETIMEDOUT;

	(void)kfsw_hk_collect(REPORT_ID);

	kfsw_hk_get_stats(&after);
	zassert_equal(__wrap_kfsw_param_remote_visit_table_until_fake.call_count, 1U,
		      "the node should be asked once");
	zassert_equal(__wrap_kfsw_param_remote_get_many_until_fake.call_count, 0U,
		      "nothing should be read from a node that did not answer");
	zassert_equal(after.entries_failed - before.entries_failed, 2U,
		      "both entries the report owed should count as failed");
}

ZTEST(services_hk_remote, test_own_address_is_read_locally)
{
	const struct kfsw_hk_entry entry = {.node = CONFIG_KFSW_CSP_ADDRESS, .param_id = FIRST_ID};
	struct kfsw_hk_entry stored;
	size_t count = 1U;

	zassert_ok(kfsw_csp_init());
	/* Nothing local carries that ID, so the define fails, but no node is asked. */
	zassert_not_ok(kfsw_hk_define(REPORT_ID, &entry, 1U));
	zassert_equal(__wrap_kfsw_param_remote_visit_table_until_fake.call_count, 0U);

	define_report(1U);
	zassert_ok(kfsw_hk_get_definition(REPORT_ID, &stored, &count));
	zassert_equal(stored.node, REMOTE_NODE);
}

ZTEST(services_hk_remote, test_node_that_answers_carries_its_values_into_the_sample)
{
	struct kfsw_hk_sample sample;

	define_report(2U);

	offered_ids[0] = FIRST_ID;
	offered_ids[1] = SECOND_ID;
	offered_count = 2U;
	handed_values[0] = 0xA1B2C3D4U;
	handed_values[1] = 0x0000BEEFU;

	__wrap_kfsw_param_remote_visit_table_until_fake.custom_fake = offer_parameters;
	__wrap_kfsw_param_remote_get_many_until_fake.custom_fake = hand_values;

	zassert_ok(kfsw_hk_collect(REPORT_ID));
	zassert_ok(kfsw_hk_get(REPORT_ID, 0U, &sample));

	zassert_equal(__wrap_kfsw_param_remote_get_many_until_fake.call_count, 1U,
		      "two values within one window should cost one exchange");
	zassert_equal(__wrap_kfsw_param_remote_get_many_until_fake.arg0_val, REMOTE_NODE,
		      "the read should be addressed to the node the entry named");
	zassert_equal(sample.flags & KFSW_HK_FLAG_INCOMPLETE, 0U,
		      "a sample with every value present is complete");
}

ZTEST(services_hk_remote, test_node_short_of_values_leaves_the_sample_incomplete)
{
	struct kfsw_hk_sample sample;
	struct kfsw_hk_stats before;
	struct kfsw_hk_stats after;

	define_report(2U);
	kfsw_hk_get_stats(&before);

	/* The node lists one of the two parameters the report asked of it. */
	offered_ids[0] = FIRST_ID;
	offered_count = 1U;
	handed_values[0] = 0x11223344U;

	__wrap_kfsw_param_remote_visit_table_until_fake.custom_fake = offer_parameters;
	__wrap_kfsw_param_remote_get_many_until_fake.custom_fake = hand_values;

	/* A partial sample is kept and flagged. */
	zassert_ok(kfsw_hk_collect(REPORT_ID));
	zassert_ok(kfsw_hk_get(REPORT_ID, 0U, &sample));

	kfsw_hk_get_stats(&after);
	zassert_equal(sample.flags & KFSW_HK_FLAG_INCOMPLETE, KFSW_HK_FLAG_INCOMPLETE,
		      "the missing value should mark the sample incomplete");

	/* A value the node never listed doesn't count as a failed entry; the
	 * sample flag reports it.
	 */
	zassert_equal(after.entries_failed - before.entries_failed, 0U,
		      "a value that was never listed is reported by the flag, not the counter");
}

/* A value that grew with the node's new image would not fit its place. */
ZTEST(services_hk_remote, test_value_with_another_width_is_not_read)
{
	struct kfsw_hk_sample sample;

	define_report(1U);
	offered_ids[0] = FIRST_ID;
	offered_count = 1U;
	offered_type = KFSW_PARAM_U64;
	__wrap_kfsw_param_remote_visit_table_until_fake.custom_fake = offer_parameters;
	__wrap_kfsw_param_remote_get_many_until_fake.custom_fake = hand_values;

	zassert_ok(kfsw_hk_collect(REPORT_ID));
	zassert_ok(kfsw_hk_get(REPORT_ID, 0U, &sample));
	zassert_equal(__wrap_kfsw_param_remote_get_many_until_fake.call_count, 0U);
	zassert_equal(sample.flags & KFSW_HK_FLAG_INCOMPLETE, KFSW_HK_FLAG_INCOMPLETE);
}

ZTEST(services_hk_remote, test_read_failure_after_listing_still_counts_the_entries)
{
	struct kfsw_hk_stats before;
	struct kfsw_hk_stats after;
	struct kfsw_hk_sample sample;

	define_report(2U);
	kfsw_hk_get_stats(&before);

	offered_ids[0] = FIRST_ID;
	offered_ids[1] = SECOND_ID;
	offered_count = 2U;

	/* The node lists both, then refuses the read. */
	__wrap_kfsw_param_remote_visit_table_until_fake.custom_fake = offer_parameters;
	__wrap_kfsw_param_remote_get_many_until_fake.return_val = -EIO;

	(void)kfsw_hk_collect(REPORT_ID);

	kfsw_hk_get_stats(&after);
	zassert_equal(__wrap_kfsw_param_remote_get_many_until_fake.call_count, 1U,
		      "the window should be attempted once");
	zassert_equal(after.entries_failed - before.entries_failed, 2U,
		      "a window that failed should fail the entries it carried");
	zassert_ok(kfsw_hk_get(REPORT_ID, 0U, &sample));
	zassert_true(sample.flags & KFSW_HK_FLAG_INCOMPLETE);
	zassert_true(sample.data[9] & KFSW_HK_FLAG_INCOMPLETE);
}

static int fail_first_window(uint16_t node, const char *const *names, size_t count,
			     struct kfsw_param_value *values, int64_t deadline)
{
	ARG_UNUSED(deadline);
	ARG_UNUSED(node);
	if (__wrap_kfsw_param_remote_get_many_until_fake.call_count == 1U) {
		return -ETIMEDOUT;
	}
	for (size_t i = 0; i < count; i++) {
		values[i].type = KFSW_PARAM_U32;
		values[i].size = sizeof(uint32_t);
		values[i].scalar.u32 = 100U + (uint32_t)strtoul(names[i] + 6, NULL, 10);
	}
	return 0;
}

ZTEST(services_hk_remote, test_later_windows_do_not_hide_an_earlier_failure)
{
	struct kfsw_hk_entry entries[17];
	struct kfsw_hk_sample sample;
	struct kfsw_hk_stats before;
	struct kfsw_hk_stats after;

	for (size_t i = 0; i < ARRAY_SIZE(entries); i++) {
		offered_ids[i] = FIRST_ID + i * sizeof(uint32_t);
		entries[i] =
			(struct kfsw_hk_entry){.node = REMOTE_NODE, .param_id = offered_ids[i]};
	}
	offered_count = ARRAY_SIZE(entries);
	__wrap_kfsw_param_remote_visit_table_until_fake.custom_fake = offer_parameters;
	zassert_ok(kfsw_hk_define(REPORT_ID, entries, ARRAY_SIZE(entries)));
	__wrap_kfsw_param_remote_get_many_until_fake.custom_fake = fail_first_window;
	kfsw_hk_get_stats(&before);
	zassert_ok(kfsw_hk_collect(REPORT_ID));
	zassert_ok(kfsw_hk_get(REPORT_ID, 0, &sample));
	kfsw_hk_get_stats(&after);
	zassert_equal(__wrap_kfsw_param_remote_get_many_until_fake.call_count, 3);
	zassert_equal(after.entries_failed - before.entries_failed, 8);
	zassert_true(sample.flags & KFSW_HK_FLAG_INCOMPLETE);
	zassert_true(sample.data[9] & KFSW_HK_FLAG_INCOMPLETE);
	for (size_t i = 0; i < ARRAY_SIZE(entries); i++) {
		zassert_equal(sys_get_be32(&sample.data[KFSW_HK_HEADER_SIZE + i * 4]),
			      i < 8 ? 0 : 100 + i);
	}
}

static K_SEM_DEFINE(remote_entered, 0, 1);
static K_SEM_DEFINE(remote_release, 0, 1);
static K_THREAD_STACK_DEFINE(collection_stack, 3072);
static struct k_thread collection_thread;
static int collection_result;

static int blocked_values(uint16_t node, const char *const *names, size_t count,
			  struct kfsw_param_value *values, int64_t deadline)
{
	ARG_UNUSED(deadline);
	k_sem_give(&remote_entered);
	if (k_sem_take(&remote_release, K_SECONDS(2)) != 0) {
		return -ETIMEDOUT;
	}
	return hand_values(node, names, count, values, deadline);
}

static void collect_in_thread(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	collection_result = kfsw_hk_collect(REPORT_ID);
}

ZTEST(services_hk_remote, test_readers_and_redefinition_progress_during_remote_read)
{
	const struct kfsw_param_definition_set *sets[] = {&kfsw_hk_param_definitions};
	const struct kfsw_hk_entry replacement = {.node = REMOTE_NODE, .param_id = FIRST_ID};
	struct kfsw_param_value value;
	struct kfsw_hk_sample sample;
	struct kfsw_hk_sample original;
	uint16_t depth;

	zassert_ok(kfsw_param_init(sets, ARRAY_SIZE(sets)));
	define_report(2);
	offered_ids[0] = FIRST_ID;
	offered_ids[1] = SECOND_ID;
	offered_count = 2;
	handed_values[0] = 25;
	handed_values[1] = 26;
	__wrap_kfsw_param_remote_visit_table_until_fake.custom_fake = offer_parameters;
	__wrap_kfsw_param_remote_get_many_until_fake.custom_fake = hand_values;
	zassert_ok(kfsw_hk_collect(REPORT_ID));
	zassert_ok(kfsw_hk_get(REPORT_ID, 0, &original));

	k_sem_reset(&remote_entered);
	k_sem_reset(&remote_release);
	__wrap_kfsw_param_remote_get_many_until_fake.custom_fake = blocked_values;
	k_thread_create(&collection_thread, collection_stack,
			K_THREAD_STACK_SIZEOF(collection_stack), collect_in_thread, NULL, NULL,
			NULL, 3, 0, K_NO_WAIT);
	zassert_ok(k_sem_take(&remote_entered, K_SECONDS(1)));
	int64_t started = k_uptime_get();
	zassert_ok(kfsw_param_get("hk_collections", &value));
	zassert_ok(kfsw_hk_get(REPORT_ID, 0, &sample));
	zassert_mem_equal(sample.data, original.data, original.length);
	zassert_true(k_uptime_get() - started < 100);
	zassert_ok(kfsw_hk_clear(REPORT_ID));
	zassert_ok(kfsw_hk_define(REPORT_ID, &replacement, 1));
	k_sem_give(&remote_release);
	zassert_ok(k_thread_join(&collection_thread, K_SECONDS(1)));
	zassert_equal(collection_result, -EAGAIN);
	zassert_ok(kfsw_hk_depth(REPORT_ID, &depth));
	zassert_equal(depth, 0);
}

static int blocked_listing(uint16_t node, uint8_t table, kfsw_param_visitor_t visitor,
			   void *context, int64_t deadline)
{
	k_sem_give(&remote_entered);
	(void)k_sem_take(&remote_release, K_FOREVER);
	return offer_parameters(node, table, visitor, context, deadline);
}

static void define_in_thread(void *a, void *b, void *c)
{
	const struct kfsw_hk_entry entry = {.node = REMOTE_NODE, .param_id = FIRST_ID};

	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	collection_result = kfsw_hk_define(REPORT_ID, &entry, 1U);
}

/* The command server may be the one that waits, and health watches it. */
ZTEST(services_hk_remote, test_a_slow_definition_does_not_hold_the_next_one_for_ever)
{
	const struct kfsw_hk_entry entry = {.node = REMOTE_NODE, .param_id = FIRST_ID};
	int64_t started;

	offered_ids[0] = FIRST_ID;
	offered_count = 1U;
	k_sem_reset(&remote_entered);
	k_sem_reset(&remote_release);
	__wrap_kfsw_param_remote_visit_table_until_fake.custom_fake = blocked_listing;
	k_thread_create(&collection_thread, collection_stack,
			K_THREAD_STACK_SIZEOF(collection_stack), define_in_thread, NULL, NULL, NULL,
			3, 0, K_NO_WAIT);
	zassert_ok(k_sem_take(&remote_entered, K_SECONDS(1)));
	started = k_uptime_get();
	zassert_equal(kfsw_hk_define(REPORT_ID, &entry, 1U), -EBUSY);
	zassert_true(k_uptime_get() - started <= 21000);

	k_sem_give(&remote_release);
	zassert_ok(k_thread_join(&collection_thread, K_SECONDS(1)));
	zassert_ok(collection_result, "the slow definition itself must still finish");
	__wrap_kfsw_param_remote_visit_table_until_fake.custom_fake = offer_parameters;
	zassert_ok(kfsw_hk_define(REPORT_ID, &entry, 1U));
}
