/* Reading one remote parameter must take one descriptor exchange, not a download
 * of the whole list. These cases count the exchanges.
 */
#include <errno.h>
#include <string.h>

#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>
#include <zephyr/ztest.h>

#include <csp/csp.h>
#include <mpack/mpack.h>
#include <param/param.h>
#include <param/param_list.h>
#include <param/param_queue.h>
#include <param/param_serializer.h>
#include <param/param_server.h>

#include <kfsw/comms/csp.h>
#include <kfsw/services/parameter.h>

#include "param_list.h"

/* One node per case, so each test starts with an empty cache. */
#define PEER_NAMED 42
#define PEER_REPEAT 43
#define PEER_SILENT 44
#define PEER_UNKNOWN 45
#define PEER_MISNAMED 46
#define PEER_FORMER 47
#define PEER_LOSSY 48
#define PEER_FULL 49
#define PEER_AFTER_FULL 50
#define PEER_LISTED 51
#define PEER_LOSSY_LIST 52
#define PEER_LAST PEER_LOSSY_LIST
#define ID_A 0x100
#define LOOKUP_VERSION 5U
#define LOOKUP_HEADER 2U
#define LIST_HEADER 10U
#define TABLES_VERSION 6U
#define TABLE_VERSION 7U
#define TABLE_ID (ID_A >> 8)
#define DESCRIPTOR_SIZE (offsetof(param_transfer3_t, help) + 1U)

enum lookup_mode {
	LOOKUP_SERVED,   /* the node answers lookups */
	LOOKUP_SILENT,   /* an older node: no reply at all */
	LOOKUP_UNKNOWN,  /* the node has no such parameter */
	LOOKUP_MISNAMED, /* the node answers with a different descriptor */
	LOOKUP_FORMER,   /* the node answers a former name under that name */
	LOOKUP_MANY,     /* the node has every parameter of many[] */
};

static enum lookup_mode mode;
static unsigned int transactions;
static unsigned int list_requests;
static unsigned int lookup_requests;
static uint8_t port;
static uint16_t requested_index;
static uint8_t requested_table;
static bool lookup_pending;
static bool tables_pending;
/* Every list or table request goes unanswered this many times before a reply. */
static unsigned int list_losses;
static unsigned int unanswered;
static bool tables_served;
static uint8_t tables_from;
static char requested_name[KFSW_PARAM_NAME_MAX + 1U];
static uint8_t connection_storage;
static param_transfer3_t descriptor;
static uint16_t zero;
static uint32_t value_a = 42;

/* The larger node, in the order it lists them. IDs count up from ID_A. */
static const char *const many[] = {"b", "a", "c", "d", "e", "f"};
static uint32_t many_values[] = {7, 42, 8, 9, 10, 11};
/* The lookup of this name gets no reply, as when the packet is lost. */
static const char *lost_name;
static uint16_t value_ids[8];
static size_t value_count;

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
	ARG_UNUSED(opts);
	zassert_true(node >= PEER_NAMED && node <= PEER_LAST);
	port = destination;
	transactions++;
	return (csp_conn_t *)&connection_storage;
}

void __wrap_csp_send(csp_conn_t *connection, csp_packet_t *packet)
{
	ARG_UNUSED(connection);
	if (port == CONFIG_KFSW_PARAM_LIST_PORT) {
		if (packet->data[0] == LOOKUP_VERSION) {
			size_t length = packet->length - 1U;

			zassert_true(length > 0U && length <= KFSW_PARAM_NAME_MAX);
			memcpy(requested_name, &packet->data[1], length);
			requested_name[length] = '\0';
			lookup_pending = true;
			lookup_requests++;
		} else if (packet->data[0] == TABLES_VERSION) {
			zassert_equal(packet->length, 2);
			tables_from = packet->data[1];
			lookup_pending = false;
			tables_pending = true;
			list_requests++;
		} else {
			bool by_table = packet->data[0] == TABLE_VERSION;

			zassert_equal(packet->length, by_table ? 8 : 7);
			requested_table = by_table ? packet->data[1] : 0U;
			requested_index = sys_get_be16(&packet->data[by_table ? 2 : 1]);
			lookup_pending = false;
			tables_pending = false;
			list_requests++;
		}
	} else {
		param_queue_t queue = {0};
		mpack_reader_t reader;

		param_queue_init(&queue, &packet->data[2], packet->length - 2, packet->length - 2,
				 PARAM_QUEUE_TYPE_GET, 2);
		mpack_reader_init_data(&reader, queue.buffer, queue.used);
		value_count = 0;
		while (reader.data < reader.end) {
			csp_timestamp_t timestamp = {0};
			int id = 0, from = 0, offset = -1;

			param_deserialize_id(&reader, &id, &from, &timestamp, &offset, &queue);
			zassert_equal(mpack_reader_error(&reader), mpack_ok);
			zassert_true(value_count < ARRAY_SIZE(value_ids));
			value_ids[value_count++] = (uint16_t)id;
		}
	}
	csp_buffer_free(packet);
}

