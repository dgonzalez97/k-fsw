#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include <cmdline.h>
#include <posix_native_task.h>

#include <csp/csp.h>
#include <csp/csp_crc32.h>
#include <csp/csp_id.h>
#include <csp/interfaces/csp_if_kiss.h>

#include <kfsw/comms/csp.h>
#include <kfsw/services/ftp.h>
#include <kfsw/services/parameter.h>

#include "ftp/ftp_internal.h"
#include "fuzz.h"

/*
 * The hosted application with this test in place of its serial link. Valid
 * requests are changed at random and sent to every service, then each service
 * must still answer and every packet buffer must be back. The sequence follows
 * from the seed, so a failure repeats. It is most useful with the address and
 * undefined behaviour sanitizers; CONFIG_KFSW_FUZZ_TRACE then shows the input
 * that caused a report. For a longer campaign, start zephyr.exe with
 * -fuzz-seed=<n> and -fuzz-scale=<n>.
 */

#define NOTES 6U
/* Six option words, then flags, sequence and acknowledgement. */
#define RDP_SYN_SIZE 29U

int kfsw_app_main(void);

static uint32_t seed;
uint32_t fuzz_scale;
static uint32_t state;
static uint32_t resets;
static uint32_t replies[64];
static uint32_t free_buffers;

static struct {
	const char *what;
	uint32_t round;
	size_t size;
	uint8_t data[CSP_BUFFER_SIZE + 16U];
} notes[NOTES];
static uint32_t note_count;

static csp_kiss_interface_data_t kiss;
static int link_send(csp_iface_t *iface, uint16_t via, csp_packet_t *packet, int from_me);
static csp_iface_t serial_link = {
	.name = "KISS",
	.addr = FUZZ_NODE,
	.interface_data = &kiss,
	.nexthop = link_send,
};

static K_THREAD_STACK_DEFINE(app_stack, 8192);
static struct k_thread app_thread;

/* The two commands the application's shell would bring for remote execution. */
static int print_line(const struct shell *sh, size_t argc, char **argv)
{
	ARG_UNUSED(argc);
	shell_print(sh, "%s", argv[0]);
	return 0;
}
SHELL_CMD_REGISTER(time, NULL, "Test", print_line);
SHELL_CMD_REGISTER(version, NULL, "Test", print_line);

void __wrap_sys_reboot(int type)
{
	ARG_UNUSED(type);
	resets++;
}

uint32_t fuzz_random(void)
{
	/* xorshift32 */
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state;
}

uint32_t fuzz_below(uint32_t limit)
{
	return (limit == 0U) ? 0U : (fuzz_random() % limit);
}

bool fuzz_one_in(uint32_t odds)
{
	return fuzz_below(odds) == 0U;
}

size_t fuzz_mutate(uint8_t *data, size_t size, size_t capacity)
{
	static const uint8_t bytes[] = {0x00, 0x01, 0x7f, 0x80, 0xff, 0x91, 0x81, 0xdb, 0xc0};
	uint32_t changes = fuzz_below(4U);

	while (changes-- != 0U) {
		size_t at = fuzz_below(size);
		size_t length;

		switch (fuzz_below(8U)) {
		case 0U:
			size = fuzz_below(size + 1U);
			break;
		case 1U:
			length = fuzz_below(capacity - size + 1U);
			memset(&data[size], bytes[fuzz_below(sizeof(bytes))], length);
			size += length;
			break;
		case 2U:
			if (size != 0U) {
				memset(&data[at], bytes[fuzz_below(sizeof(bytes))], size - at);
			}
			break;
		case 3U:
			/* Repeat part of it at the end. */
			length = MIN(size - at, capacity - size);
			memmove(&data[size], &data[at], length);
			size += length;
			break;
		case 4U:
			if (size >= 2U) {
				at = fuzz_below(size - 1U);
				sys_put_be16((uint16_t)fuzz_random(), &data[at]);
			}
			break;
		case 5U:
			if (size != 0U) {
				data[at] ^= (uint8_t)BIT(fuzz_below(8U));
			}
			break;
		default:
			if (size != 0U) {
				data[at] = fuzz_one_in(2U) ? bytes[fuzz_below(sizeof(bytes))]
							   : (uint8_t)fuzz_random();
			}
			break;
		}
	}
	return size;
}

