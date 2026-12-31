#include <errno.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>
#include <csp/csp.h>
#include <csp/csp_crc32.h>
#include <csp/csp_iflist.h>
#include <kfsw/comms/csp.h>
#include <kfsw/services/warm_csp.h>

static void send_heartbeat(const char *link, uint16_t destination)
{
	const struct kfsw_warm_message message = {
		.core = KFSW_WARM_B, .session = 100U, .healthy = true, .released = true};
	csp_packet_t *packet = csp_buffer_get(KFSW_WARM_WIRE_SIZE);

	zassert_not_null(packet);
	packet->id = (csp_id_t){.src = 3U,
				.dst = destination,
				.sport = CONFIG_KFSW_WARM_CSP_PORT,
				.dport = CONFIG_KFSW_WARM_CSP_PORT,
				.flags = CSP_FCRC32};
	kfsw_warm_encode(&message, packet->data);
	packet->length = KFSW_WARM_WIRE_SIZE;
	zassert_ok(csp_crc32_append(packet));
	csp_qfifo_write(packet, csp_iflist_get_by_name(link), NULL);
}

static void check_ingress(const struct kfsw_warm_inputs *inputs)
{
	struct kfsw_warm_peer_info info;
	uint32_t round_trip_us;
	int buffers = csp_buffer_remaining();

	send_heartbeat("KISS", CONFIG_KFSW_CSP_ADDRESS);
	send_heartbeat("PEER", KFSW_CSP_BROADCAST_ADDRESS);
	/* A loopback reply means the router has handled both earlier datagrams. */
	zassert_ok(kfsw_csp_ping(CONFIG_KFSW_CSP_ADDRESS, 500U, 1U, &round_trip_us));
	kfsw_warm_peer_poll(0U, inputs);
	zassert_ok(kfsw_warm_peer_get_info(&info));
	zassert_equal(info.rejected, 2U);
	zassert_false(info.policy.seen_peer);

	send_heartbeat("PEER", CONFIG_KFSW_CSP_ADDRESS);
	zassert_ok(kfsw_csp_ping(CONFIG_KFSW_CSP_ADDRESS, 500U, 1U, &round_trip_us));
	kfsw_warm_peer_poll(0U, inputs);
	zassert_ok(kfsw_warm_peer_get_info(&info));
	zassert_equal(info.rx, 1U);
	zassert_true(info.policy.seen_peer);
	zassert_equal(csp_buffer_remaining(), buffers);
}

ZTEST(warm_adapter, test_startup_routes_bind_errors_and_buffer_pressure)
{
	static csp_iface_t subnet = {
		.name = "OTHER", .addr = 8U, .netmask = KFSW_CSP_HOST_BITS - 2U};
	static struct kfsw_warm_peer_info info;
	static csp_packet_t *held[CSP_BUFFER_COUNT];
	struct kfsw_warm_inputs inputs = {.healthy = true, .released = true, .progress = 1U};
	csp_socket_t occupied = {.opts = CSP_SO_CONN_LESS};
	size_t count = 0U;
	zassert_equal(kfsw_warm_peer_get_info(NULL), -EINVAL);
	zassert_equal(kfsw_warm_peer_get_info(&info), -EACCES);
	zassert_equal(kfsw_warm_peer_request(), -EACCES);
	zassert_equal(kfsw_warm_peer_start(KFSW_WARM_A, 99U, 3U, "PEER", 0U), -EINVAL);
	zassert_ok(kfsw_csp_init());
	csp_iflist_add(&subnet);
	zassert_ok(kfsw_csp_start());
	zassert_equal(kfsw_warm_peer_start(KFSW_WARM_A, 99U, 2U, "PEER", 0U), -EINVAL);
	zassert_equal(kfsw_warm_peer_start(KFSW_WARM_A, 99U, 4U, "KISS", 0U), -ENETUNREACH);
	zassert_equal(kfsw_warm_peer_start(KFSW_WARM_A, 99U, 3U, "KISS", 0U), -ENETUNREACH);
	/* Node 5 would also transmit on KISS. Node 9 would use OTHER instead. */
	zassert_equal(kfsw_warm_peer_start(KFSW_WARM_A, 99U, 5U, "PEER", 0U), -ENETUNREACH);
	zassert_equal(kfsw_warm_peer_start(KFSW_WARM_A, 99U, 9U, "PEER", 0U), -ENETUNREACH);
	zassert_ok(csp_bind(&occupied, CONFIG_KFSW_WARM_CSP_PORT));
	zassert_equal(kfsw_warm_peer_start(KFSW_WARM_A, 99U, 3U, "PEER", 0U), -EADDRINUSE);
	zassert_ok(csp_socket_close(&occupied));
	zassert_ok(kfsw_warm_peer_start(KFSW_WARM_A, 99U, 3U, "PEER", 0U));
	zassert_equal(kfsw_warm_peer_start(KFSW_WARM_A, 99U, 3U, "PEER", 0U), -EALREADY);
	kfsw_warm_peer_poll(0U, &inputs);
	zassert_ok(kfsw_warm_peer_get_info(&info));
	zassert_equal(info.tx, 1U);
	check_ingress(&inputs);
	while (count < ARRAY_SIZE(held)) {
		csp_packet_t *packet = csp_buffer_get(1U);
		if (packet == NULL) {
			break;
		}
		held[count++] = packet;
	}
	kfsw_warm_peer_poll(CONFIG_KFSW_WARM_HEARTBEAT_MS, &inputs);
	zassert_ok(kfsw_warm_peer_get_info(&info));
	zassert_equal(info.no_buffer, 1U);
	for (size_t index = 0U; index < count; index++) {
		csp_buffer_free(held[index]);
	}
	kfsw_warm_peer_poll(CONFIG_KFSW_WARM_TIMEOUT_MS, &inputs);
	zassert_ok(kfsw_warm_peer_get_info(&info));
	zassert_equal(info.policy.local.role, KFSW_WARM_SAFE);
	zassert_equal(info.policy.reason, KFSW_WARM_TIMEOUT);
	zassert_equal(info.tx, 2U);
}
ZTEST_SUITE(warm_adapter, NULL, NULL, NULL, NULL, NULL);