int __wrap_csp_close(csp_conn_t *connection)
{
	ARG_UNUSED(connection);
	return 0;
}

static param_transfer3_t many_descriptor(size_t index)
{
	param_transfer3_t answer = descriptor;

	answer.id = sys_cpu_to_be16(ID_A + index);
	strcpy(answer.name, many[index]);
	return answer;
}

static csp_packet_t *lookup_reply(void)
{
	csp_packet_t *packet;

	if (mode == LOOKUP_SILENT ||
	    (lost_name != NULL && strcmp(lost_name, requested_name) == 0)) {
		return NULL;
	}
	packet = csp_buffer_get(CSP_BUFFER_SIZE);
	zassert_not_null(packet);
	memset(packet->data, 0, CSP_BUFFER_SIZE);
	packet->data[0] = LOOKUP_VERSION;
	packet->data[1] = (mode == LOOKUP_UNKNOWN) ? 1U : 0U;
	packet->length = LOOKUP_HEADER;
	if (mode != LOOKUP_UNKNOWN) {
		param_transfer3_t answer = descriptor;

		if (mode == LOOKUP_MANY) {
			size_t index = 0;

			while (index < ARRAY_SIZE(many) &&
			       strcmp(many[index], requested_name) != 0) {
				index++;
			}
			zassert_true(index < ARRAY_SIZE(many));
			answer = many_descriptor(index);
		}
		if (mode == LOOKUP_MISNAMED) {
			answer.name[0] = 'z';
		}
		if (mode == LOOKUP_FORMER) {
			memset(answer.name, 0, sizeof(answer.name));
			strncpy(answer.name, requested_name, sizeof(answer.name) - 1U);
		}
		memcpy(&packet->data[LOOKUP_HEADER], &answer, DESCRIPTOR_SIZE);
		packet->length += DESCRIPTOR_SIZE;
	}
	return packet;
}

/* Help text a node adds to each listed descriptor. K-FSW nodes send none. */
static size_t help_length;

/* The walk the client falls back to when a node does not serve lookups. */
static csp_packet_t *list_reply(void)
{
	csp_packet_t *packet = csp_buffer_get(CSP_BUFFER_SIZE);
	/* The larger node lists only what fits the test's small pool. */
	uint16_t count = (mode == LOOKUP_MANY) ? CONFIG_KFSW_PARAM_REMOTE_POOL_SIZE : 1U;
	uint32_t crc = 0;

	zassert_not_null(packet);
	memset(packet->data, 0, CSP_BUFFER_SIZE);
	for (uint16_t index = 0; index < count; index++) {
		param_transfer3_t entry =
			(mode == LOOKUP_MANY) ? many_descriptor(index) : descriptor;

		memset(entry.help, 'h', help_length);
		crc = crc32_ieee_update(crc, (const uint8_t *)&entry,
					DESCRIPTOR_SIZE + help_length);
		if (index == requested_index) {
			memcpy(&packet->data[LIST_HEADER], &entry, DESCRIPTOR_SIZE + help_length);
		}
	}
	packet->data[0] = requested_table != 0U ? TABLE_VERSION : 4;
	packet->data[1] = (requested_index == count) ? 1U : 0U;
	sys_put_be16(requested_index, &packet->data[2]);
	sys_put_be16(count, &packet->data[4]);
	sys_put_be32(crc, &packet->data[6]);
	packet->length = LIST_HEADER;
	if (requested_index < count) {
		packet->length += DESCRIPTOR_SIZE + help_length;
	}
	return packet;
}