void fuzz_note(const char *what, const uint8_t *data, size_t size)
{
	uint32_t slot = note_count % NOTES;

	notes[slot].what = what;
	notes[slot].round = note_count;
	notes[slot].size = MIN(size, sizeof(notes[slot].data));
	memcpy(notes[slot].data, data, notes[slot].size);
	note_count++;
	if (IS_ENABLED(CONFIG_KFSW_FUZZ_TRACE)) {
		printk("[%u] %s %u:", notes[slot].round, what, (unsigned int)size);
		for (size_t index = 0U; index < notes[slot].size; index++) {
			printk(" %02x", notes[slot].data[index]);
		}
		printk("\n");
	}
}

void fuzz_dump(void)
{
	for (uint32_t age = MIN(note_count, NOTES); age != 0U; age--) {
		uint32_t slot = (note_count - age) % NOTES;

		printk("input %u %s, %u bytes:", notes[slot].round, notes[slot].what,
		       (unsigned int)notes[slot].size);
		for (size_t index = 0U; index < notes[slot].size; index++) {
			printk(" %02x", notes[slot].data[index]);
		}
		printk("\n");
	}
}

void k_sys_fatal_error_handler(unsigned int reason, const struct arch_esf *esf)
{
	ARG_UNUSED(esf);
	printk("Fatal error %u in thread %s\n", reason, k_thread_name_get(k_current_get()));
	fuzz_dump();
	k_fatal_halt(reason);
}

static int link_send(csp_iface_t *iface, uint16_t via, csp_packet_t *packet, int from_me)
{
	ARG_UNUSED(iface);
	ARG_UNUSED(via);
	ARG_UNUSED(from_me);
	replies[packet->id.sport & 63U]++;
	fuzz_learn(packet->id.sport, packet->data, packet->length);
	csp_buffer_free(packet);
	return CSP_ERR_NONE;
}

static void send_packet(uint8_t port, const uint8_t *data, size_t size, uint8_t flags,
			uint8_t source_port)
{
	csp_packet_t *packet = csp_buffer_get(size);

	if (packet == NULL) {
		k_sleep(K_MSEC(200));
		return;
	}
	packet->id = (csp_id_t){
		.pri = CSP_PRIO_NORM,
		.src = FUZZ_GROUND,
		.dst = FUZZ_NODE,
		.sport = source_port,
		.dport = port,
		.flags = flags,
	};
	memcpy(packet->data, data, size);
	packet->length = (uint16_t)size;
	if ((flags & CSP_FCRC32) != 0U && csp_crc32_append(packet) != CSP_ERR_NONE) {
		csp_buffer_free(packet);
		return;
	}
	csp_qfifo_write(packet, &serial_link, NULL);
}

/* One untouched request to each service, which has to be answered. */
static void check_services(void)
{
	static const uint8_t ping[] = {1, 2, 3, 4};
	static const uint8_t noop[] = {1, 1, 0, 0, 0, 1, 0, 1, 0, 0, 0, 0};
	static const uint8_t pull[] = {5, 0, 0xcd, 0x00, 0x41, 0, 0};
	static const uint8_t names[] = {6, 0};
	static const uint8_t list[] = {1, 1, 0, 0};
	static const uint8_t status[] = {1, 0, 3, 0, 0, 0, 0, 1, [27] = 0};
	static const uint8_t log[] = {2, 0, 0, 0, 1, 1, 2, 3, 4, 5, 6, 7, 8};
	const struct {
		uint8_t port;
		const uint8_t *data;
		size_t size;
	} requests[] = {
		{CSP_PING, ping, sizeof(ping)},
		{CONFIG_KFSW_COMMAND_CSP_PORT, noop, sizeof(noop)},
		{CONFIG_KFSW_PARAM_PORT, pull, sizeof(pull)},
		{CONFIG_KFSW_PARAM_LIST_PORT, names, sizeof(names)},
		{CONFIG_KFSW_REMEXEC_CSP_PORT, list, sizeof(list)},
		{CONFIG_KFSW_FWU_LITE_CSP_PORT, status, sizeof(status)},
		{CONFIG_KFSW_LOG_REMOTE_PORT, log, sizeof(log)},
	};
	int left;

	/* Connections, tickets and transfers run out of time first. */
	k_sleep(K_SECONDS(15));
	(void)kfsw_param_restore_defaults();
	for (size_t index = 0U; index < ARRAY_SIZE(requests); index++) {
		uint32_t before = replies[requests[index].port];

		send_packet(requests[index].port, requests[index].data, requests[index].size,
			    CSP_FCRC32, 40U);
		for (int wait = 0; wait < 100 && replies[requests[index].port] == before; wait++) {
			k_sleep(K_MSEC(50));
		}
		if (replies[requests[index].port] == before) {
			fuzz_dump();
		}
		zassert_not_equal(replies[requests[index].port], before,
				  "port %u no longer answers after input %u", requests[index].port,
				  note_count);
	}
	k_sleep(K_SECONDS(5));
	/* The KISS receiver keeps one for the next frame. */
	left = csp_buffer_remaining() + ((kiss.rx_packet != NULL) ? 1 : 0);
	if (left != (int)free_buffers) {
		fuzz_dump();
	}
	zassert_equal(left, (int)free_buffers, "%d of %u buffers are back after input %u", left,
		      free_buffers, note_count);
}

