#include <errno.h>
#include <string.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/irq_offload.h>
#include <zephyr/ztest.h>
#include <csp/csp.h>
#include <csp/csp_buffer.h>
#include <csp/csp_id.h>
#include "csp_buffer_private.h"
#include "uart_irq.h"
#include "uart_link.h"

struct fake_uart {
	uart_irq_callback_user_data_t callback;
	void *callback_data;
	bool tx_enabled;
	bool disabled_after_release;
	bool synchronous_tx;
	bool fifo_full;
	unsigned int enable_callbacks;
	bool rx_enabled;
	bool wire_idle;
	int fill_limit;
	int largest_request;
	bool overreport;
	int complete_error;
	int poll_error;
	int rx_error;
	unsigned int poll_out_calls;
	unsigned int fifo_read_calls;
	unsigned int rx_ready_calls;
	unsigned int poll_in_calls;
	unsigned int fifo_fill_calls;
	uint8_t wire[8192];
	size_t wire_length;
	uint8_t input[2048];
	size_t input_length;
	size_t input_offset;
};

static struct fake_uart hardware[2];
static struct kfsw_uart_irq transports[2];
static csp_iface_t interfaces[2];
static csp_kiss_interface_data_t kiss[2];
static uint8_t reference[8192];
static size_t reference_length;
static uint8_t received[4096];
static size_t received_length;
static size_t largest_rx_batch;
static struct k_work_sync work_sync;
static bool parse_received;
static size_t decoded_packets;
static size_t decoded_length;
static K_SEM_DEFINE(encoder_held, 0, 1);
static K_SEM_DEFINE(encoder_release, 0, 1);
static K_THREAD_STACK_DEFINE(locker_stack, 1024);
static struct k_thread locker_thread;
static int interrupt_send_result;
static bool interrupt_during_encode;

static struct fake_uart *fake(const struct device *device)
{
	return device->data;
}

static int poll_in(const struct device *device, uint8_t *byte)
{
	struct fake_uart *state = fake(device);

	zassert_false(k_is_in_isr());
	state->poll_in_calls++;
	if (state->poll_error != 0) {
		return state->poll_error;
	}
	if (state->input_offset == state->input_length) {
		return -1;
	}
	*byte = state->input[state->input_offset++];
	return 0;
}

static void poll_out(const struct device *device, uint8_t byte)
{
	ARG_UNUSED(byte);
	fake(device)->poll_out_calls++;
}

static int fifo_read(const struct device *device, uint8_t *bytes, int size)
{
	ARG_UNUSED(bytes);
	ARG_UNUSED(size);
	fake(device)->fifo_read_calls++;
	return 0;
}

static int fifo_fill(const struct device *device, const uint8_t *bytes, int size)
{
	struct fake_uart *state = fake(device);
	int count = MIN(size, state->fill_limit);

	zassert_true(k_is_in_isr() || state->synchronous_tx);
	state->fifo_fill_calls++;
	state->largest_request = MAX(state->largest_request, size);
	if (state->overreport) {
		return size + 1;
	}
	if (count > 0) {
		zassert_true(state->wire_length + count <= sizeof(state->wire));
		memcpy(&state->wire[state->wire_length], bytes, (size_t)count);
		state->wire_length += (size_t)count;
	}
	return count;
}

static void tx_enable(const struct device *device)
{
	struct fake_uart *state = fake(device);

	state->tx_enabled = true;
	if (state->synchronous_tx) {
		unsigned int key = irq_lock();
		unsigned int calls = 0U;

		/* PL011 holds its callback spinlock for each synchronous invocation. */
		while (state->tx_enabled) {
			zassert_true(++calls <= 1024U, "TX enable never disabled TX");
			state->enable_callbacks++;
			state->callback(device, state->callback_data);
		}
		irq_unlock(key);
	}
}
static void tx_disable(const struct device *device)
{
	struct fake_uart *state = fake(device);
	struct kfsw_uart_irq *transport = state->callback_data;

	if (transport != NULL && transport->tx_owner != NULL &&
	    atomic_get(transport->tx_owner) == KFSW_UART_TX_FREE) {
		state->disabled_after_release = true;
	}
	state->tx_enabled = false;
}
static void rx_enable(const struct device *device)
{
	fake(device)->rx_enabled = true;
}
static void rx_disable(const struct device *device)
{
	fake(device)->rx_enabled = false;
}
static int irq_update(const struct device *device)
{
	ARG_UNUSED(device);
	return 1;
}
static int tx_ready(const struct device *device)
{
	return fake(device)->tx_enabled && !fake(device)->fifo_full;
}
static int rx_ready(const struct device *device)
{
	fake(device)->rx_ready_calls++;
	return 1;
}
static int tx_complete(const struct device *device)
{
	return fake(device)->complete_error ?: fake(device)->wire_idle;
}
static int error_check(const struct device *device)
{
	int error = fake(device)->rx_error;
	fake(device)->rx_error = 0;
	return error;
}
static void set_callback(const struct device *device, uart_irq_callback_user_data_t callback,
			 void *data)
{
	fake(device)->callback = callback;
	fake(device)->callback_data = data;
}

static DEVICE_API(uart, fake_api) = {
	.poll_in = poll_in,
	.poll_out = poll_out,
	.err_check = error_check,
	.fifo_fill = fifo_fill,
	.fifo_read = fifo_read,
	.irq_tx_enable = tx_enable,
	.irq_tx_disable = tx_disable,
	.irq_tx_ready = tx_ready,
	.irq_tx_complete = tx_complete,
	.irq_rx_enable = rx_enable,
	.irq_rx_disable = rx_disable,
	.irq_rx_ready = rx_ready,
	.irq_update = irq_update,
	.irq_callback_set = set_callback,
};
static const struct device devices[2] = {
	{.name = "fake-a", .api = &fake_api, .data = &hardware[0]},
	{.name = "fake-b", .api = &fake_api, .data = &hardware[1]},
};

extern void __real_csp_kiss_rx(csp_iface_t *iface, const uint8_t *data, size_t length, void *woken);

