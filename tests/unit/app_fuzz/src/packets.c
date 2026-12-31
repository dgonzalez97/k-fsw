#include <string.h>

#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>
#include <zephyr/sys/util.h>

#include <csp/csp.h>
#include <param/param_server.h>

#include <kfsw/services/fwu_lite.h>
#include <kfsw/services/hk.h>
#include <kfsw/services/parameter.h>

#include "fuzz.h"

/* Builders of valid requests, one for each service that reads a link. */

#define PARAMETERS_MAX 512U

static uint16_t parameter_ids[PARAMETERS_MAX];
static uint8_t parameter_types[PARAMETERS_MAX];
static char parameter_names[PARAMETERS_MAX][KFSW_PARAM_NAME_MAX + 1U];
static size_t parameter_count;

static uint64_t ticket;
static uint16_t ticket_command;
static uint16_t ticket_request;
static uint32_t generation;
static uint32_t transfer = 7U;

static const uint8_t image[300] = {0x3d, 0xb8, 0xf3, 0x96, 0x00, 0x00, 0x00, 0x00, 0x20};

static bool collect(const struct kfsw_param_info *info, void *context)
{
	ARG_UNUSED(context);
	if (parameter_count < PARAMETERS_MAX) {
		parameter_ids[parameter_count] = info->id;
		parameter_types[parameter_count] = (uint8_t)info->type;
		strcpy(parameter_names[parameter_count], info->name);
		parameter_count++;
	}
	return true;
}

void fuzz_collect_parameters(void)
{
	parameter_count = 0U;
	(void)kfsw_param_visit(collect, NULL);
}

uint16_t fuzz_parameter_id(void)
{
	return parameter_ids[fuzz_below(parameter_count)];
}

static uint32_t interesting(void)
{
	static const uint32_t values[] = {0U,      1U,          4U,          127U,       128U,
					  255U,    256U,        32767U,      32768U,     65535U,
					  65536U,  0x7fffffffU, 0x80000000U, UINT32_MAX, 1000U,
					  100000U, 16U,         200U,        10U,        2U};

	return fuzz_one_in(4U) ? fuzz_random() : values[fuzz_below(ARRAY_SIZE(values))];
}

/* The version 2 identifier: header in little-endian order, node, table bits. */
static size_t put_id(uint8_t *data, uint16_t id, bool with_offset)
{
	uint16_t header = BIT(14) | (id & 0x3ffU) | ((id > 0x3ffU) ? BIT(12) : 0U) |
			  (with_offset ? BIT(15) : 0U);
	size_t size = 0U;

	data[size++] = 0xcdU;
	sys_put_le16(header, &data[size]);
	size += 2U;
	if (with_offset) {
		data[size++] = (uint8_t)fuzz_below(3U);
	}
	sys_put_be16(fuzz_one_in(2U) ? 0U : FUZZ_NODE, &data[size]);
	size += 2U;
	if (id > 0x3ffU) {
		data[size++] = (uint8_t)((id & 0xfc00U) >> 8);
	}
	return size;
}

static size_t put_value(uint8_t *data, enum kfsw_param_type type)
{
	uint32_t value = interesting();
	size_t length;

	switch (type) {
	case KFSW_PARAM_STRING:
		length = fuzz_below(24U);
		data[0] = (uint8_t)(0xa0U | length);
		memset(&data[1], 'a' + (int)fuzz_below(26U), length);
		return 1U + length;
	case KFSW_PARAM_DATA:
		length = fuzz_below(40U);
		data[0] = 0xc4U;
		data[1] = (uint8_t)length;
		memset(&data[2], (int)value, length);
		return 2U + length;
	case KFSW_PARAM_FLOAT:
		data[0] = 0xcaU;
		sys_put_be32(value, &data[1]);
		return 5U;
	default:
		break;
	}
	if (value < 128U) {
		data[0] = (uint8_t)value;
		return 1U;
	}
	data[0] = 0xceU;
	sys_put_be32(value, &data[1]);
	return 5U;
}