ZTEST(app_fuzz, test_requests)
{
	uint8_t data[CSP_BUFFER_SIZE];
	const size_t capacity = CSP_BUFFER_SIZE - sizeof(uint32_t);

	memset(data, 0, sizeof(data));
	for (uint32_t round = 0U; round < CONFIG_KFSW_FUZZ_PACKETS * fuzz_scale; round++) {
		uint8_t port = 0U;
		size_t size = fuzz_request(data, capacity, &port);
		uint8_t flags = fuzz_one_in(16U) ? 0U : CSP_FCRC32;

		size = fuzz_mutate(data, size, capacity);
		if (fuzz_one_in(40U)) {
			flags |= CSP_FRDP;
			port = fuzz_one_in(2U) ? CONFIG_KFSW_FTP_CSP_PORT : port;
			size = MAX(size, RDP_SYN_SIZE);
			/* libcsp keeps a connection for as long as the peer asks,
			 * and that would hold its buffer past the check.
			 */
			sys_put_be32(5000U, &data[4]);
			sys_put_be32(1000U, &data[8]);
		}
		data[size] = port;
		fuzz_note("packet, port last", data, size + 1U);
		/* The upload server waits seconds for more on each connection, so it
		 * gets a single one.
		 */
		send_packet(port, data, size, flags,
			    (port == CONFIG_KFSW_FWU_LITE_CSP_PORT)
				    ? 40U
				    : (uint8_t)(41U + (round % 20U)));
		/* Mostly one at a time, sometimes several at once. */
		if (!fuzz_one_in(4U)) {
			k_sleep(K_MSEC(5));
		}
		if ((round % CONFIG_KFSW_FUZZ_CHECK_EVERY) == (CONFIG_KFSW_FUZZ_CHECK_EVERY - 1U)) {
			check_services();
		}
	}
	check_services();
	for (size_t port = 0U; port < ARRAY_SIZE(replies); port++) {
		if (replies[port] != 0U) {
			TC_PRINT("port %u sent %u packets\n", (unsigned int)port, replies[port]);
		}
	}
}

static size_t kiss_frame(uint8_t *frame, const csp_packet_t *packet)
{
	size_t size = 0U;

	frame[size++] = 0xc0U;
	frame[size++] = 0x00U;
	for (uint16_t index = 0U; index < packet->frame_length; index++) {
		uint8_t byte = packet->frame_begin[index];

		if (byte == 0xc0U || byte == 0xdbU) {
			frame[size++] = 0xdbU;
			frame[size++] = (byte == 0xc0U) ? 0xdcU : 0xddU;
		} else {
			frame[size++] = byte;
		}
	}
	frame[size++] = 0xc0U;
	return size;
}