void __wrap_csp_qfifo_write(csp_packet_t *out, csp_iface_t *iface, void *woken)
{
	ARG_UNUSED(iface);
	zassert_false(k_is_in_isr());
	zassert_is_null(woken);
	zassert_equal(out->id.dst, 8);
	decoded_packets++;
	decoded_length = out->length;
	for (size_t i = 0; i < out->length; i++) {
		zassert_equal(out->data[i], i % 2U == 0U ? 0xc0U : 0xdbU);
	}
	csp_buffer_free(out);
}

void __wrap_csp_kiss_rx(csp_iface_t *iface, const uint8_t *data, size_t length, void *woken)
{
	ARG_UNUSED(iface);
	zassert_false(k_is_in_isr());
	zassert_is_null(woken);
	zassert_true(length <= CONFIG_KFSW_CSP_UART_RX_BATCH_SIZE);
	zassert_true(received_length + length <= sizeof(received));
	memcpy(&received[received_length], data, length);
	received_length += length;
	largest_rx_batch = MAX(largest_rx_batch, length);
	if (parse_received) {
		__real_csp_kiss_rx(iface, data, length, woken);
	}
}

static void invoke_irq(const void *argument)
{
	const struct device *device = argument;
	fake(device)->callback(device, fake(device)->callback_data);
}

static void interrupt(size_t link)
{
	irq_offload(invoke_irq, &devices[link]);
}

extern void __real_csp_id_prepend(csp_packet_t *packet);

/* Service the published head after the sender selected its free tail. */
void __wrap_csp_id_prepend(csp_packet_t *packet)
{
	__real_csp_id_prepend(packet);
	if (interrupt_during_encode) {
		interrupt_during_encode = false;
		interrupt(0);
	}
}

static void flush_rx(size_t link)
{
	k_work_flush(&transports[link].rx_work, &work_sync);
}

static csp_packet_t *packet(size_t length)
{
	csp_packet_t *result = csp_buffer_get(0);

	zassert_not_null(result);
	result->id = (csp_id_t){.src = 7, .dst = 8, .dport = 1, .sport = 2};
	result->length = (uint16_t)length;
	for (size_t i = 0; i < length; i++) {
		result->data[i] = i % 2U == 0U ? 0xc0U : 0xdbU;
	}
	return result;
}

static int send_from(size_t link, size_t length, int from_me)
{
	csp_packet_t *out = packet(length);
	int result = interfaces[link].nexthop(&interfaces[link], 8, out, from_me);

	if (result != CSP_ERR_NONE) {
		csp_buffer_free(out);
	}
	return result;
}

static int send(size_t link, size_t length)
{
	return send_from(link, length, 1);
}

static int reference_tx(void *driver, const uint8_t *data, size_t length)
{
	ARG_UNUSED(driver);
	zassert_true(reference_length + length <= sizeof(reference));
	memcpy(&reference[reference_length], data, length);
	reference_length += length;
	return CSP_ERR_NONE;
}

static void drain(size_t link)
{
	hardware[link].wire_idle = true;
	for (size_t i = 0; i < 8192 && hardware[link].tx_enabled; i++) {
		interrupt(link);
	}
	zassert_false(hardware[link].tx_enabled);
	flush_rx(link);
}

ZTEST(comms_uart_irq, test_whole_frame_matches_libcsp_and_completes_only_at_idle)
{
	csp_kiss_interface_data_t reference_data = {.tx_func = reference_tx};
	csp_iface_t reference_iface = {.interface_data = &reference_data};
	int free_before = csp_buffer_remaining();
	const size_t length = CSP_BUFFER_SIZE - 4U;

	zassert_ok(csp_kiss_tx(&reference_iface, 8, packet(length), 1));
	zassert_ok(send(0, length));
	zassert_equal(csp_buffer_remaining(), free_before);
	zassert_equal(hardware[0].wire_length, 0U);
	zassert_equal(atomic_get(&transports[0].admitted), 1);
	while (hardware[0].wire_length < reference_length) {
		interrupt(0);
	}
	interrupt(0);
	zassert_equal(atomic_get(&transports[0].completed), 0);
	zassert_false(transports[0].retry_tx);
	zassert_true(hardware[0].tx_enabled);
	zassert_mem_equal(hardware[0].wire, reference, reference_length);
	hardware[0].wire_idle = true;
	interrupt(0);
	zassert_equal(atomic_get(&transports[0].completed), 1);
	zassert_false(hardware[0].tx_enabled);
	zassert_equal(hardware[0].poll_out_calls, 0);
}

ZTEST(comms_uart_irq, test_deep_fifo_gets_bounded_requests_and_the_entire_frame)
{
	csp_kiss_interface_data_t reference_data = {.tx_func = reference_tx};
	csp_iface_t reference_iface = {.interface_data = &reference_data};
	const size_t length = CSP_BUFFER_SIZE - 4U;

	hardware[0].fill_limit = sizeof(hardware[0].wire);
	zassert_ok(csp_kiss_tx(&reference_iface, 8, packet(length), 1));
	zassert_ok(send(0, length));
	drain(0);
	zassert_equal(hardware[0].largest_request, 32);
	zassert_equal(hardware[0].fifo_fill_calls, DIV_ROUND_UP(reference_length, 32U));
	zassert_equal(hardware[0].wire_length, reference_length);
	zassert_mem_equal(hardware[0].wire, reference, reference_length);
	zassert_equal(atomic_get(&transports[0].completed), 1);
}

ZTEST(comms_uart_irq, test_fifo_cannot_report_more_than_the_requested_chunk)
{
	hardware[0].overreport = true;
	zassert_ok(send(0, CSP_BUFFER_SIZE - 4U));
	interrupt(0);
	zassert_equal(hardware[0].largest_request, 32);
	zassert_equal(atomic_get(&transports[0].failed), 1);
	zassert_equal(atomic_get(&transports[0].last_error), -EIO);
	zassert_false(hardware[0].tx_enabled);
}

