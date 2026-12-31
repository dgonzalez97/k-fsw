#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/ztest.h>

#include <csp/csp.h>
#include <csp/csp_buffer.h>
#include <csp/csp_iflist.h>
#include <kfsw/comms/csp.h>

#include "csp_conn.h"

#define SYN 0x08U
#define ACK 0x04U
#define RST 0x01U

#define NODE CONFIG_KFSW_CSP_ADDRESS
#define PEER 42U
#define PORT 12U
#define PEER_PORT 40U
#define PEER_ISS 1000U

/* csp_buffer_get() keeps the last two buffers back. */
#define RESERVE 2

/* Longer than any connection timeout the stack accepts from a peer. */
#define SETTLE K_SECONDS(130)

struct rdp_header {
	uint8_t flags;
	uint16_t seq;
	uint16_t ack;
} __packed;

struct options {
	uint32_t window;
	uint32_t conn_timeout;
	uint32_t packet_timeout;
	uint32_t delayed_acks;
	uint32_t ack_timeout;
	uint32_t ack_delay_count;
};

/* What a standard libcsp peer sends. */
static const struct options standard = {4, 10000, 1000, 1, 250, 2};

struct frame {
	uint8_t flags;
	uint16_t seq;
	uint16_t ack;
	uint8_t sport;
	size_t payload;
};

static struct frame frames[128];
static atomic_t frame_count;
static csp_socket_t listener;
static csp_packet_t *held[CSP_BUFFER_COUNT];
static size_t held_count;
static K_THREAD_STACK_DEFINE(worker_stack, 4096);
static struct k_thread worker;

static int peer_tx(csp_iface_t *iface, uint16_t via, csp_packet_t *packet, int from_me)
{
	ARG_UNUSED(iface);
	ARG_UNUSED(via);
	ARG_UNUSED(from_me);
	const struct rdp_header *header =
		(const void *)&packet->data[packet->length - sizeof(*header)];
	size_t index = (size_t)atomic_inc(&frame_count);

	if (index < ARRAY_SIZE(frames)) {
		frames[index] = (struct frame){
			.flags = header->flags & 0x0fU,
			.seq = sys_be16_to_cpu(header->seq),
			.ack = sys_be16_to_cpu(header->ack),
			.sport = packet->id.sport,
			.payload = packet->length - sizeof(*header),
		};
	}
	csp_buffer_free(packet);
	return CSP_ERR_NONE;
}

static csp_iface_t peer = {.name = "PEER", .addr = NODE, .netmask = 14, .nexthop = peer_tx};

/* Frames sent with exactly these flags; the last one is copied out. */
static unsigned int sent_with(uint8_t flags, struct frame *last)
{
	unsigned int count = 0U;

	for (size_t i = 0U; i < MIN((size_t)atomic_get(&frame_count), ARRAY_SIZE(frames)); i++) {
		if (frames[i].flags == flags) {
			count++;
			if (last != NULL) {
				*last = frames[i];
			}
		}
	}
	return count;
}

static csp_packet_t *new_packet(uint8_t sport, uint8_t dport, size_t length)
{
	csp_packet_t *packet = csp_buffer_get(0);

	zassert_not_null(packet);
	packet->id = (csp_id_t){.pri = CSP_PRIO_NORM,
				.src = PEER,
				.dst = NODE,
				.sport = sport,
				.dport = dport,
				.flags = CSP_FRDP};
	packet->length = length;
	memset(packet->data, 0, length);
	return packet;
}

static void deliver(csp_packet_t *packet)
{
	csp_qfifo_write(packet, &peer, NULL);
	k_sleep(K_MSEC(20));
}

static void add_header(csp_packet_t *packet, uint8_t flags, uint16_t seq, uint16_t ack)
{
	const struct rdp_header header = {
		.flags = flags, .seq = sys_cpu_to_be16(seq), .ack = sys_cpu_to_be16(ack)};

	memcpy(&packet->data[packet->length], &header, sizeof(header));
	packet->length += sizeof(header);
}

static void inject(uint8_t sport, uint8_t dport, uint8_t flags, uint16_t seq, uint16_t ack,
		   size_t payload)
{
	csp_packet_t *packet = new_packet(sport, dport, payload);

	if (payload > 0U) {
		packet->data[0] = (uint8_t)seq;
	}
	add_header(packet, flags, seq, ack);
	deliver(packet);
}

static csp_packet_t *new_syn(uint8_t sport, const struct options *options)
{
	csp_packet_t *packet = new_packet(sport, PORT, 0U);

	for (size_t i = 0U; i < sizeof(*options) / sizeof(uint32_t); i++) {
		packet->data32[i] = sys_cpu_to_be32(((const uint32_t *)options)[i]);
	}
	packet->length = sizeof(*options);
	add_header(packet, SYN, PEER_ISS, 0U);
	return packet;
}

