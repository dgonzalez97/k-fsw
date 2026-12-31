#include <errno.h>
#include <string.h>
#include <zephyr/ztest.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>
#include <csp/csp.h>
#include <param/param.h>
#include <param/param_list.h>
#include <param/param_queue.h>
#include <param/param_server.h>
#include <kfsw/comms/csp.h>
#include <kfsw/services/hk.h>
#include <kfsw/services/parameter.h>
#include "param_list.h"
#include "parameter_internal.h"

#define PEER 42
#define ID_A 0x100
#define ID_B 0x101
#define LIST_HEADER 10

enum response_mode {
	GOOD,
	PUSH_OK,
	PUSH_DENIED,
	PUSH_REFUSED,
	PUSH_BAD,
	PUSH_TRAILING,
	PUSH_CONFLICT,
	PUSH_TIMEOUT,
	LIST_NO_END,
	LIST_BAD_CRC,
	LIST_BAD_COUNT,
	LIST_LARGE_BAD_INDEX,
	LIST_LARGE_BAD_ITEM,
	LIST_LARGE_CHANGED_COUNT,
	LIST_TOO_LARGE,
	LIST_LEGACY,
	LIST_LEGACY_LARGE,
	LIST_TWO_TABLES,
	LIST_FOREIGN_TABLE,
	LIST_LARGE_PEER,
	VALUE_NO_END,
	VALUE_MISSING,
	VALUE_DUPLICATE,
	VALUE_CONFLICT,
	VALUE_WIDE,
	VALUE_TRUNCATED,
	VALUE_UNEXPECTED,
	VALUE_TRICKLE
};
static enum response_mode mode;
static unsigned int reads;
static unsigned int transactions;
static uint8_t port;
static uint16_t requested_index;
static uint8_t requested_table;
static uint16_t peer_count;
/* LIST_TWO_TABLES: the sizes of tables 1 and 2, and the reads so far. */
static uint16_t table_sizes[2];
static unsigned int pulls;
static uint32_t list_crc;
static uint8_t sent_push[64];
static uint16_t sent_push_size;
static uint32_t value_a = 42, value_b = 84;
static uint16_t zero;
static uint8_t connection_storage;
static param_transfer3_t descriptors[2];

int __wrap_kfsw_csp_get_info(struct kfsw_csp_info *info)
{
	memset(info, 0, sizeof(*info));
	info->initialized = true;
	info->router_running = true;
	info->address = 7;
	return 0;
}

csp_conn_t *__wrap_csp_connect(uint8_t priority, uint16_t node, uint8_t destination,
			       uint32_t timeout, uint32_t opts)
{
	ARG_UNUSED(priority);
	ARG_UNUSED(timeout);
	zassert_equal(node, PEER);
	zassert_false(opts & CSP_O_RDP);
	port = destination;
	reads = 0;
	transactions++;
	return (csp_conn_t *)&connection_storage;
}

void __wrap_csp_send(csp_conn_t *connection, csp_packet_t *packet)
{
	ARG_UNUSED(connection);
	if (port == CONFIG_KFSW_PARAM_LIST_PORT) {
		bool by_table = packet->data[0] == 7U;

		zassert_equal(packet->length, by_table ? 8U : 7U);
		zassert_equal(packet->data[0], by_table ? 7U : 4U);
		requested_table = by_table ? packet->data[1] : 0U;
		requested_index = sys_get_be16(&packet->data[by_table ? 2 : 1]);
	} else {
		zassert_equal(packet->data[0], mode >= PUSH_OK && mode <= PUSH_TIMEOUT
						       ? PARAM_PUSH_REQUEST_V2
						       : PARAM_PULL_REQUEST_V2);
		sent_push_size = MIN(packet->length, sizeof(sent_push));
		memcpy(sent_push, packet->data, sent_push_size);
	}
	csp_buffer_free(packet);
}

int __wrap_csp_close(csp_conn_t *connection)
{
	ARG_UNUSED(connection);
	return 0;
}

static param_transfer3_t table_item(uint8_t table, uint16_t index)
{
	param_transfer3_t item = descriptors[0];

	item.id = sys_cpu_to_be16((uint16_t)(table << 8) + index);
	snprintk(item.name, sizeof(item.name), "t%u_%u", table, index);
	return item;
}