/* The same requests as bytes on the wire, cut and damaged by the link. */
ZTEST(app_fuzz, test_serial_bytes)
{
	static uint8_t frame[1200];
	uint8_t data[CSP_BUFFER_SIZE];

	for (uint32_t round = 0U; round < CONFIG_KFSW_FUZZ_PACKETS / 2U * fuzz_scale; round++) {
		uint8_t port = 0U;
		size_t size = fuzz_request(data, sizeof(data) - 8U, &port);
		csp_packet_t *packet = csp_buffer_get(size);

		if (packet == NULL) {
			k_sleep(K_MSEC(200));
			continue;
		}
		packet->id = (csp_id_t){.pri = CSP_PRIO_NORM,
					.src = FUZZ_GROUND,
					.dst = FUZZ_NODE,
					.sport = 40U,
					.dport = port,
					.flags = CSP_FCRC32};
		memcpy(packet->data, data, size);
		packet->length = (uint16_t)size;
		/* The packet's own checksum, then the one KISS adds. */
		(void)csp_crc32_append(packet);
		(void)csp_crc32_append(packet);
		csp_id_prepend(packet);
		size = kiss_frame(frame, packet);
		csp_buffer_free(packet);

		if (fuzz_one_in(2U)) {
			size = fuzz_mutate(frame, size, sizeof(frame));
		}
		fuzz_note("bytes", frame, size);
		for (size_t sent = 0U; sent < size;) {
			size_t part = 1U + fuzz_below(64U);

			part = MIN(part, size - sent);
			csp_kiss_rx(&serial_link, &frame[sent], part, NULL);
			sent += part;
		}
		k_sleep(K_MSEC(5));
		if ((round % CONFIG_KFSW_FUZZ_CHECK_EVERY) == (CONFIG_KFSW_FUZZ_CHECK_EVERY - 1U)) {
			check_services();
		}
	}
	check_services();
	zassert_true(serial_link.frame > 0U || serial_link.rx_error > 0U);
}

static size_t ftp_message(uint8_t *data, uint8_t opcode)
{
	static const char *const paths[] = {"/",
					    "/build",
					    "/build/a.bin",
					    "/build/b",
					    "/tmp/c.bin",
					    "/procedures/probe.txt",
					    "/build/../x",
					    "/boot/slot1",
					    "/hk",
					    "/build/dir",
					    "/firmware/update.bin"};
	const char *path = paths[fuzz_below(ARRAY_SIZE(paths))];
	uint8_t options[KFSW_FTP_OPTIONS_SIZE] = {0};
	static const uint8_t content[KFSW_FTP_CHUNK_SIZE] = {'n', 'o', 'o', 'p', '\n'};
	uint32_t total = fuzz_one_in(6U) ? fuzz_random() : 1U + fuzz_below(400U);
	struct kfsw_ftp_message message = {
		.opcode = opcode,
		.flags = (uint8_t)fuzz_below(4U),
		.request_id = 9U,
		.path = (const uint8_t *)path,
		.path_size = (uint16_t)strlen(path),
	};
	size_t size = 0U;

	switch (opcode) {
	case KFSW_FTP_OP_PUT_REQUEST:
	case KFSW_FTP_OP_PUT_EXT_REQUEST:
	case KFSW_FTP_OP_GET_REQUEST:
	case KFSW_FTP_OP_GET_EXT_REQUEST:
		message.total_size = total;
		message.crc32 = fuzz_one_in(2U) ? 0U : fuzz_random();
		message.offset = fuzz_one_in(3U) ? fuzz_below(300U) : 0U;
		break;
	case KFSW_FTP_OP_STATUS_REQUEST:
		message.path_size = 0U;
		message.flags = (uint8_t)fuzz_below(2U);
		break;
	case KFSW_FTP_OP_PUT_DATA:
		message.path_size = 0U;
		message.flags = 0U;
		message.data = content;
		message.data_size = sizeof(content);
		message.offset = fuzz_below(3U) * KFSW_FTP_CHUNK_SIZE;
		break;
	default:
		break;
	}
	if (opcode == KFSW_FTP_OP_PUT_EXT_REQUEST || opcode == KFSW_FTP_OP_GET_EXT_REQUEST) {
		sys_put_be32(fuzz_below(20U), &options[0]);
		sys_put_be32(fuzz_one_in(4U) ? fuzz_random() : fuzz_below(100U), &options[4]);
		sys_put_be32(fuzz_one_in(4U) ? fuzz_random() : fuzz_below(100U), &options[8]);
		message.data = options;
		message.data_size = sizeof(options);
	}
	(void)kfsw_ftp_protocol_encode(data, CSP_BUFFER_SIZE, &message, &size);
	return size;
}

