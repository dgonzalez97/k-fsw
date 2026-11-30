#include <errno.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>
#include <csp/csp.h>
#include <kfsw/comms/csp.h>
#include <kfsw/services/warm_csp.h>

ZTEST(warm_adapter, test_startup_routes_bind_errors_and_buffer_pressure)
{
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
	zassert_ok(kfsw_csp_start());
	zassert_equal(kfsw_warm_peer_start(KFSW_WARM_A, 99U, 2U, "PEER", 0U), -EINVAL);
	zassert_equal(kfsw_warm_peer_start(KFSW_WARM_A, 99U, 4U, "KISS", 0U), -ENETUNREACH);
	zassert_equal(kfsw_warm_peer_start(KFSW_WARM_A, 99U, 3U, "KISS", 0U), -ENETUNREACH);
	zassert_ok(csp_bind(&occupied, CONFIG_KFSW_WARM_CSP_PORT));
	zassert_equal(kfsw_warm_peer_start(KFSW_WARM_A, 99U, 3U, "PEER", 0U), -EADDRINUSE);
	zassert_ok(csp_socket_close(&occupied));
	zassert_ok(kfsw_warm_peer_start(KFSW_WARM_A, 99U, 3U, "PEER", 0U));
	zassert_equal(kfsw_warm_peer_start(KFSW_WARM_A, 99U, 3U, "PEER", 0U), -EALREADY);
	kfsw_warm_peer_poll(0U, &inputs);
	zassert_ok(kfsw_warm_peer_get_info(&info));
	zassert_equal(info.tx, 1U);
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