static csp_packet_t *two_tables_reply(void)
{
	const size_t size = offsetof(param_transfer3_t, help) + 1U;
	csp_packet_t *packet = csp_buffer_get(CSP_BUFFER_SIZE);
	uint16_t count = table_sizes[requested_table - 1U];
	uint32_t crc = 0U;

	zassert_not_null(packet);
	for (uint16_t i = 0U; i < count; i++) {
		param_transfer3_t item = table_item(requested_table, i);

		crc = crc32_ieee_update(crc, (uint8_t *)&item, size);
	}
	packet->data[0] = 7U;
	packet->data[1] = requested_index == count ? 1U : 0U;
	sys_put_be16(requested_index, &packet->data[2]);
	sys_put_be16(count, &packet->data[4]);
	sys_put_be32(crc, &packet->data[6]);
	packet->length = LIST_HEADER;
	if (requested_index < count) {
		param_transfer3_t item = table_item(requested_table, requested_index);

		memcpy(&packet->data[LIST_HEADER], &item, size);
		packet->length += size;
	}
	return packet;
}

static csp_packet_t *list_reply(void)
{
	if (mode == LIST_TWO_TABLES) {
		return two_tables_reply();
	}
	if ((mode == LIST_NO_END && requested_index == 2) ||
	    ((mode == LIST_LEGACY || mode == LIST_LEGACY_LARGE) && requested_table != 0U)) {
		return NULL;
	}
	csp_packet_t *packet = csp_buffer_get(CSP_BUFFER_SIZE);

	zassert_not_null(packet);
	memset(packet->data, 0, CSP_BUFFER_SIZE);
	packet->data[0] = requested_table == 0U ? 4U : 7U;
	packet->data[1] = requested_index == 2 ? 1 : 0;
	sys_put_be16(requested_index, &packet->data[2]);
	sys_put_be16(mode == LIST_BAD_COUNT && requested_index == 1 ? 3 : 2, &packet->data[4]);
	if (mode == LIST_LEGACY_LARGE || mode == LIST_TOO_LARGE || mode == LIST_LARGE_BAD_INDEX ||
	    mode == LIST_LARGE_BAD_ITEM ||
	    (mode == LIST_LARGE_CHANGED_COUNT && requested_index == 1)) {
		sys_put_be16(CONFIG_KFSW_PARAM_REMOTE_POOL_SIZE + 1U, &packet->data[4]);
	}
	if (mode == LIST_LARGE_BAD_INDEX) {
		sys_put_be16(1U, &packet->data[2]);
	}
	if (mode == LIST_LARGE_PEER && requested_table == 0U) {
		sys_put_be16(peer_count, &packet->data[4]);
	}
	sys_put_be32(list_crc ^ (mode == LIST_BAD_CRC ? 1U : 0U), &packet->data[6]);
	packet->length = LIST_HEADER;
	if (requested_index < 2 && mode != LIST_LARGE_BAD_ITEM) {
		memcpy(&packet->data[LIST_HEADER], &descriptors[requested_index],
		       offsetof(param_transfer3_t, help) + 1);
		if (mode == LIST_FOREIGN_TABLE) {
			packet->data[LIST_HEADER] = 2U;
		}
		packet->length += offsetof(param_transfer3_t, help) + 1;
	}
	return packet;
}

static void append_value(param_queue_t *queue, uint16_t id, uint32_t value, bool wide)
{
	uint64_t wide_value = UINT64_C(0x100000000);
	param_t descriptor = {.id = id,
			      .node = &zero,
			      .array_size = 1,
			      .type = wide ? PARAM_TYPE_UINT64 : PARAM_TYPE_UINT32,
			      .array_step = 4};

	zassert_ok(param_queue_add(queue, &descriptor, -1, wide ? (void *)&wide_value : &value));
}