static size_t parameter_request(uint8_t *data)
{
	size_t size = 2U;
	uint32_t entries = 1U + fuzz_below(4U);
	size_t pick;

	data[1] = fuzz_one_in(3U) ? (uint8_t)fuzz_random() : 0U;
	switch (fuzz_below(8U)) {
	case 0U:
		data[0] = PARAM_PULL_ALL_REQUEST_V2;
		memset(&data[2], 0, 10U);
		sys_put_be32(fuzz_one_in(2U) ? UINT32_MAX : fuzz_random(), &data[4]);
		return 12U;
	case 1U:
	case 2U:
	case 3U:
		data[0] = PARAM_PULL_REQUEST_V2;
		data[1] = fuzz_one_in(2U) ? 1U : 0U;
		while (entries-- != 0U) {
			size += put_id(&data[size], fuzz_parameter_id(), fuzz_one_in(4U));
			if (data[1] == 1U) {
				data[size++] = 0x01U;
			}
		}
		return size;
	case 4U:
		/* Version 1: node, array flag and identifier in one word. */
		data[0] = fuzz_one_in(2U) ? PARAM_PULL_REQUEST : PARAM_PUSH_REQUEST;
		data[size++] = 0xcdU;
		sys_put_be16((uint16_t)((FUZZ_NODE << 11) | (fuzz_parameter_id() & 0x1ffU)),
			     &data[size]);
		size += 2U;
		if (data[0] == PARAM_PUSH_REQUEST) {
			data[size++] = (uint8_t)fuzz_below(128U);
		}
		return size;
	default:
		data[0] = fuzz_one_in(8U) ? PARAM_PUSH_REQUEST_V2_HWID : PARAM_PUSH_REQUEST_V2;
		while (entries-- != 0U) {
			pick = fuzz_below(parameter_count);
			size += put_id(&data[size], parameter_ids[pick], fuzz_one_in(8U));
			size += put_value(&data[size], parameter_types[pick]);
		}
		if (data[0] == PARAM_PUSH_REQUEST_V2_HWID) {
			uint32_t any = 1234U;

			memcpy(&data[size], &any, sizeof(any));
			size += sizeof(any);
		}
		return size;
	}
}

static size_t list_request(uint8_t *data)
{
	const char *name = parameter_names[fuzz_below(parameter_count)];

	data[0] = (uint8_t)(3U + fuzz_below(5U));
	switch (data[0]) {
	case 3U:
		return 1U;
	case 4U:
		sys_put_be16((uint16_t)fuzz_below(8U), &data[1]);
		sys_put_be32(0U, &data[3]);
		return 7U;
	case 5U:
		memcpy(&data[1], name, strlen(name));
		return 1U + strlen(name);
	case 6U:
		data[1] = (uint8_t)fuzz_below(40U);
		return 2U;
	default:
		data[1] = (uint8_t)fuzz_below(40U);
		sys_put_be16((uint16_t)fuzz_below(3U), &data[2]);
		sys_put_be32(0U, &data[4]);
		return 8U;
	}
}

static size_t put_text(uint8_t *data, const char *text)
{
	data[0] = 3U;
	sys_put_be16((uint16_t)strlen(text), &data[1]);
	memcpy(&data[3], text, strlen(text));
	return 3U + strlen(text);
}

static size_t put_number(uint8_t *data, uint32_t value)
{
	data[0] = 1U;
	sys_put_be16(4U, &data[1]);
	sys_put_be32(value, &data[3]);
	return 7U;
}

/* Arguments as the registry lists them: n for a number, or a text. */
static const struct {
	uint16_t id;
	uint8_t count;
	const char *arguments[3];
} commands[] = {
	{1, 0, {NULL}},
	{2, 0, {NULL}},
	{3, 1, {"0000"}},
	{4, 0, {NULL}},
	{5, 1, {"n"}},
	{6, 2, {"n", "1:0 2:0 3:0 class=2 1:1"}},
	{6, 2, {"n", "class=1 4:0 5:0"}},
	{7, 2, {"n", "n"}},
	{8, 1, {"n"}},
	{9, 0, {NULL}},
	{10, 1, {"n"}},
	{11, 1, {"n"}},
	{12, 0, {NULL}},
	{13, 0, {NULL}},
	{16, 1, {"get"}},
	{16, 1, {"KFSWWSFK"}},
	{20, 1, {"probe.txt"}},
	{21, 3, {"+5", "n", "noop"}},
	{21, 3, {"@2000000000", "n", "event_tail 1"}},
	{22, 1, {"n"}},
	{23, 0, {NULL}},
};