ZTEST(comms_uart_irq, test_pl011_busy_beyond_rx_fifo_time_allows_rx_and_completion)
{
	struct fake_uart *state = &hardware[0];
	csp_kiss_interface_data_t reference_data = {.tx_func = reference_tx};
	csp_iface_t reference_iface = {.interface_data = &reference_data};

	state->synchronous_tx = true;
	state->fill_limit = 32;
	zassert_ok(csp_kiss_tx(&reference_iface, 8, packet(CSP_BUFFER_SIZE - 4U), 1));
	zassert_ok(send(0, CSP_BUFFER_SIZE - 4U));
	zassert_equal(state->enable_callbacks, 1U);
	zassert_false(state->tx_enabled);
	zassert_equal(state->wire_length, 32U);
	state->fifo_full = true;
	/* A 32-byte RX FIFO fills in 2.8 ms at 115200 baud, 8N1. */
	for (size_t i = 0; i < 10U; i++) {
		state->input[state->input_length++] = (uint8_t)i;
		interrupt(0);
		k_sleep(K_MSEC(1));
		flush_rx(0);
		zassert_equal(received_length, i + 1U);
		zassert_true(state->rx_enabled);
	}
	zassert_equal(atomic_get(&transports[0].completed), 0);
	zassert_equal(atomic_get(&transports[0].failed), 0);
	state->fifo_full = false;
	for (int i = 0; i < 40 && state->wire_length < reference_length; i++) {
		k_sleep(K_MSEC(1));
	}
	zassert_equal(state->wire_length, reference_length);
	zassert_mem_equal(state->wire, reference, reference_length);
	k_sleep(K_MSEC(10));
	zassert_equal(atomic_get(&transports[0].completed), 0);
	state->wire_idle = true;
	k_sleep(K_MSEC(5));
	zassert_equal(atomic_get(&transports[0].completed), 1);
	zassert_false(state->tx_enabled);
}

ZTEST(comms_uart_irq, test_pl011_rx_interrupts_do_not_postpone_tx_retries)
{
	hardware[0].synchronous_tx = true;
	hardware[0].fill_limit = 32;
	hardware[0].wire_idle = true;
	zassert_ok(send(0, CSP_BUFFER_SIZE - 4U));
	for (int i = 0; i < 500 && atomic_get(&transports[0].completed) == 0; i++) {
		interrupt(0);
		k_sleep(K_USEC(100));
	}
	zassert_equal(atomic_get(&transports[0].completed), 1);
	zassert_equal(atomic_get(&transports[0].failed), 0);
}

ZTEST(comms_uart_irq, test_pl011_stuck_busy_deadline_still_runs)
{
	hardware[0].synchronous_tx = true;
	hardware[0].fill_limit = 32;
	for (size_t i = 0; i < CONFIG_KFSW_CSP_UART_TX_QUEUE_DEPTH; i++) {
		zassert_ok(send(0, 8));
	}
	k_sleep(K_MSEC(CONFIG_KFSW_CSP_UART_TX_DEADLINE_MS + 10));
	zassert_equal(atomic_get(&transports[0].failed), CONFIG_KFSW_CSP_UART_TX_QUEUE_DEPTH);
	zassert_equal(atomic_get(&transports[0].last_error), -ETIMEDOUT);
	zassert_false(hardware[0].tx_enabled);
	unsigned int calls = hardware[0].enable_callbacks;

	k_sleep(K_MSEC(5));
	zassert_equal(hardware[0].enable_callbacks, calls);
	zassert_equal(send(0, 8), CSP_ERR_TX);
}

static void fill_queue(void)
{
	for (size_t i = 0; i < CONFIG_KFSW_CSP_UART_TX_QUEUE_DEPTH; i++) {
		zassert_ok(send(0, 8));
	}
}

ZTEST(comms_uart_irq, test_full_queue_refuses_whole_frame_and_preserves_ownership)
{
	int free_before = csp_buffer_remaining();
	int64_t start;

	fill_queue();
	/* A forwarded packet comes from the router, which never waits. */
	start = k_uptime_get();
	zassert_equal(send_from(0, 8, 0), CSP_ERR_TX);
	zassert_true(k_uptime_get() - start < 20);
	zassert_equal(atomic_get(&transports[0].rejected), 1);
	zassert_equal(hardware[0].wire_length, 0U);
	zassert_equal(csp_buffer_remaining(), free_before);
	drain(0);
	zassert_equal(atomic_get(&transports[0].completed), CONFIG_KFSW_CSP_UART_TX_QUEUE_DEPTH);
}

static void drain_link(struct k_timer *timer)
{
	ARG_UNUSED(timer);
	hardware[0].wire_idle = true;
	if (hardware[0].tx_enabled) {
		hardware[0].callback(&devices[0], hardware[0].callback_data);
	}
}
static K_TIMER_DEFINE(drain_timer, drain_link, NULL);

ZTEST(comms_uart_irq, test_local_sender_waits_for_a_free_frame)
{
	const unsigned int frames = CONFIG_KFSW_CSP_UART_TX_QUEUE_DEPTH * 5U;

	/* The link sends while an answer longer than the queue is produced. */
	k_timer_start(&drain_timer, K_USEC(200), K_USEC(200));
	for (unsigned int i = 0; i < frames; i++) {
		zassert_ok(send(0, 8), "frame %u was lost", i);
	}
	k_sleep(K_MSEC(CONFIG_KFSW_CSP_UART_TX_DEADLINE_MS));
	k_timer_stop(&drain_timer);
	zassert_equal(atomic_get(&transports[0].rejected), 0);
	zassert_equal(atomic_get(&transports[0].completed), frames);
}

ZTEST(comms_uart_irq, test_wait_for_a_free_frame_is_bounded)
{
	int64_t start;
	int64_t waited;

	fill_queue();
	start = k_uptime_get();
	zassert_equal(send(0, 8), CSP_ERR_TX);
	waited = k_uptime_get() - start;
	/* The link stops first when a frame outlives its deadline. */
	zassert_between_inclusive(
		waited,
		MIN(CONFIG_KFSW_CSP_UART_TX_SLOT_WAIT_MS, CONFIG_KFSW_CSP_UART_TX_DEADLINE_MS) - 2,
		CONFIG_KFSW_CSP_UART_TX_SLOT_WAIT_MS + 5);
	zassert_equal(atomic_get(&transports[0].rejected), 1);
}