csp_packet_t *__wrap_csp_read(csp_conn_t *connection, uint32_t timeout)
{
	ARG_UNUSED(connection);
	zassert_true(timeout > 0);
	if (port == CONFIG_KFSW_PARAM_LIST_PORT) {
		return list_reply();
	}
	if (mode == PUSH_TIMEOUT) {
		return NULL;
	}
	if (reads++ != 0 && mode != VALUE_TRICKLE) {
		return NULL;
	}
	if (mode == VALUE_TRICKLE) {
		k_sleep(K_MSEC(MIN(timeout, 5)));
	}
	csp_packet_t *packet = csp_buffer_get(CSP_BUFFER_SIZE);
	param_queue_t queue = {0};

	zassert_not_null(packet);
	if (mode >= PUSH_OK && mode < PUSH_TIMEOUT) {
		packet->data[0] = PARAM_PUSH_RESPONSE;
		packet->data[1] = PARAM_FLAG_END;
		if (mode == PUSH_DENIED || mode == PUSH_BAD) {
			packet->data[1] = KFSW_PARAM_PUSH_DENIED;
		} else if (mode == PUSH_REFUSED) {
			packet->data[1] = KFSW_PARAM_PUSH_REFUSED;
		} else if (mode == PUSH_CONFLICT) {
			packet->data[1] |= KFSW_PARAM_PUSH_DENIED;
		}
		packet->length = mode == PUSH_BAD || mode == PUSH_TRAILING ? 3 : 2;
		return packet;
	}
	packet->data[0] = PARAM_PULL_RESPONSE_V2;
	packet->data[1] = mode == VALUE_NO_END || mode == VALUE_TRICKLE ? 0 : PARAM_FLAG_END;
	param_queue_init(&queue, &packet->data[2], CSP_BUFFER_SIZE - 2, 0, PARAM_QUEUE_TYPE_SET, 2);
	if (mode == LIST_TWO_TABLES) {
		/* One value of each table in turn. */
		append_value(&queue, pulls++ % 2U == 0U ? 0x100U : 0x200U, value_a, false);
		packet->length = queue.used + 2;
		return packet;
	}
	append_value(&queue, mode == VALUE_UNEXPECTED ? 0x123 : ID_A, value_a, mode == VALUE_WIDE);
	if (mode != VALUE_MISSING && mode != VALUE_TRICKLE) {
		append_value(&queue, ID_B, value_b, false);
	}
	if (mode == VALUE_DUPLICATE || mode == VALUE_CONFLICT) {
		append_value(&queue, ID_A, value_a + (mode == VALUE_CONFLICT), false);
	}
	packet->length = queue.used + 2;
	if (mode == VALUE_TRUNCATED) {
		packet->length--;
	}
	return packet;
}

static void *setup(void)
{
	static uint32_t local;
	static const struct kfsw_param_definition definition = {
		.offset = 0, .type = KFSW_PARAM_U32, .name = "local", .value = &local};
	static const struct kfsw_param_definition_set set = {
		.table = 20, .name = "test", .definitions = &definition, .count = 1};
	const struct kfsw_param_definition_set *sets[] = {&set};

	zassert_ok(kfsw_param_init(sets, 1));
	zassert_ok(kfsw_csp_init());
	zassert_ok(kfsw_hk_init());
	for (size_t i = 0; i < 2; i++) {
		descriptors[i].id = sys_cpu_to_be16(ID_A + i);
		descriptors[i].type = PARAM_TYPE_UINT32;
		descriptors[i].size = 1;
		descriptors[i].name[0] = 'a' + i;
		list_crc = crc32_ieee_update(list_crc, (uint8_t *)&descriptors[i],
					     offsetof(param_transfer3_t, help) + 1);
	}
	return NULL;
}

static void before(void *unused)
{
	ARG_UNUSED(unused);
	mode = GOOD;
	value_a = 42;
	value_b = 84;
	transactions = 0;
	zassert_ok(kfsw_param_remote_refresh(PEER));
}

ZTEST(param_replies, test_invalid_peers_do_not_replace_the_cache)
{
	unsigned int sent = transactions;

	zassert_equal(kfsw_param_remote_refresh(0U), -EINVAL);
	zassert_equal(kfsw_param_remote_refresh(KFSW_CSP_BROADCAST_ADDRESS), -EINVAL);
	zassert_equal(kfsw_param_remote_refresh(KFSW_CSP_BROADCAST_ADDRESS + 1U), -EINVAL);
	zassert_equal(transactions, sent);
	zassert_not_null(param_list_find_id(PEER, ID_A));
}

