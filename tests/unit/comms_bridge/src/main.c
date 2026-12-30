#include <string.h>
#include <zephyr/ztest.h>
#include <csp/csp.h>
#include <csp/csp_crc32.h>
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

/* Zero prefixes select routes explicitly; neither link declares a subnet. */
static csp_iface_t can = {.name = "CAN", .addr = 2, .netmask = 0, .nexthop = capture};
static csp_iface_t kiss = {.name = "KISS", .addr = 2, .netmask = 0, .nexthop = capture};

static void *setup(void)
{
	zassert_ok(kfsw_csp_init());
	csp_iflist_add(&can);
	csp_iflist_add(&kiss);
	zassert_ok(kfsw_csp_route_table_apply("17 CAN,16 KISS,0/0 KISS"));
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

static void receive_ping(uint16_t src, uint8_t sport, csp_iface_t *ingress)
{
	csp_packet_t *packet = csp_buffer_get(1);

	zassert_not_null(packet);
	packet->id = (csp_id_t){
		.src = src, .dst = 2, .dport = CSP_PING, .sport = sport, .flags = CSP_FCRC32};
	packet->length = 1;
	packet->data[0] = 42;
	zassert_ok(csp_crc32_append(packet));
	csp_qfifo_write(packet, ingress, NULL);
	zassert_ok(csp_route_work());
}

ZTEST(comms_bridge, test_ping_between_service_ports_is_not_answered)
{
	int free_buffers = csp_buffer_remaining();
	unsigned int before = sent;

	/* From another node, the answer would be a new request to that node. */
	receive_ping(17, CSP_PING, &can);
	receive_ping(16, CSP_UPTIME, &kiss);
	zassert_equal(sent, before);

	/* From this node's own address, the answer would come back over the loopback. */
	receive_ping(2, CSP_PING, &can);
	zassert_equal(csp_route_work(), CSP_ERR_TIMEDOUT, "the node answered itself");
	zassert_equal(csp_buffer_remaining(), free_buffers);
}

ZTEST(comms_bridge, test_ping_from_a_client_port_is_answered)
{
	unsigned int before = sent;

	receive_ping(17, CSP_UPTIME + 1, &can);
	zassert_equal(sent, before + 1U);
	zassert_equal(source, 2);
	zassert_equal(destination, 17);
}

ZTEST_SUITE(comms_bridge, NULL, setup, NULL, NULL, NULL);