ZTEST(comms_uart_irq, test_invalid_size_is_rejected)
{
	csp_packet_t *out = packet(0);

	out->length = CSP_BUFFER_SIZE + 1U;
	zassert_equal(kfsw_uart_irq_send(&interfaces[0], 8, out, 1), CSP_ERR_INVAL);
	csp_buffer_free(out);
	zassert_equal(atomic_get(&transports[0].rejected), 1);
	zassert_equal(hardware[0].wire_length, 0U);
}

ZTEST(comms_uart_irq, test_kiss_tx_rejects_missing_crc_space_before_first_byte)
{
	csp_kiss_interface_data_t reference_data = {.tx_func = reference_tx};
	csp_iface_t reference_iface = {.interface_data = &reference_data};
	int free_before = csp_buffer_remaining();
	csp_packet_t *out = packet(CSP_BUFFER_SIZE - 3U);

	zassert_equal(csp_kiss_tx(&reference_iface, 8, out, 1), CSP_ERR_TX);
	zassert_equal(reference_length, 0);
	zassert_equal(csp_buffer_remaining(), free_before - 1);
	csp_buffer_free(out);
	zassert_equal(csp_buffer_remaining(), free_before);
}

static void hold_encoder(void *unused1, void *unused2, void *unused3)
{
	ARG_UNUSED(unused1);
	ARG_UNUSED(unused2);
	ARG_UNUSED(unused3);
	zassert_ok(k_mutex_lock(&transports[0].encoder_lock, K_FOREVER));
	k_sem_give(&encoder_held);
	zassert_ok(k_sem_take(&encoder_release, K_SECONDS(1)));
	k_mutex_unlock(&transports[0].encoder_lock);
}

ZTEST(comms_uart_irq, test_encoder_contention_has_a_bounded_wait_and_other_link_progresses)
{
	k_thread_create(&locker_thread, locker_stack, K_THREAD_STACK_SIZEOF(locker_stack),
			hold_encoder, NULL, NULL, NULL, K_PRIO_PREEMPT(1), 0, K_NO_WAIT);
	zassert_ok(k_sem_take(&encoder_held, K_SECONDS(1)));
	int64_t start = k_uptime_get();
	int result = send(0, 8);
	int64_t elapsed = k_uptime_get() - start;
	int forwarded = send_from(0, 8, 0);

	k_sem_give(&encoder_release);
	zassert_ok(k_thread_join(&locker_thread, K_SECONDS(1)));
	zassert_equal(result, CSP_ERR_TX);
	zassert_equal(forwarded, CSP_ERR_TX);
	zassert_true(elapsed <=
		     k_ticks_to_ms_ceil64(
			     k_ms_to_ticks_ceil32(CONFIG_KFSW_CSP_UART_TX_CALLER_WAIT_MS) + 1U));
	zassert_equal(atomic_get(&transports[0].rejected), 2);
	zassert_equal(transports[0].count, 0U);
	zassert_ok(send(1, 8));
	drain(1);
	zassert_equal(atomic_get(&transports[1].completed), 1);
}

static void hold_encoder_briefly(void *unused1, void *unused2, void *unused3)
{
	ARG_UNUSED(unused1);
	ARG_UNUSED(unused2);
	ARG_UNUSED(unused3);
	zassert_ok(k_mutex_lock(&transports[0].encoder_lock, K_FOREVER));
	/* The router preempts the sender here, in the middle of its frame. */
	k_sem_give(&encoder_held);
	k_busy_wait(500);
	k_mutex_unlock(&transports[0].encoder_lock);
}

ZTEST(comms_uart_irq, test_router_reply_survives_a_sender_that_is_encoding)
{
	int priority = k_thread_priority_get(k_current_get());

	k_thread_priority_set(k_current_get(), K_PRIO_PREEMPT(0));
	k_thread_create(&locker_thread, locker_stack, K_THREAD_STACK_SIZEOF(locker_stack),
			hold_encoder_briefly, NULL, NULL, NULL, K_PRIO_PREEMPT(5), 0, K_NO_WAIT);
	zassert_ok(k_sem_take(&encoder_held, K_SECONDS(1)));
	int result = send_from(0, 8, 0);

	zassert_ok(k_thread_join(&locker_thread, K_SECONDS(1)));
	k_thread_priority_set(k_current_get(), priority);
	zassert_ok(result);
	zassert_equal(atomic_get(&transports[0].rejected), 0);
	drain(0);
}

static K_MUTEX_DEFINE(order_lock);
static bool local_locked;

static void lock_as_local_sender(void *unused1, void *unused2, void *unused3)
{
	ARG_UNUSED(unused1);
	ARG_UNUSED(unused2);
	ARG_UNUSED(unused3);
	local_locked = kfsw_uart_irq_lock_sender(&transports[0], &order_lock, K_FOREVER, 1);
	k_mutex_unlock(&order_lock);
}

ZTEST(comms_uart_irq, test_sender_waiting_for_a_frame_does_not_hold_its_lock)
{
	fill_queue();
	local_locked = false;
	k_thread_create(&locker_thread, locker_stack, K_THREAD_STACK_SIZEOF(locker_stack),
			lock_as_local_sender, NULL, NULL, NULL, K_PRIO_PREEMPT(1), 0, K_NO_WAIT);
	k_sleep(K_MSEC(5));
	zassert_false(local_locked);
	/* What the router does while a local sender waits for room. */
	zassert_true(kfsw_uart_irq_lock_sender(&transports[0], &order_lock, K_NO_WAIT, 0));
	k_mutex_unlock(&order_lock);
	drain(0);
	zassert_ok(k_thread_join(&locker_thread, K_SECONDS(1)));
	zassert_true(local_locked);
}

static void send_from_interrupt(const void *argument)
{
	interrupt_send_result = kfsw_uart_irq_send(&interfaces[0], 8, (csp_packet_t *)argument, 1);
}