ZTEST(param_replies, test_push_denial_preserves_cache)
{
	const char *names[] = {"a", "b"};
	struct kfsw_param_value values[2];
	zassert_ok(kfsw_param_remote_get_many(PEER, names, 2, values));
	struct kfsw_param_value value = values[0];
	value.scalar.u32 = 999;
	int buffers = csp_buffer_remaining();
	const enum response_mode modes[] = {PUSH_DENIED,   PUSH_REFUSED, PUSH_BAD, PUSH_TRAILING,
					    PUSH_CONFLICT, PUSH_TIMEOUT, PUSH_OK};
	const int results[] = {-EPERM, -ERANGE, -EBADMSG, -EBADMSG, -EBADMSG, -ETIMEDOUT, 0};
	for (size_t i = 0; i < ARRAY_SIZE(modes); i++) {
		mode = modes[i];
		zassert_equal(kfsw_param_remote_set(PEER, "a", &value), results[i]);
		zassert_equal(param_get_uint32(param_list_find_id(PEER, ID_A)),
			      mode == PUSH_OK ? 999 : 42);
		zassert_equal(csp_buffer_remaining(), buffers);
	}
}

ZTEST(param_replies, test_remote_string_cache_includes_one_terminator)
{
	param_t *param = (param_t *)param_list_find_id(PEER, ID_A);
	struct kfsw_param_value value = {.type = KFSW_PARAM_STRING, .size = 4U, .text = "abc"};
	char storage[] = "----!";
	param_t saved = *param;

	/* Keep a sentinel immediately after the descriptor's four bytes. */
	param->type = PARAM_TYPE_STRING;
	param->array_size = 4U;
	param->array_step = 1U;
	param->addr = storage;
	mode = PUSH_OK;
	int result = kfsw_param_remote_set(PEER, "a", &value);
	unsigned int sent = transactions;

	value.size = 3U;
	int invalid = kfsw_param_remote_set(PEER, "a", &value);

	*param = saved;
	zassert_ok(result);
	zassert_mem_equal(storage, "abc\0!", sizeof(storage));
	zassert_equal(invalid, -EMSGSIZE);
	zassert_equal(transactions, sent);
}

/* An ordinary write keeps its bytes, whatever the operator typed after it. */
ZTEST(param_replies, test_pin_travels_only_with_a_protected_write)
{
	param_t *param = (param_t *)param_list_find_id(PEER, ID_A);
	struct kfsw_param_value value = {.type = KFSW_PARAM_U32, .size = 4, .scalar.u32 = 999};
	uint8_t plain[sizeof(sent_push)];
	uint16_t plain_size;
	unsigned int before = transactions;
	uint32_t mask = param->mask;

	zassert_equal(kfsw_param_remote_set_pin(PEER, "a", &value, "123"), -EINVAL);
	zassert_equal(kfsw_param_remote_set_pin(PEER, "a", &value, "12345"), -EINVAL);
	zassert_equal(transactions, before);
	mode = PUSH_OK;
	zassert_ok(kfsw_param_remote_set(PEER, "a", &value));
	plain_size = sent_push_size;
	memcpy(plain, sent_push, plain_size);
	zassert_equal(plain[1], KFSW_PARAM_PUSH_TELL);
	zassert_ok(kfsw_param_remote_set_pin(PEER, "a", &value, "1234"));
	zassert_equal(sent_push_size, plain_size);
	zassert_mem_equal(sent_push, plain, plain_size);

	param->mask |= KFSW_PARAM_FLAG_ACTIVATION;
	int protected_result = kfsw_param_remote_set_pin(PEER, "a", &value, "1234");
	param->mask = mask;
	zassert_ok(protected_result);
	zassert_equal(sent_push_size, plain_size + 4U);
	zassert_equal(sent_push[1], KFSW_PARAM_PUSH_TELL | KFSW_PARAM_PUSH_PIN);
	zassert_mem_equal(&sent_push[2], &plain[2], plain_size - 2U);
	zassert_mem_equal(&sent_push[plain_size], "1234", 4U);
}