static size_t open_connections(void)
{
	size_t size;
	size_t count = 0U;
	const csp_conn_t *connections = csp_conn_get_array(&size);

	for (size_t i = 0U; i < size; i++) {
		count += connections[i].state != CONN_CLOSED ? 1U : 0U;
	}
	return count;
}

static void hold_buffers_until(int remaining)
{
	while (csp_buffer_remaining() > remaining) {
		held[held_count] = csp_buffer_get(0);
		zassert_not_null(held[held_count]);
		held_count++;
	}
	zassert_equal(csp_buffer_remaining(), remaining);
}

static void release_buffers(void)
{
	while (held_count > 0U) {
		csp_buffer_free(held[--held_count]);
	}
}

/* Open a connection from the peer. Returns the sequence number the node will use next. */
static uint16_t handshake(uint8_t sport, const struct options *options)
{
	struct frame reply = {0};

	deliver(new_syn(sport, options));
	zassert_true(sent_with(SYN | ACK, &reply) > 0U, "the SYN got no answer");
	inject(sport, PORT, ACK, PEER_ISS + 1U, reply.seq, 0U);
	return reply.seq + 1U;
}

static csp_conn_t *accept_peer(const struct options *options, uint16_t *next)
{
	*next = handshake(PEER_PORT, options);
	csp_conn_t *connection = csp_accept(&listener, 100);

	zassert_not_null(connection);
	return connection;
}

static void send_worker(void *connection, void *count, void *b)
{
	ARG_UNUSED(b);
	for (uintptr_t i = 0U; i < (uintptr_t)count; i++) {
		csp_packet_t *packet = csp_buffer_get(0);

		if (packet == NULL) {
			return;
		}
		packet->length = 1U;
		packet->data[0] = (uint8_t)i;
		csp_send(connection, packet);
	}
}

static void send_packet_worker(void *connection, void *packet, void *c)
{
	ARG_UNUSED(c);
	csp_send(connection, packet);
}

static void start_worker(k_thread_entry_t entry, void *a, void *b)
{
	k_thread_create(&worker, worker_stack, K_THREAD_STACK_SIZEOF(worker_stack), entry, a, b,
			NULL, K_PRIO_PREEMPT(5), 0, K_NO_WAIT);
}

static void open_listener(void)
{
	memset(&listener, 0, sizeof(listener));
	zassert_ok(csp_listen(&listener, 4));
	zassert_ok(csp_bind(&listener, PORT));
}

ZTEST(comms_rdp, test_a_server_port_in_use_is_refused_and_can_be_tried_again)
{
	static csp_socket_t second;

	zassert_equal(kfsw_csp_listen(&second, PORT, CSP_SO_CRC32REQ), -EADDRINUSE);
	zassert_ok(csp_socket_close(&listener));
	zassert_ok(kfsw_csp_listen(&second, PORT, CSP_SO_CRC32REQ));
	zassert_equal(second.opts, CSP_SO_CRC32REQ);
	csp_conn_t *client = csp_connect(CSP_PRIO_NORM, NODE, PORT, 0, CSP_O_CRC32);
	csp_packet_t *packet = csp_buffer_get(0);

	zassert_not_null(client);
	zassert_not_null(packet);
	packet->length = 1U;
	csp_send(client, packet);
	csp_conn_t *server = csp_accept(&second, 100);

	zassert_not_null(server, "the reopened port took no connection");
	csp_close(client);
	csp_close(server);
	zassert_ok(csp_socket_close(&second));
	open_listener();
}

/* The connection must be refused cleanly, not lose a buffer on every try. */
ZTEST(comms_rdp, test_connect_without_buffers_returns_every_buffer)
{
	hold_buffers_until(RESERVE + 1);
	zassert_is_null(csp_connect(CSP_PRIO_NORM, PEER, PORT, 0, CSP_O_RDP));
	zassert_equal(csp_buffer_remaining(), RESERVE + 1, "the SYN buffer leaked");
}

ZTEST(comms_rdp, test_syn_that_could_not_be_answered_can_be_repeated)
{
	hold_buffers_until(RESERVE + 2);
	csp_packet_t *syn = new_syn(PEER_PORT, &standard);

	deliver(syn);
	zassert_equal(sent_with(SYN | ACK, NULL), 0U);
	zassert_equal(csp_buffer_remaining(), RESERVE + 2);
	release_buffers();
	deliver(new_syn(PEER_PORT, &standard));
	zassert_equal(sent_with(SYN | ACK, NULL), 1U, "the repeated SYN was ignored");
}