/* Two tables, one in each reply. */
static csp_packet_t *tables_reply(void)
{
	static const char *const names[] = {"first", "second"};
	csp_packet_t *packet;

	if (!tables_served) {
		return NULL;
	}
	packet = csp_buffer_get(CSP_BUFFER_SIZE);
	zassert_not_null(packet);
	zassert_true(tables_from < ARRAY_SIZE(names));
	packet->data[0] = TABLES_VERSION;
	packet->data[1] = 1U;
	packet->data[2] = tables_from + 1U < ARRAY_SIZE(names);
	packet->data[3] = TABLE_ID + tables_from;
	sys_put_be16(5U, &packet->data[4]);
	packet->data[6] = (uint8_t)strlen(names[tables_from]);
	packet->data[7] = 0U;
	memcpy(&packet->data[8], names[tables_from], packet->data[6]);
	packet->length = 8U + packet->data[6];
	return packet;
}

csp_packet_t *__wrap_csp_read(csp_conn_t *connection, uint32_t timeout)
{
	ARG_UNUSED(connection);
	zassert_true(timeout > 0);
	if (port == CONFIG_KFSW_PARAM_LIST_PORT) {
		if (!lookup_pending && unanswered < list_losses) {
			unanswered++;
			return NULL;
		}
		unanswered = 0;
		if (tables_pending) {
			return tables_reply();
		}
		return lookup_pending ? lookup_reply() : list_reply();
	}

	csp_packet_t *packet = csp_buffer_get(CSP_BUFFER_SIZE);
	param_queue_t queue = {0};
	param_t entry = {.id = ID_A,
			 .node = &zero,
			 .array_size = 1,
			 .type = PARAM_TYPE_UINT32,
			 .array_step = 4};

	zassert_not_null(packet);
	packet->data[0] = PARAM_PULL_RESPONSE_V2;
	packet->data[1] = PARAM_FLAG_END;
	param_queue_init(&queue, &packet->data[2], CSP_BUFFER_SIZE - 2, 0, PARAM_QUEUE_TYPE_SET, 2);
	for (size_t index = 0; index < value_count; index++) {
		size_t which = value_ids[index] - ID_A;

		zassert_true(which < ARRAY_SIZE(many_values));
		entry.id = value_ids[index];
		zassert_ok(param_queue_add(&queue, &entry, -1,
					   mode == LOOKUP_MANY ? &many_values[which] : &value_a));
	}
	packet->length = queue.used + 2;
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

	descriptor.id = sys_cpu_to_be16(ID_A);
	descriptor.type = PARAM_TYPE_UINT32;
	descriptor.size = 1;
	strcpy(descriptor.name, "a");
	return NULL;
}

static void before(void *unused)
{
	ARG_UNUSED(unused);
	mode = LOOKUP_SERVED;
	lost_name = NULL;
	transactions = 0;
	list_requests = 0;
	lookup_requests = 0;
	lookup_pending = false;
	tables_pending = false;
	requested_table = 0;
	list_losses = 0;
	unanswered = 0;
	tables_served = true;
}

/* One descriptor exchange and one value exchange, however many parameters the
 * node has.
 */
ZTEST(param_lookup, test_a_named_read_asks_only_for_that_name)
{
	struct kfsw_param_value value;

	zassert_ok(kfsw_param_remote_get(PEER_NAMED, "a", &value));
	zassert_equal(value.scalar.u32, 42);
	zassert_equal(lookup_requests, 1, "the name was not looked up directly");
	zassert_equal(list_requests, 0, "the whole list was walked to read one value");
	zassert_equal(transactions, 2, "a named read cost more than a lookup and a value");
}

/* A descriptor already held answers with no packet at all. */
ZTEST(param_lookup, test_a_second_read_reuses_the_descriptor)
{
	struct kfsw_param_value value;

	zassert_ok(kfsw_param_remote_get(PEER_REPEAT, "a", &value));
	transactions = 0;
	lookup_requests = 0;

	zassert_ok(kfsw_param_remote_get(PEER_REPEAT, "a", &value));
	zassert_equal(lookup_requests, 0, "a cached descriptor was fetched again");
	zassert_equal(transactions, 1, "a repeat read cost more than its value");
}