ZTEST(param_replies, test_read_only_write_keeps_its_error)
{
	/* Test peer descriptors live in RAM; flipping the mask stands in for a read-only one. */
	param_t *param = (param_t *)param_list_find_id(PEER, ID_A);
	struct kfsw_param_value value = {.type = KFSW_PARAM_U32, .size = 4, .scalar.u32 = 999};
	int buffers = csp_buffer_remaining();
	unsigned int before = transactions;
	uint32_t mask = param->mask;
	uint32_t stored = param_get_uint32(param);

	param->mask |= PM_READONLY;
	int result = kfsw_param_remote_set(PEER, "a", &value);
	param->mask = mask;
	zassert_equal(result, -EACCES);
	zassert_equal(transactions, before);
	zassert_equal(param_get_uint32(param), stored);
	zassert_equal(csp_buffer_remaining(), buffers);
}

ZTEST(param_replies, test_complete_values_and_identical_duplicates)
{
	const char *names[] = {"a", "b"};
	struct kfsw_param_value values[2];

	mode = VALUE_DUPLICATE;
	zassert_ok(kfsw_param_remote_get_many(PEER, names, 2, values));
	zassert_equal(values[0].scalar.u32, 42);
	zassert_equal(values[1].scalar.u32, 84);
}

ZTEST(param_replies, test_failed_value_reply_publishes_nothing)
{
	const char *names[] = {"a", "b"};
	struct kfsw_param_value values[2], unchanged[2];
	const enum response_mode failures[] = {VALUE_NO_END, VALUE_MISSING,   VALUE_CONFLICT,
					       VALUE_WIDE,   VALUE_TRUNCATED, VALUE_UNEXPECTED};

	zassert_ok(kfsw_param_remote_get_many(PEER, names, 2, values));
	for (size_t i = 0; i < ARRAY_SIZE(failures); i++) {
		memset(values, 0xa5, sizeof(values));
		memcpy(unchanged, values, sizeof(values));
		value_a = 999;
		mode = failures[i];
		zassert_equal(kfsw_param_remote_get_many(PEER, names, 2, values),
			      mode == VALUE_NO_END ? -ETIMEDOUT : -EBADMSG);
		zassert_mem_equal(values, unchanged, sizeof(values));
		zassert_equal(param_get_uint32(param_list_find_id(PEER, ID_A)), 42);
	}
}

ZTEST(param_replies, test_incomplete_list_never_enters_shared_cache)
{
	const enum response_mode failures[] = {LIST_NO_END, LIST_BAD_CRC, LIST_BAD_COUNT};

	for (size_t i = 0; i < ARRAY_SIZE(failures); i++) {
		mode = failures[i];
		zassert_not_equal(kfsw_param_remote_refresh(PEER), 0);
		zassert_is_null(param_list_find_id(PEER, ID_A));
		zassert_is_null(param_list_find_id(PEER, ID_B));
		mode = GOOD;
		zassert_ok(kfsw_param_remote_refresh(PEER));
	}
}

ZTEST(param_replies, test_only_a_valid_oversized_list_reports_capacity)
{
	const enum response_mode cases[] = {LIST_LARGE_BAD_INDEX, LIST_LARGE_BAD_ITEM,
					    LIST_LARGE_CHANGED_COUNT, LIST_TOO_LARGE};
	int buffers = csp_buffer_remaining();

	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		mode = cases[i];
		transactions = 0;
		zassert_equal(kfsw_param_remote_refresh(PEER),
			      mode == LIST_TOO_LARGE ? -ENOSPC : -EBADMSG, "case %zu", i);
		zassert_equal(transactions, mode == LIST_LARGE_CHANGED_COUNT ? 2 : 1);
		zassert_equal(csp_buffer_remaining(), buffers);
		zassert_is_null(param_list_find_id(PEER, ID_A));
		zassert_is_null(param_list_find_id(PEER, ID_B));
		mode = GOOD;
		zassert_ok(kfsw_param_remote_refresh(PEER));
		zassert_not_null(param_list_find_id(PEER, ID_A));
		zassert_not_null(param_list_find_id(PEER, ID_B));
		zassert_equal(csp_buffer_remaining(), buffers);
	}
}

