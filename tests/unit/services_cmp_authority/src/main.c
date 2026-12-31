#include <errno.h>
#include <string.h>
#include <zephyr/ztest.h>
#include <zephyr/sys/byteorder.h>
#include <csp/csp.h>
#include <csp/csp_cmp.h>
#include <csp/csp_crc32.h>
#include <csp/csp_hooks.h>
#include <csp/csp_rtable.h>
#include <csp/interfaces/csp_if_lo.h>
#include <kfsw/comms/csp.h>
#include <kfsw/services/authority.h>

#ifndef NO_POLICY
#define NO_POLICY 0
#endif

static K_SEM_DEFINE(barrier, 0, 1);
static unsigned int replies;
static unsigned int writes;
static int64_t seconds = 1800000000;
static int set_result;
static csp_iface_t incoming = {.addr = CONFIG_KFSW_CSP_ADDRESS, .netmask = 14};

void __wrap_csp_clock_get_time(csp_timestamp_t *time)
{
	time->tv_sec = (uint32_t)seconds;
	time->tv_nsec = 0U;
}

int __wrap_csp_clock_set_time(const csp_timestamp_t *time)
{
	writes++;
	if (set_result == CSP_ERR_NONE) {
		seconds = time->tv_sec;
	}
	return set_result;
}

void __wrap_csp_sendto_reply(const csp_packet_t *request, csp_packet_t *reply, uint32_t opts)
{
	ARG_UNUSED(opts);
	bool ping = request->id.dport == CSP_PING;

	if (!ping) {
		zassert_equal(reply->data[0], CSP_CMP_REPLY);
		replies++;
	}
	csp_buffer_free(reply);
	if (ping) {
		k_sem_give(&barrier);
	}
}

static void inject(uint16_t source, uint8_t port, const void *data, size_t size)
{
	csp_packet_t *packet = csp_buffer_get(CSP_BUFFER_SIZE);

	zassert_not_null(packet);
	packet->id = (csp_id_t){.src = source,
				.dst = CONFIG_KFSW_CSP_ADDRESS,
				.sport = 20,
				.dport = port,
				.flags = CSP_FCRC32};
	memcpy(packet->data, data, size);
	packet->length = size;
	zassert_ok(csp_crc32_append(packet));
	csp_qfifo_write(packet, &incoming, NULL);
}

static void exchange(uint16_t source, const char *interface, const void *data, size_t size,
		     bool answered)
{
	int buffers = csp_buffer_remaining();
	unsigned int before = replies;
	uint8_t ping = 0;

	incoming.name = interface;
	inject(source, CSP_CMP, data, size);
	inject(source, CSP_PING, &ping, sizeof(ping));
	zassert_ok(k_sem_take(&barrier, K_SECONDS(1)));
	zassert_equal(replies, before + answered);
	zassert_equal(csp_buffer_remaining(), buffers);
}

static void *setup(void)
{
#if !NO_POLICY
	zassert_ok(kfsw_csp_set_clock_authorizer(kfsw_authority_clock_write));
#endif
	zassert_ok(kfsw_csp_init());
	zassert_equal(kfsw_csp_set_clock_authorizer(NULL), -EBUSY);
	zassert_ok(kfsw_csp_route_table_apply("30/14 LOOP"));
	zassert_ok(kfsw_csp_start());
	return NULL;
}

ZTEST(cmp_authority, test_route_writes_are_refused_including_loopback)
{
	struct csp_cmp_route_set_v1_msg v1 = {.type = CSP_CMP_REQUEST,
					      .code = CSP_CMP_ROUTE_SET_V1,
					      .dest_node = 30,
					      .next_hop_via = 12,
					      .interface = "LOOP"};
	struct csp_cmp_route_set_v2_msg v2 = {
		.type = CSP_CMP_REQUEST, .code = CSP_CMP_ROUTE_SET_V2, .interface = "LOOP"};

	sys_put_be16(30, (uint8_t *)&v2.dest_node);
	sys_put_be16(14, (uint8_t *)&v2.netmask);
	sys_put_be16(12, (uint8_t *)&v2.next_hop_via);
	const uint16_t nodes[] = {16, 1, 42, CONFIG_KFSW_CSP_ADDRESS};
	const char *const interfaces[] = {"CAN", "KISS", "ZMQ", "LOOP", NULL};
	for (size_t n = 0; n < ARRAY_SIZE(nodes); n++) {
		for (size_t i = 0; i < ARRAY_SIZE(interfaces); i++) {
			exchange(nodes[n], interfaces[i], &v1, sizeof(v1), false);
			exchange(nodes[n], interfaces[i], &v2, sizeof(v2), false);
		}
	}
	const csp_route_t *route = csp_rtable_find_route(30);

	zassert_not_null(route);
	zassert_equal(route->iface, &csp_if_lo);
	zassert_equal(route->via, CSP_NO_VIA_ADDRESS);
}