/* File transfer needs a reliable connection, so this one is a real client. */
ZTEST(app_fuzz, test_file_transfer)
{
	static const uint8_t requests[] = {
		KFSW_FTP_OP_MKDIR_REQUEST,   KFSW_FTP_OP_LIST_REQUEST,
		KFSW_FTP_OP_STAT_REQUEST,    KFSW_FTP_OP_PUT_REQUEST,
		KFSW_FTP_OP_PUT_REQUEST,     KFSW_FTP_OP_GET_REQUEST,
		KFSW_FTP_OP_REMOVE_REQUEST,  KFSW_FTP_OP_GET_EXT_REQUEST,
		KFSW_FTP_OP_PUT_EXT_REQUEST, KFSW_FTP_OP_STATUS_REQUEST,
	};
	const size_t capacity = KFSW_FTP_PROTOCOL_HEADER_SIZE + KFSW_FTP_CHUNK_SIZE;
	uint8_t data[CSP_BUFFER_SIZE];
	uint32_t answers = 0U;

	for (uint32_t round = 0U; round < CONFIG_KFSW_FUZZ_TRANSFERS * fuzz_scale; round++) {
		uint8_t opcode = requests[fuzz_below(ARRAY_SIZE(requests))];
		uint32_t messages = 1U + fuzz_below(4U);
		csp_conn_t *connection =
			csp_connect(CSP_PRIO_NORM, FUZZ_NODE, CONFIG_KFSW_FTP_CSP_PORT, 1000U,
				    CSP_O_RDP | CSP_O_CRC32);
		csp_packet_t *packet;

		if (connection == NULL) {
			/* The one before is still timing out. */
			k_sleep(K_SECONDS(5));
			continue;
		}
		while (messages-- != 0U && csp_conn_is_active(connection)) {
			size_t size = ftp_message(data, opcode);

			if (!fuzz_one_in(3U)) {
				size = fuzz_mutate(data, size, capacity);
			}
			fuzz_note("file message", data, size);
			packet = csp_buffer_get(size);
			if (packet == NULL) {
				break;
			}
			memcpy(packet->data, data, size);
			packet->length = (uint16_t)size;
			csp_send(connection, packet);
			for (int count = 0;
			     count < 20 && (packet = csp_read(connection, 100U)) != NULL; count++) {
				answers++;
				csp_buffer_free(packet);
			}
			opcode = KFSW_FTP_OP_PUT_DATA;
		}
		csp_close(connection);
		if ((round % 100U) == 99U) {
			k_sleep(K_SECONDS(20));
			check_services();
		}
	}
	k_sleep(K_SECONDS(20));
	check_services();
	zassert_true(answers > CONFIG_KFSW_FUZZ_TRANSFERS * fuzz_scale / 2U, "%u answers", answers);
}

static void app_entry(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	(void)kfsw_app_main();
}

static void *setup(void)
{
	/* The simulator gives an option that is not used this value. */
	seed = (seed == UINT32_MAX) ? CONFIG_KFSW_FUZZ_SEED : seed;
	fuzz_scale = (fuzz_scale == UINT32_MAX) ? 1U : fuzz_scale;
	csp_iflist_add(&serial_link);
	k_thread_create(&app_thread, app_stack, K_THREAD_STACK_SIZEOF(app_stack), app_entry, NULL,
			NULL, NULL, 3, 0, K_NO_WAIT);
	k_thread_name_set(&app_thread, "app");
	k_sleep(K_SECONDS(5));
	zassert_true(kfsw_param_is_initialized());
	zassert_true(kfsw_ftp_is_started());
	fuzz_collect_parameters();
	free_buffers = (uint32_t)csp_buffer_remaining();
	return NULL;
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	state = MAX(seed * 2654435761U, 1U);
	note_count = 0U;
}

static void add_options(void)
{
	static struct args_struct_t options[] = {
		{.option = "fuzz-seed",
		 .name = "n",
		 .type = 'u',
		 .dest = (void *)&seed,
		 .descript = "Seed of the inputs"},
		{.option = "fuzz-scale",
		 .name = "n",
		 .type = 'u',
		 .dest = (void *)&fuzz_scale,
		 .descript = "Multiply the number of inputs"},
		ARG_TABLE_ENDMARKER,
	};

	native_add_command_line_opts(options);
}
NATIVE_TASK(add_options, PRE_BOOT_1, 10);

ZTEST_SUITE(app_fuzz, NULL, setup, before, NULL, NULL);
