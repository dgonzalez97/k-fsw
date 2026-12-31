#include <errno.h>
#include <string.h>

#include <zephyr/drivers/can/can_fake.h>
#include <zephyr/fff.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <csp/csp.h>
#include <csp/csp_rtable.h>

#include <kfsw/comms/can.h>
#include <kfsw/comms/csp.h>
#include <kfsw/services/parameter.h>

#include "parameters/tables.h"

DEFINE_FFF_GLOBALS;

static unsigned int kiss_packets;

static int send_kiss(csp_iface_t *iface, uint16_t via, csp_packet_t *packet, int from_me)
{
	ARG_UNUSED(iface);
	ARG_UNUSED(via);
	ARG_UNUSED(from_me);
	kiss_packets++;
	csp_buffer_free(packet);
	return CSP_ERR_NONE;
}

static csp_iface_t kiss = {.name = "KISS", .nexthop = send_kiss};
static csp_iface_t *can;
static uint32_t controller_bitrate;

extern void __real_k_free(void *memory);
extern int __real_z_impl_can_set_bitrate(const struct device *device, uint32_t bitrate);

int __wrap_z_impl_can_set_bitrate(const struct device *device, uint32_t bitrate)
{
	int result = __real_z_impl_can_set_bitrate(device, bitrate);

	if (result == 0) {
		controller_bitrate = bitrate;
	}
	return result;
}

void __wrap_k_free(void *memory)
{
	/* A reopened interface must not get the same address by accident. */
	if (can == NULL || memory != can->driver_data) {
		__real_k_free(memory);
	}
}

static int set_speed(uint32_t bitrate)
{
	const struct kfsw_param_value value = {
		.type = KFSW_PARAM_U32,
		.size = sizeof(bitrate),
		.scalar.u32 = bitrate,
	};

	return kfsw_param_set("board_can_speed", &value);
}

static void check_route(uint16_t node, csp_iface_t *expected)
{
	const csp_route_t *route = csp_rtable_find_route(node);

	zassert_not_null(route);
	zassert_equal_ptr(route->iface, csp_iflist_get_by_name(expected->name));
	zassert_equal_ptr(route->iface, expected);
}

static void check_links(uint32_t bitrate)
{
	struct kfsw_can_info info;
	struct kfsw_param_value speed;

	check_route(3U, can);
	check_route(17U, can);
	check_route(16U, &kiss);
	check_route(21U, &kiss);
	zassert_ok(kfsw_can_get_info(&info));
	zassert_true(info.ready);
	zassert_equal(info.started, bitrate != 0U);
	zassert_equal(info.restart_required, bitrate == 0U);
	zassert_equal(info.bitrate, bitrate);
	if (info.started) {
		zassert_equal(controller_bitrate, bitrate);
	}
	zassert_ok(kfsw_param_get("board_can_speed", &speed));
	zassert_equal(speed.scalar.u32, bitrate);
	zassert_equal(fake_can_remove_rx_filter_fake.call_count, 0U);
}

static void check_failures(void)
{
	struct kfsw_can_test_result probe;
	int timing_failure[] = {-ERANGE, 0};
	int start_failure[] = {-EIO, 0};

	fake_can_stop_fake.return_val = -EIO;
	zassert_equal(set_speed(KFSW_CAN_BITRATE_250K), -EIO);
	check_links(KFSW_CAN_BITRATE_500K);
	fake_can_stop_fake.return_val = 0;

	SET_RETURN_SEQ(fake_can_set_timing, timing_failure, ARRAY_SIZE(timing_failure));
	zassert_equal(set_speed(KFSW_CAN_BITRATE_250K), -ERANGE);
	check_links(KFSW_CAN_BITRATE_500K);
	RESET_FAKE(fake_can_set_timing);

	SET_RETURN_SEQ(fake_can_start, start_failure, ARRAY_SIZE(start_failure));
	zassert_equal(set_speed(KFSW_CAN_BITRATE_250K), -EIO);
	check_links(KFSW_CAN_BITRATE_500K);
	RESET_FAKE(fake_can_start);

	/* After rollback fails, retrying the old bitrate must call can_start(). */
	fake_can_start_fake.return_val = -EIO;
	zassert_equal(set_speed(KFSW_CAN_BITRATE_250K), -EIO);
	zassert_equal(fake_can_start_fake.call_count, 2U);
	check_links(0U);
	zassert_equal(kfsw_can_test_peer(3U, 50U, &probe), CSP_ERR_BUSY);
	fake_can_start_fake.return_val = 0;
	zassert_ok(set_speed(KFSW_CAN_BITRATE_500K));
	zassert_equal(fake_can_start_fake.call_count, 3U);
	check_links(KFSW_CAN_BITRATE_500K);
}

static int start_result;
static int early_join;

static void start_router(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	start_result = kfsw_csp_start();
}

K_THREAD_DEFINE(starter, 1024, start_router, NULL, NULL, NULL, K_PRIO_PREEMPT(0), 0,
		SYS_FOREVER_MS);

static int start_during_stop(const struct device *device)
{
	ARG_UNUSED(device);
	k_thread_start(starter);
	early_join = k_thread_join(starter, K_MSEC(50));
	return 0;
}

ZTEST(comms_can_lifecycle, test_bitrate_changes_preserve_compiled_and_stored_routes)
{
	const struct kfsw_param_definition_set *const sets[] = {
		&kfsw_board_param_definitions,
		&kfsw_csp_param_definitions,
	};
	struct kfsw_param_value routes = {
		.type = KFSW_PARAM_STRING,
		.text = "3 CAN,17 CAN,16 KISS,0/0 KISS",
	};

	zassert_ok(kfsw_param_init(sets, ARRAY_SIZE(sets)));
	zassert_ok(set_speed(KFSW_CAN_BITRATE_250K));
	zassert_ok(kfsw_csp_init());
	can = csp_iflist_get_by_name("CAN");
	zassert_not_null(can);
	zassert_equal(controller_bitrate, KFSW_CAN_BITRATE_250K);
	check_route(3U, can);
	zassert_ok(set_speed(KFSW_CAN_BITRATE_500K));
	check_route(3U, can);

	csp_iflist_add(&kiss);
	routes.size = strlen(routes.text) + 1U;
	zassert_ok(kfsw_param_set("csp_route_table", &routes));
	zassert_ok(kfsw_csp_parameters_apply_routes());
	check_links(KFSW_CAN_BITRATE_500K);
	check_failures();

	zassert_ok(set_speed(KFSW_CAN_BITRATE_250K));
	check_links(KFSW_CAN_BITRATE_250K);

	/* The router must wait through a failed rollback, then still forward KISS. */
	fake_can_set_timing_fake.return_val = -EIO;
	fake_can_stop_fake.custom_fake = start_during_stop;
	zassert_equal(set_speed(KFSW_CAN_BITRATE_500K), -EIO);
	zassert_equal(early_join, -EAGAIN, "router started during controller stop");
	zassert_ok(k_thread_join(starter, K_SECONDS(1)));
	zassert_ok(start_result);
	zassert_equal(set_speed(KFSW_CAN_BITRATE_500K), -EBUSY);
	check_links(0U);

	csp_packet_t *packet = csp_buffer_get(1U);

	zassert_not_null(packet);
	packet->length = 1U;
	packet->data[0] = 0xA5U;
	csp_sendto(CSP_PRIO_NORM, 16U, CSP_PING, 20U, CSP_O_CRC32, packet);
	zassert_equal(kiss_packets, 1U);
}

ZTEST_SUITE(comms_can_lifecycle, NULL, NULL, NULL, NULL, NULL);