ZTEST(comms_rdp, test_short_buffer_supply_does_not_skip_a_packet)
{
	csp_conn_t *client = csp_connect(CSP_PRIO_NORM, NODE, PORT, 0, CSP_O_RDP);

	zassert_not_null(client);
	k_sleep(K_MSEC(20));
	csp_conn_t *server = csp_accept(&listener, 100);

	zassert_not_null(server);
	csp_packet_t *first = csp_buffer_get(0);

	zassert_not_null(first);
	first->length = 1U;
	first->data[0] = 'A';
	hold_buffers_until(RESERVE);
	start_worker(send_packet_worker, client, first);
	k_sleep(K_MSEC(50));
	release_buffers();
	zassert_ok(k_thread_join(&worker, K_SECONDS(15)));

	csp_packet_t *second = csp_buffer_get(0);

	second->length = 1U;
	second->data[0] = 'B';
	csp_send(client, second);
	for (const char *expected = "AB"; *expected != '\0'; expected++) {
		csp_packet_t *packet = csp_read(server, 2000);

		zassert_not_null(packet);
		zassert_equal(packet->data[0], *expected, "a packet was skipped in silence");
		csp_buffer_free(packet);
	}
	csp_close(client);
	csp_close(server);
}

/* A packet that cannot be sent ends the connection, so both sides can tell. */
ZTEST(comms_rdp, test_send_without_buffers_ends_with_a_closed_connection)
{
	uint16_t next;
	csp_conn_t *connection = accept_peer(&standard, &next);
	csp_packet_t *packet = csp_buffer_get(0);

	packet->length = 1U;
	hold_buffers_until(RESERVE);
	start_worker(send_packet_worker, connection, packet);
	zassert_ok(k_thread_join(&worker, K_SECONDS(15)));
	zassert_false(csp_conn_is_active(connection));
	release_buffers();
	csp_close(connection);
}

ZTEST(comms_rdp, test_peer_that_never_acknowledges_cannot_hold_a_sender)
{
	uint16_t next;
	csp_conn_t *connection = accept_peer(&standard, &next);

	start_worker(send_worker, connection, (void *)8);
	/* The old acknowledgment repeated keeps the connection itself alive. */
	for (int i = 0; i < 100; i++) {
		inject(PEER_PORT, PORT, ACK, PEER_ISS + 1U, next - 1U, 0U);
		k_sleep(K_MSEC(180));
	}
	int joined = k_thread_join(&worker, K_NO_WAIT);

	if (joined != 0) {
		k_thread_abort(&worker);
	}
	csp_close(connection);
	zassert_ok(joined, "csp_send() was still waiting after 20 s");
}

ZTEST(comms_rdp, test_zero_window_from_peer_still_lets_the_node_answer)
{
	struct options options = standard;
	struct frame data = {0};
	uint16_t next;

	options.window = 0U;
	csp_conn_t *connection = accept_peer(&options, &next);

	start_worker(send_worker, connection, (void *)1);
	k_sleep(K_MSEC(200));
	unsigned int sent = sent_with(ACK, &data);

	k_thread_abort(&worker);
	csp_close(connection);
	zassert_true(sent > 0U && data.payload == 1U && data.seq == next, "the answer never left");
}

/* The retransmission queue has a fixed size, whatever window the peer asks for. */
ZTEST(comms_rdp, test_wide_peer_window_is_limited_and_its_data_accepted)
{
	struct options options = standard;
	bool seen[CSP_RDP_MAX_WINDOW + 1] = {0};
	uint16_t next;

	options.window = 1000U;
	csp_conn_t *connection = accept_peer(&options, &next);

	for (uint16_t i = 1U; i <= 10U; i++) {
		inject(PEER_PORT, PORT, ACK, PEER_ISS + i, next - 1U, 1U);
	}
	for (uint16_t i = 1U; i <= 10U; i++) {
		csp_packet_t *packet = csp_read(connection, 0);

		zassert_not_null(packet);
		zassert_equal(packet->data[0], (uint8_t)(PEER_ISS + i));
		csp_buffer_free(packet);
	}

	atomic_clear(&frame_count);
	start_worker(send_worker, connection, (void *)12);
	k_sleep(K_MSEC(500));
	k_thread_abort(&worker);
	csp_close(connection);
	for (size_t i = 0U; i < MIN((size_t)atomic_get(&frame_count), ARRAY_SIZE(frames)); i++) {
		if (frames[i].payload == 0U) {
			continue;
		}
		uint16_t offset = frames[i].seq - next;

		zassert_true(offset < CSP_RDP_MAX_WINDOW, "packet %u is beyond the window", offset);
		seen[offset] = true;
	}
	for (size_t i = 0U; i < CSP_RDP_MAX_WINDOW; i++) {
		zassert_true(seen[i]);
	}
}

