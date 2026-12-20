#include <string.h>
#include <zephyr/ztest.h>
#include <csp/csp.h>
#include <csp/csp_iflist.h>
#include <kfsw/comms/csp.h>

static unsigned int sent;
static const char *outgoing;
static uint16_t source;
static uint16_t destination;

static int capture(csp_iface_t *iface, uint16_t via, csp_packet_t *packet, int from_me)
{
	ARG_UNUSED(from_me);
	zassert_equal(via, CSP_NO_VIA_ADDRESS);
	sent++;
	outgoing = iface->name;
	source = packet->id.src;
	destination = packet->id.dst;
	csp_buffer_free(packet);
	return CSP_ERR_NONE;
}

/* Nodes 0 to 15 on CAN; the prefix counts from 14 address bits, or 5 in CSP 1. */
#if CONFIG_KFSW_CSP_VERSION_1
#define ROUTES "0/1 CAN,17 CAN,0/0 KISS"
#else
#define ROUTES "0/10 CAN,17 CAN,0/0 KISS"
#endif

/* Zero prefixes select routes explicitly; neither link declares a subnet. */
static csp_iface_t can = {.name = "CAN", .addr = 2, .netmask = 0, .nexthop = capture};
static csp_iface_t kiss = {.name = "KISS", .addr = 2, .netmask = 0, .nexthop = capture};

static void *setup(void)
{
	zassert_ok(kfsw_csp_init());
	csp_iflist_add(&can);
	csp_iflist_add(&kiss);
	zassert_ok(kfsw_csp_route_table_apply(ROUTES));
	return NULL;
}

static void check_send(uint16_t src, uint16_t dst, csp_iface_t *ingress, const char *expected)
{
	csp_packet_t *packet = csp_buffer_get(1);
	unsigned int before = sent;

	zassert_not_null(packet);
	packet->id = (csp_id_t){.src = src, .dst = dst, .dport = CSP_PING, .sport = 20};
	packet->length = 1;
	packet->data[0] = 42;
	if (ingress != NULL) {
		csp_qfifo_write(packet, ingress, NULL);
		zassert_ok(csp_route_work());
	} else {
		csp_sendto(CSP_PRIO_NORM, dst, CSP_PING, 20, CSP_O_CRC32, packet);
	}
	zassert_equal(sent, before + (expected != NULL ? 1U : 0U));
	if (expected != NULL) {
		zassert_str_equal(outgoing, expected);
		zassert_equal(source, src == 0 ? 2 : src);
		zassert_equal(destination, dst);
	}
}

ZTEST(comms_bridge, test_local_node_17_can_and_node_16_kiss)
{
	check_send(0, 17, NULL, "CAN");
	check_send(0, 16, NULL, "KISS");
}

ZTEST(comms_bridge, test_spacecraft_range_is_can_and_the_rest_is_kiss)
{
	check_send(0, 1, NULL, "CAN");
	check_send(0, 15, NULL, "CAN");
	check_send(0, 16, NULL, "KISS");
	check_send(0, 19, NULL, "KISS");
	check_send(0, 30, NULL, "KISS");
#if !CONFIG_KFSW_CSP_VERSION_1
	check_send(0, 32, NULL, "KISS");
	check_send(0, 1000, NULL, "KISS");
#endif
}

ZTEST(comms_bridge, test_can_to_kiss_keeps_remote_source)
{
	check_send(17, 16, &can, "KISS");
}

ZTEST(comms_bridge, test_kiss_to_can_keeps_remote_source)
{
	check_send(16, 17, &kiss, "CAN");
}

ZTEST(comms_bridge, test_split_horizon_still_blocks_same_link)
{
	check_send(18, 17, &can, NULL);
	check_send(19, 16, &kiss, NULL);
}

ZTEST(comms_bridge, test_split_horizon_still_blocks_connected_subnet)
{
	can.netmask = KFSW_CSP_HOST_BITS - 2U;
	check_send(17, 16, &can, NULL);
	can.netmask = 0;
}

ZTEST_SUITE(comms_bridge, NULL, setup, NULL, NULL, NULL);
