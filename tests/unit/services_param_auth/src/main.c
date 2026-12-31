#include <string.h>

#include <zephyr/ztest.h>

#include <csp/csp.h>
#include <csp/csp_crc32.h>
#include <csp/interfaces/csp_if_lo.h>
#include <param/param_list.h>
#include <param/param_queue.h>
#include <param/param_server.h>

#include <kfsw/comms/csp.h>
#include <kfsw/platform/storage.h>
#include <kfsw/services/parameter.h>

static uint32_t first, second, cached;
static unsigned int changes;
static uint8_t reply[CSP_BUFFER_SIZE];

static void changed(const union kfsw_param_scalar *value)
{
	ARG_UNUSED(value);
	changes++;
}

static const struct kfsw_param_definition definitions[] = {
	{.offset = 0,
	 .type = KFSW_PARAM_U32,
	 .name = "first",
	 .value = &first,
	 .flags = KFSW_PARAM_FLAG_PERSISTENT,
	 .changed = changed},
	{.offset = 1,
	 .type = KFSW_PARAM_U32,
	 .name = "second",
	 .value = &second,
	 .flags = KFSW_PARAM_FLAG_PERSISTENT,
	 .changed = changed},
};

static const struct kfsw_param_definition_set writes = {
	.table = 1,
	.name = "writes",
	.definitions = definitions,
	.count = ARRAY_SIZE(definitions),
};

static uint16_t peer = 16;
static param_t remote = {
	.id = KFSW_PARAM_ID(1, 0),
	.node = &peer,
	.type = PARAM_TYPE_UINT32,
	.array_size = 1,
	.array_step = sizeof(cached),
	.addr = &cached,
};

static int exchange(uint8_t port, const uint8_t *request, int length, bool sign)
{
	uint32_t options = CSP_O_CRC32 | (sign ? KFSW_CSP_AUTHENTICATED_CONNECTION : 0U);

	return csp_transaction_w_opts(CSP_PRIO_NORM, CONFIG_KFSW_CSP_ADDRESS, port, 250, request,
				      length, reply, -1, options);
}

/* A subsequent PULL on the same worker completes after any pending autosave. */
static void check_read(uint8_t command, int length, uint8_t response)
{
	const uint8_t request[12] = {command};

	zassert_equal(exchange(CONFIG_KFSW_PARAM_PORT, request, length, false), 2);
	zassert_equal(reply[0], response);
	zassert_equal(reply[1], PARAM_FLAG_END);
}

/* A packet that advertises a tag but omits it must stop in the router. */
static void check_missing_tag(const uint8_t *request, uint16_t length)
{
	uint32_t errors = csp_if_lo.autherr;
	csp_packet_t *packet = csp_buffer_get(length);

	zassert_not_null(packet);
	packet->id = (csp_id_t){.src = peer,
				.dst = CONFIG_KFSW_CSP_ADDRESS,
				.dport = CONFIG_KFSW_PARAM_PORT,
				.flags = CSP_FHMAC | CSP_FCRC32};
	memcpy(packet->data, request, length);
	packet->length = length;
	zassert_ok(csp_crc32_append(packet));
	csp_qfifo_write(packet, &csp_if_lo, NULL);
	check_read(PARAM_PULL_REQUEST_V2, 2, PARAM_PULL_RESPONSE_V2);
	zassert_equal(csp_if_lo.autherr, errors + 1U);
}

enum authentication { UNSIGNED, SIGNED, MISSING_TAG };