ZTEST(comms_rdp, test_unfinished_connections_do_not_keep_every_slot)
{
	const struct options endless = {4, INT32_MAX, INT32_MAX, 1, INT32_MAX, UINT32_MAX};

	for (uint8_t i = 0U; i < CSP_CONN_MAX; i++) {
		deliver(new_syn(PEER_PORT + i, &endless));
	}
	zassert_equal(open_connections(), CSP_CONN_MAX);
	k_sleep(K_SECONDS(61));
	zassert_equal(open_connections(), 0U, "the peer's timeout was taken as given");
}

ZTEST(comms_rdp, test_truncated_packets_open_nothing)
{
	int free_before = csp_buffer_remaining();

	/* A header alone, then less than a header. */
	inject(PEER_PORT, PORT, SYN, PEER_ISS, 0U, 0U);
	deliver(new_packet(PEER_PORT + 1U, PORT, 3U));
	deliver(new_packet(PEER_PORT + 2U, PORT, 0U));
	zassert_equal(sent_with(SYN | ACK, NULL), 0U);
	zassert_equal(open_connections(), 0U);
	zassert_equal(csp_buffer_remaining(), free_before);

	/* A stray one does not disturb a connection that is open. */
	uint16_t next;
	csp_conn_t *connection = accept_peer(&standard, &next);

	deliver(new_packet(PEER_PORT, PORT, 3U));
	zassert_true(csp_conn_is_active(connection));
	inject(PEER_PORT, PORT, ACK, PEER_ISS + 1U, next - 1U, 1U);
	csp_packet_t *packet = csp_read(connection, 0);

	zassert_not_null(packet);
	csp_buffer_free(packet);
	csp_close(connection);
}

static csp_conn_t *connected;

static void connect_worker(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	connected = csp_connect(CSP_PRIO_NORM, PEER, PORT, 0, CSP_O_RDP);
}

/* A peer that still has the old connection answers a new SYN with a reset. */
ZTEST(comms_rdp, test_old_reset_does_not_cancel_a_new_connection)
{
	struct frame syn = {0};
	size_t size;
	const csp_conn_t *connections = csp_conn_get_array(&size);
	uint16_t in_sequence = 0U;

	connected = NULL;
	start_worker(connect_worker, NULL, NULL);
	k_sleep(K_MSEC(50));
	zassert_equal(sent_with(SYN, &syn), 1U);
	for (size_t i = 0U; i < size; i++) {
		if (connections[i].state != CONN_CLOSED) {
			in_sequence = connections[i].rdp.rcv_cur + 1U;
		}
	}
	inject(PORT, syn.sport, RST | ACK, in_sequence + 7U, syn.seq + 100U, 0U);
	inject(PORT, syn.sport, RST | ACK, in_sequence, syn.seq + 100U, 0U);
	k_sleep(K_MSEC(1500));
	zassert_true(sent_with(SYN, NULL) >= 2U, "the SYN was not sent again");
	inject(PORT, syn.sport, SYN | ACK, PEER_ISS, syn.seq, 0U);
	zassert_ok(k_thread_join(&worker, K_SECONDS(15)));
	zassert_not_null(connected);
	csp_close(connected);
}

ZTEST(comms_rdp, test_socket_close_ends_connections_nobody_accepted)
{
	/* One waits for accept, one is halfway through its handshake, one is plain CSP. */
	int free_before = csp_buffer_remaining();

	(void)handshake(PEER_PORT, &standard);
	deliver(new_syn(PEER_PORT + 1U, &standard));
	csp_packet_t *plain = new_packet(PEER_PORT + 2U, PORT, 4U);

	plain->id.flags = 0U;
	deliver(plain);
	zassert_equal(open_connections(), 3U);

	zassert_ok(csp_socket_close(&listener));
	size_t size;
	const csp_conn_t *connections = csp_conn_get_array(&size);

	for (size_t i = 0U; i < size; i++) {
		zassert_true(connections[i].state == CONN_CLOSED ||
				     connections[i].dest_socket != &listener,
			     "a connection still points at the closed socket");
	}
	k_sleep(K_SECONDS(25));
	zassert_equal(open_connections(), 0U, "a connection slot was lost");
	zassert_equal(csp_buffer_remaining(), free_before);
}

static void *setup(void)
{
	zassert_ok(kfsw_csp_init());
	csp_iflist_add(&peer);
	zassert_ok(kfsw_csp_route_table_apply("0/0 PEER"));
	zassert_ok(kfsw_csp_start());
	return NULL;
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	open_listener();
	atomic_clear(&frame_count);
}

/* No test inherits a connection, a retransmission or a held buffer. */
static void after(void *fixture)
{
	csp_conn_t *connection;

	ARG_UNUSED(fixture);
	release_buffers();
	while (listener.rx_queue != NULL && (connection = csp_accept(&listener, 0)) != NULL) {
		csp_close(connection);
	}
	(void)csp_socket_close(&listener);
	k_sleep(SETTLE);
}

ZTEST_SUITE(comms_rdp, NULL, setup, before, after, NULL);