ZTEST(comms_uart_irq, test_interrupt_caller_is_rejected_without_consuming_packet)
{
	int free_before = csp_buffer_remaining();
	csp_packet_t *out = packet(8);

	irq_offload(send_from_interrupt, out);
	zassert_equal(interrupt_send_result, CSP_ERR_TX);
	zassert_equal(csp_buffer_remaining(), free_before - 1);
	csp_buffer_free(out);
	zassert_equal(atomic_get(&transports[0].rejected), 1);
	zassert_false(hardware[0].tx_enabled);
}

ZTEST(comms_uart_irq, test_queued_frames_keep_fifo_order)
{
	csp_kiss_interface_data_t reference_data = {.tx_func = reference_tx};
	csp_iface_t reference_iface = {.interface_data = &reference_data};

	for (size_t i = 0; i < CONFIG_KFSW_CSP_UART_TX_QUEUE_DEPTH; i++) {
		zassert_ok(csp_kiss_tx(&reference_iface, 8, packet(i + 1U), 1));
		zassert_ok(send(0, i + 1U));
	}
	drain(0);
	zassert_equal(hardware[0].wire_length, reference_length);
	zassert_mem_equal(hardware[0].wire, reference, reference_length);
	zassert_equal(atomic_get(&transports[0].completed), CONFIG_KFSW_CSP_UART_TX_QUEUE_DEPTH);
}

ZTEST(comms_uart_irq, test_wrapped_tail_stays_private_during_irq)
{
	csp_kiss_interface_data_t reference_data = {.tx_func = reference_tx};
	csp_iface_t reference_iface = {.interface_data = &reference_data};
	const size_t depth = ARRAY_SIZE(transports[0].frames);
	const size_t length = CSP_BUFFER_SIZE - 4U;

	hardware[0].fill_limit = 32;
	hardware[0].wire_idle = true;
	for (size_t i = 0; i < depth; i++) {
		zassert_ok(csp_kiss_tx(&reference_iface, 8, packet(i + 1U), 1));
		zassert_ok(send(0, i + 1U));
	}
	/* Free slot zero and leave the next head awaiting wire completion. */
	interrupt(0);
	interrupt(0);
	zassert_equal(transports[0].count, depth - 1U);
	if (depth > 1U) {
		interrupt(0);
	}
	zassert_ok(csp_kiss_tx(&reference_iface, 8, packet(length), 1));
	interrupt_during_encode = true;
	zassert_ok(send_from(0, length, 0));
	zassert_false(interrupt_during_encode);
	zassert_equal(atomic_get(&transports[0].completed), MIN(depth, 2U));
	drain(0);
	zassert_equal(atomic_get(&transports[0].completed), depth + 1U);
	zassert_equal(hardware[0].wire_length, reference_length);
	zassert_mem_equal(hardware[0].wire, reference, reference_length);
}

ZTEST(comms_uart_irq, test_fault_prevents_publication_of_another_frame)
{
	int free_before = csp_buffer_remaining();

	zassert_ok(send(0, 8));
	hardware[0].fill_limit = -EIO;
	if (ARRAY_SIZE(transports[0].frames) > 1U) {
		interrupt_during_encode = true;
	} else {
		/* A one-slot queue cannot start encoding while the head is active. */
		interrupt(0);
	}
	zassert_equal(send(0, 8), CSP_ERR_TX);
	zassert_false(interrupt_during_encode);
	zassert_equal(transports[0].count, 0U);
	zassert_equal(atomic_get(&transports[0].admitted), 1);
	zassert_equal(atomic_get(&transports[0].failed), 1);
	zassert_equal(atomic_get(&transports[0].rejected), 1);
	zassert_false(hardware[0].tx_enabled);
	zassert_equal(csp_buffer_remaining(), free_before);
}

ZTEST(comms_uart_irq, test_zero_fifo_progress_is_a_counted_error)
{
	zassert_ok(send(0, 8));
	hardware[0].fill_limit = 0;
	interrupt(0);
	zassert_equal(atomic_get(&transports[0].failed), 1);
	zassert_equal(atomic_get(&transports[0].last_error), -EIO);
	zassert_false(hardware[0].tx_enabled);
}

ZTEST(comms_uart_irq, test_deadline_fails_queue_and_late_irq_cannot_restart_tx)
{
	for (size_t i = 0; i < CONFIG_KFSW_CSP_UART_TX_QUEUE_DEPTH; i++) {
		zassert_ok(send(0, 8));
	}
	interrupt(0);
	zassert_equal(atomic_get(&transports[0].completed), 0);
	k_sleep(K_MSEC(CONFIG_KFSW_CSP_UART_TX_DEADLINE_MS + 10));
	zassert_equal(atomic_get(&transports[0].failed), CONFIG_KFSW_CSP_UART_TX_QUEUE_DEPTH);
	zassert_equal(atomic_get(&transports[0].last_error), -ETIMEDOUT);
	zassert_false(hardware[0].tx_enabled);
	hardware[0].wire_idle = true;
	interrupt(0);
	zassert_equal(atomic_get(&transports[0].completed), 0);
	zassert_equal(send(0, 8), CSP_ERR_TX);
	zassert_equal(atomic_get(&transports[0].rejected), 1);
	zassert_ok(send(1, 8));
	drain(1);
	zassert_equal(atomic_get(&transports[1].completed), 1);
}

ZTEST(comms_uart_irq, test_fifo_error_fails_all_queued_frames)
{
	for (size_t i = 0; i < CONFIG_KFSW_CSP_UART_TX_QUEUE_DEPTH; i++) {
		zassert_ok(send(0, 8));
	}
	hardware[0].fill_limit = -EIO;
	interrupt(0);
	zassert_equal(atomic_get(&transports[0].failed), CONFIG_KFSW_CSP_UART_TX_QUEUE_DEPTH);
	zassert_equal(atomic_get(&transports[0].last_error), -EIO);
	zassert_false(hardware[0].tx_enabled);
	zassert_equal(send(0, 8), CSP_ERR_TX);
}

ZTEST(comms_uart_irq, test_missing_completion_api_is_reported)
{
	zassert_ok(send(0, 1));
	hardware[0].fill_limit = sizeof(hardware[0].wire);
	interrupt(0);
	hardware[0].complete_error = -ENOSYS;
	interrupt(0);
	zassert_equal(atomic_get(&transports[0].failed), 1);
	zassert_equal(atomic_get(&transports[0].last_error), -ENOSYS);
}