static bool count_parameters(const struct kfsw_param_info *info, void *context)
{
	unsigned int *count = context;

	zassert_equal(info->table, ID_A >> 8);
	(*count)++;
	return true;
}

ZTEST(param_replies, test_table_silence_falls_back_to_filtered_legacy_cache)
{
	unsigned int count = 0U;
	int64_t deadline = k_uptime_get() + 1000;
	int buffers = csp_buffer_remaining();

	mode = LIST_TOO_LARGE;
	zassert_equal(kfsw_param_remote_refresh(PEER), -ENOSPC);
	transactions = 0U;
	mode = LIST_LEGACY;
	zassert_ok(
		kfsw_param_remote_visit_table_until(PEER, 1U, count_parameters, &count, deadline));
	zassert_equal(count, 2U);
	/* Two v7 probes followed by two descriptors and the v4 end marker. */
	zassert_equal(transactions, 5U);
	zassert_ok(
		kfsw_param_remote_visit_table_until(PEER, 2U, count_parameters, &count, deadline));
	zassert_equal(count, 2U);
	zassert_equal(transactions, 5U);
	zassert_equal(csp_buffer_remaining(), buffers);
}

ZTEST(param_replies, test_table_reply_with_foreign_id_is_never_cached)
{
	unsigned int count = 0U;
	int buffers = csp_buffer_remaining();

	mode = LIST_TOO_LARGE;
	zassert_equal(kfsw_param_remote_refresh(PEER), -ENOSPC);
	mode = LIST_FOREIGN_TABLE;
	transactions = 0U;
	zassert_equal(kfsw_param_remote_visit_table_until(PEER, 1U, count_parameters, &count,
							  k_uptime_get() + 1000),
		      -EBADMSG);
	zassert_equal(count, 0U);
	zassert_equal(transactions, 1U);
	zassert_is_null(param_list_find_id(PEER, 0x200));
	zassert_equal(csp_buffer_remaining(), buffers);
}

ZTEST(param_replies, test_hk_collects_from_nodes_larger_than_the_pool)
{
	const uint16_t sizes[] = {65U, 189U};
	const struct kfsw_hk_entry entries[] = {
		{.node = PEER, .param_id = ID_A},
		{.node = PEER, .param_id = ID_B},
	};
	struct kfsw_hk_sample sample;
	int buffers = csp_buffer_remaining();

	mode = LIST_LARGE_PEER;
	for (size_t i = 0U; i < ARRAY_SIZE(sizes); i++) {
		peer_count = sizes[i];
		zassert_equal(kfsw_param_remote_refresh(PEER), -ENOSPC);
		transactions = 0U;
		zassert_ok(kfsw_hk_define(0U, entries, ARRAY_SIZE(entries)));
		zassert_equal(requested_table, 1U);
		zassert_equal(transactions, 3U);
		/* Evict the descriptors to exercise discovery during collection too. */
		zassert_equal(kfsw_param_remote_refresh(PEER), -ENOSPC);
		transactions = 0U;
		zassert_ok(kfsw_hk_collect(0U));
		zassert_equal(transactions, 4U);
		zassert_ok(kfsw_hk_get(0U, 0U, &sample));
		zassert_false(sample.flags & KFSW_HK_FLAG_INCOMPLETE);
		zassert_equal(sys_get_be32(&sample.data[KFSW_HK_HEADER_SIZE]), value_a);
		zassert_equal(sys_get_be32(&sample.data[KFSW_HK_HEADER_SIZE + 4U]), value_b);
		zassert_ok(kfsw_hk_collect(0U));
		zassert_equal(transactions, 5U, "a complete table should be reused");
		zassert_equal(csp_buffer_remaining(), buffers);
	}
}

/* The silence of an older node and a lost packet look the same. */
ZTEST(param_replies, test_table_silence_from_a_large_node_can_be_tried_again)
{
	unsigned int count = 0U;

	mode = LIST_TOO_LARGE;
	zassert_equal(kfsw_param_remote_refresh(PEER), -ENOSPC);
	mode = LIST_LEGACY_LARGE;
	zassert_equal(kfsw_param_remote_visit_table_until(PEER, 1U, count_parameters, &count,
							  k_uptime_get() + 1000),
		      -EAGAIN);
	zassert_equal(count, 0U);
}

