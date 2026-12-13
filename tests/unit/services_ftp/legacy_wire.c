/* Frozen pre-B071 wire codec (kfsw-services 487eb257). Keep opcode ceiling 17.
 * Tests exercise both mixed-version wire directions without two CSP routers. */
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/fs/fs.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#include <kfsw/platform/storage.h>

#include "ftp_internal.h"

int legacy_ftp_encode(uint8_t *buffer, size_t capacity, const struct kfsw_ftp_message *message,
		      size_t *encoded_size)
{
	size_t size;

	if ((buffer == NULL) || (message == NULL) || (encoded_size == NULL) ||
	    (message->opcode < KFSW_FTP_OP_MKDIR_REQUEST) || (message->opcode > 17U) ||
	    (message->path_size > KFSW_FTP_MAX_PATH_SIZE) ||
	    (message->data_size > KFSW_FTP_CHUNK_SIZE) ||
	    ((message->path_size != 0U) && (message->path == NULL)) ||
	    ((message->data_size != 0U) && (message->data == NULL))) {
		return -EINVAL;
	}

	size = KFSW_FTP_PROTOCOL_HEADER_SIZE + message->path_size + message->data_size;
	if (size > capacity) {
		return -EMSGSIZE;
	}

	buffer[0] = KFSW_FTP_PROTOCOL_VERSION;
	buffer[1] = message->opcode;
	buffer[2] = message->flags;
	buffer[3] = message->status;
	sys_put_be32(message->request_id, &buffer[4]);
	sys_put_be32(message->offset, &buffer[8]);
	sys_put_be32(message->total_size, &buffer[12]);
	sys_put_be32(message->crc32, &buffer[16]);
	sys_put_be16(message->path_size, &buffer[20]);
	sys_put_be16(message->data_size, &buffer[22]);
	if (message->path_size != 0U) {
		memcpy(&buffer[KFSW_FTP_PROTOCOL_HEADER_SIZE], message->path, message->path_size);
	}
	if (message->data_size != 0U) {
		memcpy(&buffer[KFSW_FTP_PROTOCOL_HEADER_SIZE + message->path_size], message->data,
		       message->data_size);
	}
	*encoded_size = size;
	return 0;
}

int legacy_ftp_decode(const uint8_t *buffer, size_t size, struct kfsw_ftp_message *message)
{
	size_t expected_size;

	if ((buffer == NULL) || (message == NULL) || (size < KFSW_FTP_PROTOCOL_HEADER_SIZE)) {
		return -EMSGSIZE;
	}
	if (buffer[0] != KFSW_FTP_PROTOCOL_VERSION) {
		return -EPROTONOSUPPORT;
	}
	if ((buffer[1] < KFSW_FTP_OP_MKDIR_REQUEST) || (buffer[1] > 17U)) {
		return -ENOTSUP;
	}

	memset(message, 0, sizeof(*message));
	message->opcode = buffer[1];
	message->flags = buffer[2];
	message->status = buffer[3];
	message->request_id = sys_get_be32(&buffer[4]);
	message->offset = sys_get_be32(&buffer[8]);
	message->total_size = sys_get_be32(&buffer[12]);
	message->crc32 = sys_get_be32(&buffer[16]);
	message->path_size = sys_get_be16(&buffer[20]);
	message->data_size = sys_get_be16(&buffer[22]);
	if ((message->path_size > KFSW_FTP_MAX_PATH_SIZE) ||
	    (message->data_size > KFSW_FTP_CHUNK_SIZE)) {
		return -EMSGSIZE;
	}

	expected_size = KFSW_FTP_PROTOCOL_HEADER_SIZE + message->path_size + message->data_size;
	if (expected_size != size) {
		return -EMSGSIZE;
	}
	message->path = &buffer[KFSW_FTP_PROTOCOL_HEADER_SIZE];
	message->data = &buffer[KFSW_FTP_PROTOCOL_HEADER_SIZE + message->path_size];
	if ((message->path_size != 0U) &&
	    (memchr(message->path, '\0', message->path_size) != NULL)) {
		return -EBADMSG;
	}
	return 0;
}