ZTEST(comms_uart_irq, test_rx_masks_interrupts_and_drains_in_bounded_worker_batches)
{
	struct fake_uart *state = &hardware[0];

	state->input_length = 3U * CONFIG_KFSW_CSP_UART_RX_BATCH_SIZE + 7U;
	for (size_t i = 0; i < state->input_length; i++) {
		state->input[i] = (uint8_t)i;
	}
	state->rx_error = UART_ERROR_OVERRUN;
	interrupt(0);
	for (int i = 0; i < 20 && received_length < state->input_length; i++) {
		k_sleep(K_MSEC(1));
	}
	flush_rx(0);
	zassert_equal(received_length, state->input_length);
	zassert_mem_equal(received, state->input, received_length);
	zassert_equal(largest_rx_batch, CONFIG_KFSW_CSP_UART_RX_BATCH_SIZE);
	zassert_true(state->rx_enabled);
	zassert_equal(atomic_get(&transports[0].rx_errors), 1);
	zassert_equal(state->fifo_read_calls, 0);
	zassert_equal(state->rx_ready_calls, 0);
}

ZTEST(comms_uart_irq, test_deferred_parser_decodes_maximum_frame_across_worker_batches)
{
	csp_kiss_interface_data_t reference_data = {.tx_func = reference_tx};
	csp_iface_t reference_iface = {.interface_data = &reference_data};
	int free_before = csp_buffer_remaining();

	zassert_ok(csp_kiss_tx(&reference_iface, 8, packet(CSP_BUFFER_SIZE - 4U), 1));
	memcpy(hardware[0].input, reference, reference_length);
	hardware[0].input_length = reference_length;
	parse_received = true;
	interrupt(0);
	for (int i = 0; i < 50 && decoded_packets == 0U; i++) {
		k_sleep(K_MSEC(1));
	}
	flush_rx(0);
	zassert_equal(decoded_packets, 1);
	zassert_equal(decoded_length, CSP_BUFFER_SIZE - 4U);
	zassert_equal(csp_buffer_remaining(), free_before);
	zassert_equal(interfaces[0].frame, 0);
}

ZTEST(comms_uart_irq, test_deferred_parser_rejects_a_frame_beyond_packet_capacity)
{
	csp_kiss_interface_data_t reference_data = {.tx_func = reference_tx};
	csp_iface_t reference_iface = {.interface_data = &reference_data};

	zassert_ok(csp_kiss_tx(&reference_iface, 8, packet(CSP_BUFFER_SIZE - 4U), 1));
	memcpy(hardware[0].input, reference, reference_length - 1U);
	hardware[0].input[reference_length - 1U] = 0x55U;
	hardware[0].input[reference_length] = 0xc0U;
	hardware[0].input_length = reference_length + 1U;
	parse_received = true;
	interrupt(0);
	for (int i = 0; i < 50 && received_length < hardware[0].input_length; i++) {
		k_sleep(K_MSEC(1));
	}
	flush_rx(0);
	zassert_equal(received_length, hardware[0].input_length);
	zassert_equal(decoded_packets, 0);
	zassert_equal(interfaces[0].rx_error, 1);
}

ZTEST(comms_uart_irq, test_deferred_parser_drops_exhausted_frames_and_recovers)
{
	csp_kiss_interface_data_t reference_data = {.tx_func = reference_tx};
	csp_iface_t reference_iface = {.interface_data = &reference_data};
	csp_packet_t *held[CSP_BUFFER_COUNT] = {0};
	int free_before = csp_buffer_remaining();

	zassert_ok(csp_kiss_tx(&reference_iface, 8, packet(32), 1));
	memcpy(hardware[0].input, reference, reference_length);
	parse_received = true;
	for (int i = 0; i < free_before - CSP_BUFFER_RESERVED_COUNT; i++) {
		held[i] = csp_buffer_get(0);
		zassert_not_null(held[i]);
	}
	for (int pass = 0; pass < 2; pass++) {
		if (pass == 1) {
			for (int i = free_before - CSP_BUFFER_RESERVED_COUNT; i < free_before;
			     i++) {
				held[i] = csp_buffer_get_always();
			}
		}
		hardware[0].input_length = reference_length;
		hardware[0].input_offset = 0;
		received_length = 0;
		interrupt(0);
		for (int i = 0; i < 50 && received_length < reference_length; i++) {
			k_sleep(K_MSEC(1));
		}
		flush_rx(0);
		zassert_equal(received_length, reference_length);
		zassert_equal(decoded_packets, 0);
		zassert_equal(interfaces[0].drop, pass + 1);
		zassert_is_null(kiss[0].rx_packet);
		zassert_equal(kiss[0].rx_mode, KISS_MODE_NOT_STARTED);
		zassert_equal(csp_buffer_remaining(), pass == 0 ? CSP_BUFFER_RESERVED_COUNT : 0);
	}
	for (int i = 0; i < free_before; i++) {
		csp_buffer_free(held[i]);
	}
	hardware[0].input_offset = 0;
	received_length = 0;
	interrupt(0);
	for (int i = 0; i < 50 && decoded_packets == 0; i++) {
		k_sleep(K_MSEC(1));
	}
	flush_rx(0);
	zassert_equal(decoded_packets, 1);
	zassert_equal(decoded_length, 32);
	zassert_equal(csp_buffer_remaining(), free_before);
	zassert_equal(interfaces[0].drop, 2);
	zassert_equal(interfaces[0].frame, 0);
	zassert_equal(interfaces[0].rx_error, 0);
}