/* A node without lookup support doesn't answer; the client must fall back to the
 * list instead of reporting the parameter as missing.
 */
ZTEST(param_lookup, test_silence_falls_back_to_walking_the_list)
{
	struct kfsw_param_value value;

	mode = LOOKUP_SILENT;
	zassert_ok(kfsw_param_remote_get(PEER_SILENT, "a", &value));
	zassert_equal(value.scalar.u32, 42);
	zassert_true(lookup_requests >= 1, "the lookup was never attempted");
	zassert_true(list_requests >= 1, "the fallback walk never happened");
}

ZTEST(param_lookup, test_an_unknown_name_is_reported_without_a_walk)
{
	struct kfsw_param_value value;

	mode = LOOKUP_UNKNOWN;
	zassert_equal(kfsw_param_remote_get(PEER_UNKNOWN, "missing", &value), -ENOENT);
	zassert_equal(list_requests, 0, "an absent name triggered a whole-list download");
}

/* A reply for a different parameter must be rejected. */
ZTEST(param_lookup, test_a_misnamed_answer_is_refused)
{
	struct kfsw_param_value value;

	mode = LOOKUP_MISNAMED;
	zassert_not_equal(kfsw_param_remote_get(PEER_MISNAMED, "a", &value), 0);
}

/* A node answers a former name with the same wire ID as the current one. A
 * client that already holds that ID under the current name uses it.
 */
ZTEST(param_lookup, test_a_former_name_reuses_the_descriptor_of_its_id)
{
	struct kfsw_param_value value;

	zassert_ok(kfsw_param_remote_get(PEER_FORMER, "a", &value));
	mode = LOOKUP_FORMER;
	lookup_requests = 0;
	zassert_ok(kfsw_param_remote_get(PEER_FORMER, "old_a", &value));
	zassert_equal(value.scalar.u32, 42);
	zassert_equal(lookup_requests, 1, "the former name was not looked up");
	zassert_equal(list_requests, 0, "a former name triggered a whole-list download");
}

/* A lost lookup makes the client fetch the list, which replaces the descriptors
 * it had already found for this read. Each value must stay with its name.
 */
ZTEST(param_lookup, test_a_lost_lookup_does_not_swap_the_values)
{
	const char *const names[] = {"a", "b"};
	struct kfsw_param_value values[2];

	mode = LOOKUP_MANY;
	lost_name = "b";
	zassert_ok(kfsw_param_remote_get_many(PEER_LOSSY, names, 2, values));
	zassert_true(list_requests > 0, "the list was not fetched");
	zassert_equal(values[0].scalar.u32, 42, "a holds %u", values[0].scalar.u32);
	zassert_equal(values[1].scalar.u32, 7, "b holds %u", values[1].scalar.u32);
}

/* Descriptors held for one node must not stop reads from another, nor of the
 * next parameter of the same node.
 */
ZTEST(param_lookup, test_a_full_cache_makes_room)
{
	struct kfsw_param_value value;

	mode = LOOKUP_MANY;
	for (size_t i = 0; i < CONFIG_KFSW_PARAM_REMOTE_POOL_SIZE; i++) {
		zassert_ok(kfsw_param_remote_get(PEER_FULL, many[i], &value));
	}
	zassert_ok(kfsw_param_remote_get(PEER_AFTER_FULL, "a", &value), "another node");
	zassert_equal(value.scalar.u32, 42);

	for (size_t i = 0; i < ARRAY_SIZE(many); i++) {
		zassert_ok(kfsw_param_remote_get(PEER_FULL, many[i], &value), "%s", many[i]);
		zassert_equal(value.scalar.u32, many_values[i]);
	}
}

/* The list carries current names only, so holding all of it does not mean that
 * a name missing from it is unknown to the node.
 */