static size_t command_request(uint8_t *data)
{
	size_t pick = fuzz_below(ARRAY_SIZE(commands));
	bool second = fuzz_one_in(2U);
	size_t header = second ? 20U : 12U;
	size_t size = header;

	memset(data, 0, header);
	data[0] = second ? 2U : 1U;
	data[1] = second ? 3U : 1U;
	sys_put_be16(commands[pick].id, &data[4]);
	sys_put_be16((uint16_t)(1U + fuzz_below(9U)), &data[6]);
	if (second && fuzz_one_in(3U) && ticket != 0U) {
		/* Execute with the ticket this node granted last. */
		data[1] = 5U;
		sys_put_be16(ticket_command, &data[4]);
		sys_put_be16(ticket_request, &data[6]);
		for (size_t index = 0U; index < ARRAY_SIZE(commands); index++) {
			if (commands[index].id == ticket_command) {
				pick = index;
				break;
			}
		}
		sys_put_be64(ticket, &data[12]);
	} else if (second) {
		sys_put_be64(((uint64_t)fuzz_random() << 32) | 1U, &data[12]);
	}
	data[3] = commands[pick].count;
	for (uint8_t index = 0U; index < commands[pick].count; index++) {
		const char *argument = commands[pick].arguments[index];

		size += (strcmp(argument, "n") == 0)
				? put_number(&data[size],
					     fuzz_one_in(3U) ? interesting() : fuzz_below(4U))
				: put_text(&data[size], argument);
	}
	sys_put_be16((uint16_t)(size - header), &data[8]);
	return size;
}

static size_t remexec_request(uint8_t *data)
{
	static const char *const lines[] = {
		"time",     "version", "storage info", "resmon show", "event stats",
		"time now", "",        "stor"};
	const char *text = lines[fuzz_below(ARRAY_SIZE(lines))];

	data[0] = 1U;
	data[1] = (uint8_t)(1U + fuzz_below(2U));
	sys_put_be16((uint16_t)strlen(text), &data[2]);
	memcpy(&data[4], text, strlen(text));
	return 4U + strlen(text);
}

static size_t log_request(uint8_t *data)
{
	data[0] = 2U;
	data[1] = (uint8_t)fuzz_below(2U);
	data[2] = (uint8_t)fuzz_below(4U);
	sys_put_be16((uint16_t)(1U + fuzz_below(8U)), &data[3]);
	memset(&data[5], 0x5a, 8U);
	return 13U;
}

static size_t hk_request(uint8_t *data)
{
	data[0] = KFSW_HK_PROTOCOL_VERSION;
	data[1] = (uint8_t)fuzz_below(CONFIG_KFSW_HK_REPORTS);
	data[2] = (uint8_t)(1U + fuzz_below(6U));
	sys_put_be16((uint16_t)fuzz_below(4U), &data[3]);
	if (fuzz_one_in(3U)) {
		data[1] = KFSW_HK_REPORT_ALL;
		data[5] = (uint8_t)fuzz_random();
		return 6U;
	}
	return 5U;
}