ZTEST(comms_uart_irq, test_frame_after_an_empty_or_cut_frame_is_kept)
{
	/* A break on the line reads as a zero byte between two delimiters. */
	static const uint8_t empty[] = {0xc0U, 0x00U, 0xc0U};
	/* The byte after the escape was lost. */
	static const uint8_t cut[] = {0xc0U, 0x00U, 0x11U, 0xdbU, 0xc0U};
	csp_kiss_interface_data_t reference_data = {.tx_func = reference_tx};
	csp_iface_t reference_iface = {.interface_data = &reference_data};

	zassert_ok(csp_kiss_tx(&reference_iface, 8, packet(32), 1));
	__real_csp_kiss_rx(&interfaces[0], empty, sizeof(empty), NULL);
	__real_csp_kiss_rx(&interfaces[0], reference, reference_length, NULL);
	zassert_equal(decoded_packets, 1, "lost the frame after an empty one");
	zassert_equal(interfaces[0].frame, 0);
	__real_csp_kiss_rx(&interfaces[0], cut, sizeof(cut), NULL);
	__real_csp_kiss_rx(&interfaces[0], reference, reference_length, NULL);
	zassert_equal(decoded_packets, 2, "lost the frame after a cut one");
	zassert_equal(interfaces[0].frame, 1);
}

ZTEST(comms_uart_irq, test_shared_delimiter_after_partial_or_complete_frame)
{
	static const uint8_t empty[] = {0xc0, 0x00, 0xc0};
	static const uint8_t short_id[] = {0xc0, 0x00, 0x11, 0xc0};
	static const uint8_t cut[] = {0xc0, 0x00, 0x11, 0xdb, 0xc0};
	csp_kiss_interface_data_t reference_data = {.tx_func = reference_tx};
	csp_iface_t reference_iface = {.interface_data = &reference_data};
	int free_before = csp_buffer_remaining();

	zassert_ok(csp_kiss_tx(&reference_iface, 8, packet(32), 1));
	const struct {
		const uint8_t *bytes;
		size_t length;
		size_t packets;
		uint32_t errors;
	} cases[] = {{empty, sizeof(empty), 1, 0},
		     {short_id, sizeof(short_id), 1, 1},
		     {cut, sizeof(cut), 1, 1},
		     {reference, reference_length, 2, 0}};

	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		uint32_t errors = interfaces[0].frame;

		decoded_packets = 0;
		__real_csp_kiss_rx(&interfaces[0], cases[i].bytes, cases[i].length, NULL);
		/* Reuse the closing FEND and split every escape across calls. */
		for (size_t j = 1; j < reference_length; j++) {
			__real_csp_kiss_rx(&interfaces[0], &reference[j], 1, NULL);
		}
		zassert_equal(decoded_packets, cases[i].packets, "case %zu", i);
		zassert_equal(interfaces[0].frame - errors, cases[i].errors);
		zassert_equal(decoded_length, 32);
		zassert_is_null(kiss[0].rx_packet);
		zassert_equal(csp_buffer_remaining(), free_before);
	}
}

static void parse_reference_from_interrupt(const void *argument)
{
	int woken = 0;

	ARG_UNUSED(argument);
	__real_csp_kiss_rx(&interfaces[0], reference, reference_length, &woken);
}

ZTEST(comms_uart_irq, test_interrupt_parser_drops_at_reserve_and_empty_pool)
{
	csp_kiss_interface_data_t reference_data = {.tx_func = reference_tx};
	csp_iface_t reference_iface = {.interface_data = &reference_data};
	csp_packet_t *held[CSP_BUFFER_COUNT] = {0};
	int free_before = csp_buffer_remaining();

	zassert_ok(csp_kiss_tx(&reference_iface, 8, packet(32), 1));
	for (int i = 0; i < free_before - CSP_BUFFER_RESERVED_COUNT; i++) {
		held[i] = csp_buffer_get(0);
		zassert_not_null(held[i]);
	}
	irq_offload(parse_reference_from_interrupt, NULL);
	zassert_equal(interfaces[0].drop, 1);
	zassert_equal(csp_buffer_remaining(), CSP_BUFFER_RESERVED_COUNT);
	for (int i = free_before - CSP_BUFFER_RESERVED_COUNT; i < free_before; i++) {
		held[i] = csp_buffer_get_always();
	}
	irq_offload(parse_reference_from_interrupt, NULL);
	zassert_equal(interfaces[0].drop, 2);
	zassert_equal(csp_buffer_remaining(), 0);
	zassert_is_null(kiss[0].rx_packet);
	zassert_equal(kiss[0].rx_mode, KISS_MODE_NOT_STARTED);
	for (int i = 0; i < free_before; i++) {
		csp_buffer_free(held[i]);
	}
	zassert_equal(csp_buffer_remaining(), free_before);
}

ZTEST(comms_uart_irq, test_polling_error_keeps_rx_masked_and_reports_failure)
{
	hardware[0].poll_error = -ENOTSUP;
	interrupt(0);
	flush_rx(0);
	zassert_false(hardware[0].rx_enabled);
	zassert_equal(atomic_get(&transports[0].rx_errors), 1);
	zassert_equal(atomic_get(&transports[0].rx_last_error), -ENOTSUP);
	interrupt(0);
	flush_rx(0);
	zassert_equal(atomic_get(&transports[0].rx_errors), 1);
}

static atomic_t test_owner;
static unsigned int link_callbacks;
static bool link_callback(void *user)
{
	zassert_equal(user, &transports[0]);
	link_callbacks++;
	uart_irq_tx_disable(&devices[0]);
	return true;
}