ZTEST(param_lookup, test_a_former_name_answers_after_the_list_was_fetched)
{
	struct kfsw_param_value value;

	zassert_ok(kfsw_param_remote_refresh(PEER_LISTED));
	mode = LOOKUP_FORMER;
	zassert_ok(kfsw_param_remote_get(PEER_LISTED, "old_a", &value));
	zassert_equal(value.scalar.u32, 42);

	mode = LOOKUP_UNKNOWN;
	zassert_equal(kfsw_param_remote_get(PEER_LISTED, "missing", &value), -ENOENT);
	mode = LOOKUP_SILENT;
	zassert_equal(kfsw_param_remote_get(PEER_LISTED, "missing", &value), -ENOENT);
}

static uint32_t resend_count(void)
{
	struct kfsw_param_stats stats;

	zassert_ok(kfsw_param_get_stats(&stats));
	return stats.read_resends;
}

static bool count_parameter(const struct kfsw_param_info *info, void *context)
{
	zassert_equal(info->id, ID_A + *(unsigned int *)context, "out of order");
	(*(unsigned int *)context)++;
	return true;
}

static bool count_table(const struct kfsw_param_table_info *info, void *context)
{
	zassert_equal(info->id, TABLE_ID + *(unsigned int *)context, "a table was repeated");
	zassert_equal(info->count, 5);
	(*(unsigned int *)context)++;
	return true;
}

static bool check_no_help(const struct kfsw_param_info *info, void *context)
{
	unsigned int *count = context;

	zassert_str_equal(info->name, many[*count]);
	zassert_str_equal(info->description, "");
	(*count)++;
	return true;
}

/* Remote descriptors have no room for help text, so a node that sends it must not
 * spill into the descriptor held next to it.
 */
ZTEST(param_lookup, test_help_text_from_a_node_is_dropped)
{
	unsigned int count = 0;
	int result;

	mode = LOOKUP_MANY;
	help_length = 100;
	result = kfsw_param_remote_visit_table(PEER_LISTED, TABLE_ID, check_no_help, &count);
	help_length = 0;
	zassert_ok(result);
	zassert_equal(count, CONFIG_KFSW_PARAM_REMOTE_POOL_SIZE);
}

/* A list is one request per descriptor. A lost reply costs that request, not the
 * whole list, and each extra request is counted.
 */
ZTEST(param_lookup, test_a_list_survives_lost_replies)
{
	const unsigned int requests = CONFIG_KFSW_PARAM_REMOTE_POOL_SIZE + 1U;

	mode = LOOKUP_MANY;
	for (list_losses = 0; list_losses < 3U; list_losses++) {
		uint32_t resends = resend_count();
		unsigned int count = 0;

		list_requests = 0;
		zassert_ok(kfsw_param_remote_visit_table(PEER_LOSSY_LIST, TABLE_ID, count_parameter,
							 &count));
		zassert_equal(count, CONFIG_KFSW_PARAM_REMOTE_POOL_SIZE);
		zassert_equal(list_requests, requests * (list_losses + 1U));
		zassert_equal(resend_count() - resends, requests * list_losses);

		zassert_ok(kfsw_param_remote_refresh(PEER_LOSSY_LIST));
	}
}

ZTEST(param_lookup, test_the_tables_survive_lost_replies)
{
	for (list_losses = 0; list_losses < 3U; list_losses++) {
		unsigned int count = 0;

		zassert_ok(kfsw_param_remote_tables(PEER_LOSSY_LIST, count_table, &count));
		zassert_equal(count, 2);
	}
}

/* Asked three times and no more, whatever is left of the budget. */
ZTEST(param_lookup, test_a_silent_node_is_given_up_on)
{
	unsigned int count = 0;

	list_losses = UINT32_MAX;
	zassert_equal(kfsw_param_remote_refresh(PEER_LOSSY_LIST), -ETIMEDOUT);
	zassert_equal(list_requests, 3);

	/* A node that never answers this request may be too old to know it. */
	list_losses = 0;
	list_requests = 0;
	tables_served = false;
	zassert_equal(kfsw_param_remote_tables(PEER_LOSSY_LIST, count_table, &count), -ENOTSUP);
	zassert_equal(list_requests, 3);
	zassert_equal(count, 0);
}

ZTEST_SUITE(param_lookup, NULL, setup, before, NULL, NULL);