ZTEST(cmp_authority, test_clock_write_uses_source_and_actual_ingress)
{
	const struct {
		uint16_t node;
		const char *interface;
		bool allowed;
	} cases[] = {{16, "CAN", true},   {16, "KISS", true},     {16, "ZMQ", true},
		     {1, "CAN", true},    {1, "KISS", false},     {42, "CAN", false},
		     {16, "LOOP", false}, {16, "UNKNOWN", false}, {16, NULL, false}};
	struct csp_cmp_clock_msg message = {.type = CSP_CMP_REQUEST, .code = CSP_CMP_CLOCK};

	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		uint32_t value = 1900000000U + i;
		unsigned int before = writes;
		int64_t old = seconds;
		bool allowed = cases[i].allowed && !IS_ENABLED(NO_POLICY);

		sys_put_be32(value, (uint8_t *)&message.clock.tv_sec);
		exchange(cases[i].node, cases[i].interface, &message, sizeof(message), allowed);
		zassert_equal(writes, before + allowed);
		zassert_equal(seconds, allowed ? value : old);
	}
}

ZTEST(cmp_authority, test_clock_reads_and_local_setters_stay_open)
{
	struct csp_cmp_clock_msg read = {.type = CSP_CMP_REQUEST, .code = CSP_CMP_CLOCK};
	struct kfsw_csp_clock local = {.seconds = 1900000200};
	unsigned int before = writes;

	exchange(42, "UNKNOWN", &read, sizeof(read), true);
	zassert_equal(writes, before);
	zassert_ok(kfsw_csp_clock_set(&local));
	zassert_equal(seconds, local.seconds);
}

ZTEST(cmp_authority, test_malformed_management_requests_have_no_effect)
{
	struct csp_cmp_clock_msg message = {.type = CSP_CMP_REQUEST, .code = CSP_CMP_CLOCK};
	unsigned int before = writes;

	sys_put_be32(1900000300, (uint8_t *)&message.clock.tv_sec);
	for (size_t size = 0; size < sizeof(message); size++) {
		exchange(16, "CAN", &message, size, false);
	}
	message.type = CSP_CMP_REPLY;
	exchange(16, "CAN", &message, sizeof(message), false);
	message.type = CSP_CMP_REQUEST;
	sys_put_be32(NSEC_PER_SEC, (uint8_t *)&message.clock.tv_nsec);
	exchange(16, "CAN", &message, sizeof(message), false);
	sys_put_be32(NSEC_PER_SEC - 1U, (uint8_t *)&message.clock.tv_nsec);
	sys_put_be32(INT32_MAX + 1U, (uint8_t *)&message.clock.tv_sec);
	exchange(16, "CAN", &message, sizeof(message), false);
	zassert_equal(writes, before);
	sys_put_be32(INT32_MAX, (uint8_t *)&message.clock.tv_sec);
	exchange(16, "CAN", &message, sizeof(message), !NO_POLICY);
	zassert_equal(writes, before + !NO_POLICY);
}

ZTEST(cmp_authority, test_local_clock_rejects_bad_times_and_reports_set_errors)
{
	struct kfsw_csp_clock local = {.seconds = -1};
	unsigned int before = writes;

	zassert_equal(kfsw_csp_clock_set(&local), -EINVAL);
	local.seconds = INT32_MAX;
	local.nanoseconds = NSEC_PER_SEC;
	zassert_equal(kfsw_csp_clock_set(&local), -EINVAL);
	zassert_equal(writes, before);
	local.nanoseconds--;
	zassert_ok(kfsw_csp_clock_set(&local));
	zassert_equal(seconds, INT32_MAX);
	set_result = CSP_ERR_INVAL;
	zassert_equal(kfsw_csp_clock_set(&local), -EINVAL);
	set_result = CSP_ERR_NOTSUP;
	zassert_equal(kfsw_csp_clock_set(&local), -ENOTSUP);
	set_result = CSP_ERR_DRIVER;
	zassert_equal(kfsw_csp_clock_set(&local), -EIO);
	set_result = CSP_ERR_NONE;
}

ZTEST(cmp_authority, test_local_clock_outside_the_public_range_reads_as_unset)
{
	struct kfsw_csp_clock local;

	seconds = INT32_MAX;
	kfsw_csp_clock_get(&local);
	zassert_equal(local.seconds, INT32_MAX);
	seconds++;
	kfsw_csp_clock_get(&local);
	zassert_equal(local.seconds, 0);
	zassert_equal(local.nanoseconds, 0U);
	zassert_false(kfsw_csp_clock_is_set(&local));
}

ZTEST_SUITE(cmp_authority, NULL, setup, NULL, NULL, NULL);