static void check_update(uint8_t command, enum authentication auth, bool group)
{
	bool response = command == PARAM_PULL_RESPONSE || command == PARAM_PULL_RESPONSE_V2;
	bool refused = auth == UNSIGNED && IS_ENABLED(CONFIG_KFSW_CSP_HMAC_REQUIRE);
	bool accepted = !refused && auth != MISSING_TAG;
	int version = command == PARAM_PUSH_REQUEST || command == PARAM_PULL_RESPONSE ? 1 : 2;
	uint8_t request[32] = {command, response ? PARAM_FLAG_END : 0};
	uint16_t local = CONFIG_KFSW_CSP_ADDRESS;
	param_t param = remote;
	param_queue_t queue = {0};
	struct kfsw_param_stats before, after;
	uint32_t old_first = first, old_second = second, old_cached = cached;
	uint32_t value = (response ? cached : first) + 1U;
	unsigned int calls = changes;

	zassert_ok(kfsw_param_get_stats(&before));
	param.node = response ? &peer : &local;
	param_queue_init(&queue, request + 2, sizeof(request) - 6, 0, PARAM_QUEUE_TYPE_SET,
			 version);
	zassert_ok(param_queue_add(&queue, &param, -1, &value));
	if (group) {
		param.id = KFSW_PARAM_ID(1, 1);
		zassert_ok(param_queue_add(&queue, &param, -1, &value));
	}
	uint16_t length = queue.used + 2;

	if (command == PARAM_PUSH_REQUEST_V2_HWID) {
		const uint32_t hwid = 1234U;

		memcpy(request + length, &hwid, sizeof(hwid));
		length += sizeof(hwid);
	}
	if (auth == MISSING_TAG) {
		check_missing_tag(request, length);
	} else {
		int received = exchange(CONFIG_KFSW_PARAM_PORT, request, length, auth == SIGNED);

		if (accepted && !response) {
			zassert_equal(received, 2);
			zassert_equal(reply[0], PARAM_PUSH_RESPONSE);
			zassert_equal(reply[1], PARAM_FLAG_END);
		} else {
			zassert_equal(received, 0, "unexpected acknowledgement for command %u",
				      command);
		}
		check_read(PARAM_PULL_REQUEST_V2, 2, PARAM_PULL_RESPONSE_V2);
	}
	zassert_ok(kfsw_param_get_stats(&after));
	bool written = accepted && !response;

	zassert_equal(first, written ? value : old_first);
	zassert_equal(second, written && group ? value : old_second);
	zassert_equal(cached, accepted && response ? value : old_cached);
	zassert_equal(changes, calls + (written ? (group ? 2 : 1) : 0));
	zassert_equal(after.requests_dropped, before.requests_dropped + refused);
	zassert_equal(after.saves, before.saves + written);
	zassert_equal(after.save_failures, 0);
}

ZTEST(services_param_auth, test_router_authenticates_value_updates)
{
	const struct kfsw_param_definition_set *sets[] = {&writes, &kfsw_param_param_definitions};
	const uint8_t pushes[] = {PARAM_PUSH_REQUEST, PARAM_PUSH_REQUEST_V2,
				  PARAM_PUSH_REQUEST_V2_HWID};
	const uint8_t list[] = {4, 0, 0, 0, 0, 0, 0};

	zassert_ok(kfsw_storage_init());
	zassert_ok(kfsw_storage_mount());
	zassert_ok(kfsw_param_init(sets, ARRAY_SIZE(sets)));
	zassert_ok(kfsw_csp_init());
	zassert_ok(kfsw_param_server_start());
	zassert_ok(param_list_add(&remote));
	zassert_ok(kfsw_csp_start());
	int free_before = csp_buffer_remaining();

	for (size_t i = 0; i < ARRAY_SIZE(pushes); i++) {
		check_update(pushes[i], UNSIGNED, false);
		check_update(pushes[i], SIGNED, false);
		check_update(pushes[i], SIGNED, true);
		check_update(pushes[i], UNSIGNED, true);
		check_update(pushes[i], MISSING_TAG, true);
	}
	check_update(PARAM_PULL_RESPONSE, UNSIGNED, false);
	check_update(PARAM_PULL_RESPONSE, SIGNED, false);
	check_update(PARAM_PULL_RESPONSE_V2, UNSIGNED, false);
	check_update(PARAM_PULL_RESPONSE_V2, SIGNED, false);
	check_read(PARAM_PULL_REQUEST, 2, PARAM_PULL_RESPONSE);
	check_read(PARAM_PULL_ALL_REQUEST, 8, PARAM_PULL_RESPONSE);
	check_read(PARAM_PULL_ALL_REQUEST_V2, 12, PARAM_PULL_RESPONSE_V2);
	zassert_true(exchange(CONFIG_KFSW_PARAM_LIST_PORT, list, sizeof(list), false) > 10);
	zassert_equal(reply[0], list[0]);
	zassert_equal(reply[1], 0);
	/* The list worker sends its reply before releasing the request. */
	zassert_true(WAIT_FOR(csp_buffer_remaining() == free_before, 100000, k_sleep(K_MSEC(1))),
		     "CSP buffers still in use after the list worker finished");

	uint32_t saved = first;
	struct kfsw_param_value unsaved = {
		.type = KFSW_PARAM_U32, .size = 4U, .scalar.u32 = second + 100U};

	/* A remote write saves its own entries, not what else changed in RAM. */
	zassert_ok(kfsw_param_set_volatile("second", &unsaved));
	check_update(PARAM_PUSH_REQUEST_V2, SIGNED, false);

	first = 0;
	second = 0;
	zassert_ok(kfsw_param_persist_load());
	zassert_equal(first, saved + 1U);
	zassert_equal(second, saved);
}

ZTEST_SUITE(services_param_auth, NULL, NULL, NULL, NULL, NULL);