ZTEST(comms_uart_irq, test_owner_arbitration_quarantine_and_link_dispatch)
{
	transports[0].tx_owner = &test_owner;
	transports[0].link_tx_isr = link_callback;
	transports[0].link_user = &transports[0];
	atomic_set(&test_owner, KFSW_UART_TX_LINK);
	link_callbacks = 0U;
	int free_before = csp_buffer_remaining();

	zassert_equal(send(0, 8), CSP_ERR_TX);
	zassert_equal(csp_buffer_remaining(), free_before);
	hardware[0].tx_enabled = true;
	interrupt(0);
	zassert_equal(link_callbacks, 1U);
	zassert_equal(hardware[0].wire_length, 0U);
	atomic_set(&test_owner, KFSW_UART_TX_QUARANTINE);
	hardware[0].tx_enabled = true;
	interrupt(0);
	zassert_false(hardware[0].tx_enabled);
	zassert_equal(link_callbacks, 1U);
	zassert_equal(send(0, 8), CSP_ERR_TX);
	zassert_equal(atomic_get(&test_owner), KFSW_UART_TX_QUARANTINE);
	zassert_true(hardware[0].tx_enabled);
	hardware[0].wire_idle = true;
	hardware[0].complete_error = -ENOTSUP;
	interrupt(0);
	zassert_false(hardware[0].tx_enabled);
	zassert_equal(atomic_get(&test_owner), KFSW_UART_TX_QUARANTINE);
	hardware[0].complete_error = 0;
	/* An asynchronous driver can prove idle only on the next callback. */
	zassert_equal(send(0, 8), CSP_ERR_TX);
	zassert_equal(atomic_get(&test_owner), KFSW_UART_TX_QUARANTINE);
	interrupt(0);
	zassert_false(hardware[0].tx_enabled);
	zassert_equal(atomic_get(&test_owner), KFSW_UART_TX_FREE);
	zassert_ok(send(0, 8));
	zassert_equal(atomic_get(&test_owner), KFSW_UART_TX_CSP);
	if (CONFIG_KFSW_CSP_UART_TX_QUEUE_DEPTH > 1) {
		zassert_ok(send(0, 8));
	} else {
		/* A local sender would wait until the deadline stops this idle link. */
		zassert_equal(send_from(0, 8, 0), CSP_ERR_TX);
	}
	drain(0);
	zassert_equal(atomic_get(&test_owner), KFSW_UART_TX_FREE);
	zassert_false(hardware[0].disabled_after_release);
	zassert_equal(atomic_get(&transports[0].completed),
		      MIN(CONFIG_KFSW_CSP_UART_TX_QUEUE_DEPTH, 2));
	zassert_equal(csp_buffer_remaining(), free_before);
}

ZTEST(comms_uart_irq, test_quarantine_with_synchronous_callbacks)
{
	transports[0].tx_owner = &test_owner;
	atomic_set(&test_owner, KFSW_UART_TX_QUARANTINE);
	hardware[0].synchronous_tx = true;

	zassert_equal(send(0, 8), CSP_ERR_TX);
	zassert_equal(hardware[0].enable_callbacks, 1U);
	zassert_false(hardware[0].tx_enabled);
	zassert_equal(atomic_get(&test_owner), KFSW_UART_TX_QUARANTINE);
	hardware[0].wire_idle = true;
	zassert_ok(send(0, 8));
	/* The three-byte FIFO needs several retries to send the escaped frame. */
	int64_t deadline = k_uptime_get() + CONFIG_KFSW_CSP_UART_TX_DEADLINE_MS;

	while (atomic_get(&transports[0].completed) == 0 && k_uptime_get() < deadline) {
		k_msleep(1);
	}
	zassert_equal(atomic_get(&transports[0].completed), 1);
	zassert_equal(atomic_get(&transports[0].failed), 0);
	zassert_false(hardware[0].tx_enabled);
	zassert_equal(atomic_get(&test_owner), KFSW_UART_TX_FREE);
	zassert_false(hardware[0].disabled_after_release);
}

static size_t routed_rx;
static int routed_hw;
static void route_rx(void *user, const uint8_t *data, size_t length, int hw)
{
	ARG_UNUSED(data);
	zassert_false(k_is_in_isr());
	zassert_equal(user, &transports[0]);
	routed_rx += length;
	routed_hw = hw;
}

ZTEST(comms_uart_irq, test_receive_callback_accumulated_and_unavailable_hardware_status)
{
	transports[0].on_rx = route_rx;
	transports[0].link_user = &transports[0];
	routed_rx = 0U;
	routed_hw = 0;
	/* Both notifications arrive before the RX worker can consume the mask. */
	k_sched_lock();
	hardware[0].rx_error = UART_ERROR_PARITY;
	interrupt(0);
	hardware[0].rx_error = UART_ERROR_FRAMING;
	interrupt(0);
	hardware[0].input[0] = 0x55;
	hardware[0].input_length = 1U;
	k_sched_unlock();
	flush_rx(0);
	zassert_equal(routed_rx, 1U);
	zassert_equal(routed_hw, UART_ERROR_PARITY | UART_ERROR_FRAMING);
	zassert_equal(received_length, 0U);
	zassert_equal(atomic_get(&transports[0].link_hw), 0);
	hardware[0].rx_error = -ENOSYS;
	interrupt(0);
	flush_rx(0);
	zassert_equal(routed_hw, -ENOSYS);
	zassert_equal(atomic_get(&transports[0].rx_errors), 2);
	/* Negative availability values must never become bits in the mask. */
	atomic_set(&transports[0].link_hw, UART_ERROR_OVERRUN);
	interrupt(0);
	flush_rx(0);
	zassert_equal(routed_hw, UART_ERROR_OVERRUN);
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	memset(hardware, 0, sizeof(hardware));
	memset(transports, 0, sizeof(transports));
	memset(interfaces, 0, sizeof(interfaces));
	memset(kiss, 0, sizeof(kiss));
	reference_length = 0U;
	received_length = 0U;
	largest_rx_batch = 0U;
	interrupt_during_encode = false;
	parse_received = false;
	decoded_packets = 0U;
	decoded_length = 0U;
	for (size_t i = 0; i < ARRAY_SIZE(devices); i++) {
		hardware[i].fill_limit = 3;
		hardware[i].rx_enabled = true;
		interfaces[i].interface_data = &kiss[i];
		zassert_ok(kfsw_uart_irq_open(&transports[i], &devices[i], &interfaces[i]));
	}
}

static void after(void *fixture)
{
	ARG_UNUSED(fixture);
	for (size_t i = 0; i < ARRAY_SIZE(devices); i++) {
		k_timer_stop(&transports[i].deadline_timer);
		flush_rx(i);
		if (kiss[i].rx_packet != NULL) {
			csp_buffer_free(kiss[i].rx_packet);
			kiss[i].rx_packet = NULL;
		}
	}
}

static void *setup(void)
{
	csp_conf.version = CONFIG_KFSW_CSP_VERSION;
	csp_init();
	return NULL;
}

ZTEST_SUITE(comms_uart_irq, NULL, setup, before, after, NULL);
