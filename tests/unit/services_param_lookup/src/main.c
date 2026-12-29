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
#define ID_A 0x100
#define LOOKUP_VERSION 5U
#define LOOKUP_HEADER 2U
#define LIST_HEADER 10U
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
static bool lookup_pending;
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
	zassert_true(node >= PEER_NAMED && node <= PEER_LISTED);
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
		} else {
			zassert_equal(packet->length, 7);
			requested_index = sys_get_be16(&packet->data[1]);
			lookup_pending = false;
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

		crc = crc32_ieee_update(crc, (const uint8_t *)&entry, DESCRIPTOR_SIZE);
		if (index == requested_index) {
			memcpy(&packet->data[LIST_HEADER], &entry, DESCRIPTOR_SIZE);
		}
	}
	packet->data[0] = 4;
	packet->data[1] = (requested_index == count) ? 1U : 0U;
	sys_put_be16(requested_index, &packet->data[2]);
	sys_put_be16(count, &packet->data[4]);
	sys_put_be32(crc, &packet->data[6]);
	packet->length = LIST_HEADER;
	if (requested_index < count) {
		packet->length += DESCRIPTOR_SIZE;
	}
	return packet;
}

csp_packet_t *__wrap_csp_read(csp_conn_t *connection, uint32_t timeout)
{
	ARG_UNUSED(connection);
	zassert_true(timeout > 0);
	if (port == CONFIG_KFSW_PARAM_LIST_PORT) {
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

ZTEST_SUITE(param_lookup, NULL, setup, before, NULL, NULL);