ZTEST(param_replies, test_a_report_of_two_tables_reads_each_list_once)
{
	const struct kfsw_hk_entry entries[] = {
		{.node = PEER, .param_id = 0x100},
		{.node = PEER, .param_id = 0x200},
	};
	struct kfsw_hk_sample sample;
	int buffers = csp_buffer_remaining();

	mode = LIST_TOO_LARGE;
	zassert_equal(kfsw_param_remote_refresh(PEER), -ENOSPC);
	mode = LIST_TWO_TABLES;
	pulls = 0U;
	table_sizes[0] = CONFIG_KFSW_PARAM_REMOTE_POOL_SIZE - 3U;
	table_sizes[1] = 3U;
	zassert_ok(kfsw_hk_define(0U, entries, ARRAY_SIZE(entries)));
	for (int i = 0; i < 3; i++) {
		transactions = 0U;
		zassert_ok(kfsw_hk_collect(0U));
		zassert_equal(transactions, 2U, "collection %d asked for a list again", i);
		zassert_ok(kfsw_hk_get(0U, 0U, &sample));
		zassert_false(sample.flags & KFSW_HK_FLAG_INCOMPLETE);
	}

	/* A full table and another one take turns in the pool. */
	table_sizes[0] = CONFIG_KFSW_PARAM_REMOTE_POOL_SIZE;
	mode = LIST_TOO_LARGE;
	zassert_equal(kfsw_param_remote_refresh(PEER), -ENOSPC);
	mode = LIST_TWO_TABLES;
	for (int i = 0; i < 2; i++) {
		zassert_ok(kfsw_hk_collect(0U));
		zassert_ok(kfsw_hk_get(0U, 0U, &sample));
		zassert_false(sample.flags & KFSW_HK_FLAG_INCOMPLETE);
	}
	mode = LIST_TOO_LARGE;
	zassert_equal(kfsw_param_remote_refresh(PEER), -ENOSPC);
	mode = LIST_TWO_TABLES;
	table_sizes[1] = CONFIG_KFSW_PARAM_REMOTE_POOL_SIZE + 1U;
	zassert_equal(kfsw_hk_define(1U, &entries[1], 1U), -ENOSPC);
	zassert_equal(csp_buffer_remaining(), buffers);
}

ZTEST(param_replies, test_trickle_does_not_extend_deadline)
{
	const char *names[] = {"a", "b"};
	struct kfsw_param_value values[2];
	int64_t start = k_uptime_get();
	int buffers = csp_buffer_remaining();

	mode = VALUE_TRICKLE;
	zassert_equal(kfsw_param_remote_get_many_until(PEER, names, 2, values, start + 30),
		      -ETIMEDOUT);
	zassert_between_inclusive(k_uptime_get() - start, 30, 80);
	zassert_equal(csp_buffer_remaining(), buffers);
}

extern struct k_mutex kfsw_param_remote_lock;
static K_THREAD_STACK_DEFINE(waiter_stack, 3072);
static struct k_thread waiter;
static int waiter_result;

static void wait_for_remote(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	const char *names[] = {"a"};
	struct kfsw_param_value value;

	waiter_result =
		kfsw_param_remote_get_many_until(PEER, names, 1, &value, k_uptime_get() + 20);
}

ZTEST(param_replies, test_mutex_admission_uses_the_same_budget)
{
	k_mutex_lock(&kfsw_param_remote_lock, K_FOREVER);
	k_thread_create(&waiter, waiter_stack, K_THREAD_STACK_SIZEOF(waiter_stack), wait_for_remote,
			NULL, NULL, NULL, 5, 0, K_NO_WAIT);
	int result = k_thread_join(&waiter, K_MSEC(100));

	k_mutex_unlock(&kfsw_param_remote_lock);
	zassert_ok(result);
	zassert_equal(waiter_result, -ETIMEDOUT);
}

ZTEST_SUITE(param_replies, NULL, setup, before, NULL, NULL);