static size_t fwu_request(uint8_t *data)
{
	struct kfsw_fwu_image descriptor = {
		.size = sizeof(image),
		.crc32 = crc32_ieee(image, sizeof(image)),
		.block_size = KFSW_FWU_LITE_MAX_BLOCK_SIZE,
		.digest_present = true,
	};
	uint8_t payload[KFSW_FWU_LITE_MAX_PAYLOAD_SIZE];
	struct kfsw_fwu_lite_message message = {
		.version = KFSW_FWU_LITE_VERSION,
		.opcode = (uint8_t)(1U + fuzz_below(7U)),
		.request_id = 1U + fuzz_below(100U),
		.transfer_id = transfer,
		.generation = MAX(generation, 1U),
		.data = payload,
	};
	size_t size = 0U;

	if (message.opcode == KFSW_FWU_LITE_OP_BEGIN) {
		transfer = 1U + fuzz_below(20U);
		message.transfer_id = transfer;
		message.generation = 0U;
		if (fuzz_one_in(3U)) {
			descriptor.size = interesting();
		}
		kfsw_fwu_lite_pack_image(&descriptor, payload);
		message.data_size = KFSW_FWU_LITE_DESCRIPTOR_SIZE;
	} else if (message.opcode == KFSW_FWU_LITE_OP_BLOCK) {
		message.offset = fuzz_below(3U) * KFSW_FWU_LITE_MAX_BLOCK_SIZE;
		if (message.offset < sizeof(image)) {
			message.data_size =
				MIN(sizeof(image) - message.offset, KFSW_FWU_LITE_MAX_BLOCK_SIZE);
			memcpy(payload, &image[message.offset], message.data_size);
		} else {
			message.data_size = 1U;
			payload[0] = 0U;
		}
		message.crc32 = crc32_ieee(payload, message.data_size);
	} else if (message.opcode == KFSW_FWU_LITE_OP_START_FLASHING ||
		   message.opcode == KFSW_FWU_LITE_OP_GOLDEN) {
		memcpy(payload, "0000", KFSW_AUTHORITY_PIN_SIZE);
		message.data_size = KFSW_AUTHORITY_PIN_SIZE;
	}
	(void)kfsw_fwu_lite_encode(&message, data, KFSW_FWU_LITE_WIRE_SIZE, &size);
	return size;
}

static size_t management_request(uint8_t *data)
{
	memset(data, 0, 40U);
	data[1] = (uint8_t)(1U + fuzz_below(8U));
	if (fuzz_one_in(2U)) {
		strcpy((char *)&data[2], "KISS");
	}
	return 2U + fuzz_below(38U);
}

size_t fuzz_request(uint8_t *data, size_t capacity, uint8_t *port)
{
	size_t size;

	/* Every builder stays under this; the packet has room for all of it. */
	__ASSERT_NO_MSG(capacity >= 240U);
	switch (fuzz_below(12U)) {
	case 0U:
		*port = CSP_CMP;
		return management_request(data);
	case 1U:
		*port = (uint8_t)(1U + fuzz_below(20U));
		size = fuzz_below(200U);
		for (size_t index = 0U; index < size; index++) {
			data[index] = (uint8_t)fuzz_random();
		}
		return size;
	case 2U:
		*port = CONFIG_KFSW_REMEXEC_CSP_PORT;
		return remexec_request(data);
	case 3U:
	case 4U:
	case 5U:
		*port = CONFIG_KFSW_PARAM_PORT;
		return parameter_request(data);
	case 6U:
	case 7U:
		*port = CONFIG_KFSW_COMMAND_CSP_PORT;
		return command_request(data);
	case 8U:
		*port = CONFIG_KFSW_PARAM_LIST_PORT;
		return list_request(data);
	case 9U:
		*port = CONFIG_KFSW_FWU_LITE_CSP_PORT;
		return fwu_request(data);
	case 10U:
		*port = CONFIG_KFSW_HK_CSP_PORT;
		return hk_request(data);
	default:
		*port = CONFIG_KFSW_LOG_REMOTE_PORT;
		return log_request(data);
	}
}

/* Take the ticket or the transfer generation from a reply, for a later request. */
void fuzz_learn(uint8_t port, const uint8_t *data, size_t size)
{
	if (port == CONFIG_KFSW_COMMAND_CSP_PORT && size >= 20U && data[0] == 2U && data[1] == 4U &&
	    data[2] == 0U) {
		ticket_command = sys_get_be16(&data[4]);
		ticket_request = sys_get_be16(&data[6]);
		ticket = sys_get_be64(&data[12]);
	} else if (port == CONFIG_KFSW_FWU_LITE_CSP_PORT && size >= KFSW_FWU_LITE_HEADER_SIZE &&
		   data[2] == KFSW_FWU_LITE_OP_BEGIN && data[3] == 0U) {
		transfer = sys_get_be32(&data[8]);
		generation = sys_get_be32(&data[12]);
	}
}
