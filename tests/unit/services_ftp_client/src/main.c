/*
 * FTP client request and response handling, with a scripted peer.
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/fff.h>
#include <zephyr/fs/fs.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/ztest.h>

#include <kfsw/platform/storage.h>
#include <kfsw/services/ftp.h>

#include "ftp_internal.h"
#include "ftp_link.h"

DEFINE_FFF_GLOBALS;

#define STORAGE_PARTITION_NODE DT_CHOSEN(kfsw_storage_partition)
#define LOCAL_NODE 7U
#define REMOTE_NODE 42U
#define MAX_NODE 63U
#define TEST_PATH "build"

// codechecker_false_positive [bugprone-sizeof-expression] fff records pointer arguments by value.
FAKE_VALUE_FUNC(int, __wrap_kfsw_ftp_link_connect, struct kfsw_ftp_link *, uint16_t);
// codechecker_false_positive [bugprone-sizeof-expression] fff records pointer arguments by value.
FAKE_VALUE_FUNC(int, __wrap_kfsw_ftp_link_send, struct kfsw_ftp_link *,
		const struct kfsw_ftp_message *);
// codechecker_false_positive [bugprone-sizeof-expression] fff records pointer arguments by value.
FAKE_VALUE_FUNC(int, __wrap_kfsw_ftp_link_receive, struct kfsw_ftp_link *,
		struct kfsw_ftp_link_frame *);
// codechecker_false_positive [bugprone-sizeof-expression] fff records pointer arguments by value.
FAKE_VOID_FUNC(__wrap_kfsw_ftp_link_release, struct kfsw_ftp_link_frame *);
// codechecker_false_positive [bugprone-sizeof-expression] fff records pointer arguments by value.
FAKE_VOID_FUNC(__wrap_kfsw_ftp_link_close, struct kfsw_ftp_link *);
FAKE_VALUE_FUNC(bool, __wrap_kfsw_ftp_link_is_ready);
FAKE_VALUE_FUNC(uint16_t, __wrap_kfsw_ftp_link_local_node);
FAKE_VALUE_FUNC(uint16_t, __wrap_kfsw_ftp_link_max_node);

/* The reply the scripted peer gives, and the request it was given. */
static struct kfsw_ftp_message reply;
static bool reply_echoes_request_id = true;
static struct kfsw_ftp_message sent_request;

static int capture_request(struct kfsw_ftp_link *link, const struct kfsw_ftp_message *message)
{
	ARG_UNUSED(link);

	sent_request = *message;
	return 0;
}

static int answer(struct kfsw_ftp_link *link, struct kfsw_ftp_link_frame *frame)
{
	ARG_UNUSED(link);

	memset(frame, 0, sizeof(*frame));
	frame->message = reply;
	if (reply_echoes_request_id) {
		frame->message.request_id = sent_request.request_id;
	}
	return 0;
}

static void erase_storage_partition(void)
{
	const struct flash_area *area;

	zassert_ok(flash_area_open(DT_FIXED_PARTITION_ID(STORAGE_PARTITION_NODE), &area));
	zassert_ok(flash_area_flatten(area, 0, area->fa_size));
	flash_area_close(area);
}

static void *client_setup(void)
{
	erase_storage_partition();
	zassert_ok(kfsw_storage_init());
	zassert_ok(kfsw_storage_mount());
	zassert_ok(kfsw_ftp_init());
	return NULL;
}

static void reset_client(void *fixture)
{
	ARG_UNUSED(fixture);

	RESET_FAKE(__wrap_kfsw_ftp_link_connect);
	RESET_FAKE(__wrap_kfsw_ftp_link_send);
	RESET_FAKE(__wrap_kfsw_ftp_link_receive);
	RESET_FAKE(__wrap_kfsw_ftp_link_release);
	RESET_FAKE(__wrap_kfsw_ftp_link_close);
	RESET_FAKE(__wrap_kfsw_ftp_link_is_ready);
	RESET_FAKE(__wrap_kfsw_ftp_link_local_node);
	RESET_FAKE(__wrap_kfsw_ftp_link_max_node);
	FFF_RESET_HISTORY();

	/* A transport that is up, and a node that is neither this one nor out
	 * of range, so each test only sets what it is about.
	 */
	__wrap_kfsw_ftp_link_is_ready_fake.return_val = true;
	__wrap_kfsw_ftp_link_local_node_fake.return_val = LOCAL_NODE;
	__wrap_kfsw_ftp_link_max_node_fake.return_val = MAX_NODE;
	__wrap_kfsw_ftp_link_send_fake.custom_fake = capture_request;
	__wrap_kfsw_ftp_link_receive_fake.custom_fake = answer;

	memset(&reply, 0, sizeof(reply));
	memset(&sent_request, 0, sizeof(sent_request));
	reply_echoes_request_id = true;
	reply.opcode = KFSW_FTP_OP_MKDIR_RESPONSE;
}

ZTEST_SUITE(services_ftp_client, NULL, client_setup, reset_client, NULL, NULL);

ZTEST(services_ftp_client, test_mkdir_asks_the_named_node_and_closes_after)
{
	zassert_ok(kfsw_ftp_mkdir(REMOTE_NODE, TEST_PATH));

	zassert_equal(__wrap_kfsw_ftp_link_connect_fake.arg1_val, REMOTE_NODE,
		      "the connection should be opened to the node that was named");
	zassert_equal(sent_request.opcode, KFSW_FTP_OP_MKDIR_REQUEST);
	zassert_equal(sent_request.path_size, (uint16_t)strlen(TEST_PATH),
		      "the path is carried by length, not as a string");
	zassert_equal(__wrap_kfsw_ftp_link_close_fake.call_count, 1U,
		      "a connection that was opened should be closed");
}

ZTEST(services_ftp_client, test_a_refusal_from_the_peer_becomes_its_errno)
{
	reply.status = KFSW_FTP_STATUS_ALREADY_EXISTS;

	zassert_equal(kfsw_ftp_mkdir(REMOTE_NODE, TEST_PATH), -EEXIST,
		      "the wire status should be reported as the matching errno");
	zassert_equal(__wrap_kfsw_ftp_link_close_fake.call_count, 1U,
		      "a refused request still closes its connection");
}

ZTEST(services_ftp_client, test_remove_asks_the_named_node_and_closes_after)
{
	reply.opcode = KFSW_FTP_OP_REMOVE_RESPONSE;
	zassert_ok(kfsw_ftp_remove(REMOTE_NODE, TEST_PATH));
	zassert_equal(__wrap_kfsw_ftp_link_connect_fake.arg1_val, REMOTE_NODE);
	zassert_equal(sent_request.opcode, KFSW_FTP_OP_REMOVE_REQUEST);
	zassert_equal(sent_request.path_size, strlen(TEST_PATH));
	zassert_mem_equal(sent_request.path, TEST_PATH, strlen(TEST_PATH));
	zassert_equal(__wrap_kfsw_ftp_link_close_fake.call_count, 1U);
}

ZTEST(services_ftp_client, test_remove_refusals_become_their_errno)
{
	reply.opcode = KFSW_FTP_OP_REMOVE_RESPONSE;
	reply.status = KFSW_FTP_STATUS_READ_ONLY;
	zassert_equal(kfsw_ftp_remove(REMOTE_NODE, "/hk/file"), -EROFS);
	reply.status = KFSW_FTP_STATUS_NOT_FOUND;
	zassert_equal(kfsw_ftp_remove(REMOTE_NODE, TEST_PATH), -ENOENT);
	reply.status = KFSW_FTP_STATUS_IO_ERROR;
	zassert_equal(kfsw_ftp_remove(REMOTE_NODE, TEST_PATH), -EIO);
	/* A full directory must not arrive as a filesystem fault. */
	reply.status = KFSW_FTP_STATUS_NOT_EMPTY;
	zassert_equal(kfsw_ftp_remove(REMOTE_NODE, TEST_PATH), -ENOTEMPTY);
	zassert_equal(__wrap_kfsw_ftp_link_close_fake.call_count, 4U);
}

ZTEST(services_ftp_client, test_remove_refuses_roots_before_connecting)
{
	zassert_equal(kfsw_ftp_remove(REMOTE_NODE, NULL), -EINVAL);
	zassert_equal(kfsw_ftp_remove(REMOTE_NODE, ""), -EINVAL);
	zassert_equal(kfsw_ftp_remove(REMOTE_NODE, "/"), -EINVAL);
	zassert_equal(kfsw_ftp_remove(REMOTE_NODE, "a/../b"), -EINVAL);
	zassert_equal(__wrap_kfsw_ftp_link_connect_fake.call_count, 0U);
}

ZTEST(services_ftp_client, test_remove_refuses_wrong_response)
{
	zassert_equal(kfsw_ftp_remove(REMOTE_NODE, TEST_PATH), -EBADMSG);
	zassert_equal(__wrap_kfsw_ftp_link_close_fake.call_count, 1U);
}

ZTEST(services_ftp_client, test_local_remove_requires_started_service)
{
	zassert_equal(kfsw_ftp_remove(LOCAL_NODE, TEST_PATH), -EACCES);
	zassert_equal(__wrap_kfsw_ftp_link_connect_fake.call_count, 0U);
}

ZTEST(services_ftp_client, test_an_answer_to_another_request_is_refused)
{
	reply_echoes_request_id = false;
	reply.request_id = 0xDEADBEEFU;

	zassert_equal(kfsw_ftp_mkdir(REMOTE_NODE, TEST_PATH), -EBADMSG,
		      "a reply carrying another request id is not this reply");
}

ZTEST(services_ftp_client, test_an_answer_of_the_wrong_kind_is_refused)
{
	reply.opcode = KFSW_FTP_OP_STAT_RESPONSE;

	zassert_equal(kfsw_ftp_mkdir(REMOTE_NODE, TEST_PATH), -EBADMSG,
		      "a stat response does not answer a mkdir");
}

ZTEST(services_ftp_client, test_a_connection_that_cannot_open_sends_nothing)
{
	__wrap_kfsw_ftp_link_connect_fake.return_val = -ENETUNREACH;

	zassert_equal(kfsw_ftp_mkdir(REMOTE_NODE, TEST_PATH), -ENETUNREACH);
	zassert_equal(__wrap_kfsw_ftp_link_send_fake.call_count, 0U,
		      "nothing should be sent down a connection that never opened");
}

ZTEST(services_ftp_client, test_a_send_that_fails_is_not_waited_on)
{
	__wrap_kfsw_ftp_link_send_fake.custom_fake = NULL;
	__wrap_kfsw_ftp_link_send_fake.return_val = -ENOTCONN;

	zassert_equal(kfsw_ftp_mkdir(REMOTE_NODE, TEST_PATH), -ENOTCONN);
	zassert_equal(__wrap_kfsw_ftp_link_receive_fake.call_count, 0U,
		      "a request that was not sent has no reply to wait for");
	zassert_equal(__wrap_kfsw_ftp_link_close_fake.call_count, 1U,
		      "the connection is closed even when the request failed");
}

ZTEST(services_ftp_client, test_a_peer_that_never_answers_reports_the_timeout)
{
	__wrap_kfsw_ftp_link_receive_fake.custom_fake = NULL;
	__wrap_kfsw_ftp_link_receive_fake.return_val = -ETIMEDOUT;

	zassert_equal(kfsw_ftp_mkdir(REMOTE_NODE, TEST_PATH), -ETIMEDOUT);
	zassert_equal(__wrap_kfsw_ftp_link_close_fake.call_count, 1U);
}

ZTEST(services_ftp_client, test_a_transport_that_is_down_is_refused_before_connecting)
{
	__wrap_kfsw_ftp_link_is_ready_fake.return_val = false;

	zassert_not_equal(kfsw_ftp_mkdir(REMOTE_NODE, TEST_PATH), 0,
			  "a client with no transport cannot serve a remote request");
	zassert_equal(__wrap_kfsw_ftp_link_connect_fake.call_count, 0U,
		      "nothing should be dialled when the transport is down");
}

ZTEST(services_ftp_client, test_a_node_beyond_the_transport_is_refused)
{
	zassert_not_equal(kfsw_ftp_mkdir(MAX_NODE + 1U, TEST_PATH), 0,
			  "a node the transport cannot address is not a request to send");
	zassert_equal(__wrap_kfsw_ftp_link_connect_fake.call_count, 0U);
}

ZTEST(services_ftp_client, test_stat_reads_the_type_size_and_checksum_it_was_given)
{
	struct kfsw_ftp_stat info = {0};

	reply.opcode = KFSW_FTP_OP_STAT_RESPONSE;
	reply.flags = KFSW_FTP_ENTRY_FILE;
	reply.total_size = 4096U;
	reply.crc32 = 0x1234ABCDU;

	zassert_ok(kfsw_ftp_stat(REMOTE_NODE, TEST_PATH, &info));

	zassert_equal(info.type, KFSW_FTP_ENTRY_FILE);
	zassert_equal(info.size, 4096U);
	zassert_equal(info.crc32, 0x1234ABCDU);
}

ZTEST(services_ftp_client, test_a_stat_answer_that_is_neither_file_nor_directory_is_refused)
{
	struct kfsw_ftp_stat info = {0};

	reply.opcode = KFSW_FTP_OP_STAT_RESPONSE;
	reply.flags = 0x7FU;

	zassert_equal(kfsw_ftp_stat(REMOTE_NODE, TEST_PATH, &info), -EBADMSG,
		      "an entry type that is not one of the two is not an answer");
}

ZTEST(services_ftp_client, test_a_stat_answer_carrying_a_body_is_refused)
{
	struct kfsw_ftp_stat info = {0};
	static const uint8_t body[] = {0xAAU, 0xBBU};

	reply.opcode = KFSW_FTP_OP_STAT_RESPONSE;
	reply.flags = KFSW_FTP_ENTRY_FILE;
	reply.data = body;
	reply.data_size = (uint16_t)sizeof(body);

	zassert_equal(kfsw_ftp_stat(REMOTE_NODE, TEST_PATH, &info), -EBADMSG,
		      "a stat answer carries its values in the header, not a body");
}

static int lose_put_receipt(struct kfsw_ftp_link *link, struct kfsw_ftp_link_frame *frame)
{
	ARG_UNUSED(link);
	if (__wrap_kfsw_ftp_link_receive_fake.call_count > 1U) {
		return -ETIMEDOUT;
	}
	memset(frame, 0, sizeof(*frame));
	frame->message.opcode = KFSW_FTP_OP_PUT_READY;
	frame->message.request_id = sent_request.request_id;
	return 0;
}

static void lost_put_result(const char *remote_path, int expected)
{
	struct fs_file_t file;
	const uint8_t bytes[] = {1U, 2U, 3U, 4U};
	struct kfsw_ftp_transfer_result result;
	fs_file_t_init(&file);
	zassert_ok(fs_open(&file, KFSW_FTP_ROOT_PATH "/authority-source.bin",
			   FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC));
	zassert_equal(fs_write(&file, bytes, sizeof(bytes)), sizeof(bytes));
	zassert_ok(fs_close(&file));
	__wrap_kfsw_ftp_link_receive_fake.custom_fake = lose_put_receipt;
	zassert_equal(kfsw_ftp_put(REMOTE_NODE, "authority-source.bin", remote_path, &result),
		      expected);
	zassert_equal(__wrap_kfsw_ftp_link_connect_fake.call_count, 1U);
	zassert_equal(__wrap_kfsw_ftp_link_send_fake.call_count, 2U);
	zassert_ok(fs_unlink(KFSW_FTP_ROOT_PATH "/authority-source.bin"));
}

ZTEST(services_ftp_client, test_lost_firmware_put_receipt_is_unknown_without_retry)
{
	lost_put_result(CONFIG_KFSW_FTP_FIRMWARE_PATH, -EINPROGRESS);
}

ZTEST(services_ftp_client, test_lost_file_put_receipt_remains_timeout)
{
	lost_put_result("ordinary.bin", -ETIMEDOUT);
}

static uint32_t offered_size;

static int offer_then_go_silent(struct kfsw_ftp_link *link, struct kfsw_ftp_link_frame *frame)
{
	ARG_UNUSED(link);
	if (__wrap_kfsw_ftp_link_receive_fake.call_count > 1U) {
		return -ETIMEDOUT;
	}
	memset(frame, 0, sizeof(*frame));
	frame->message.opcode = KFSW_FTP_OP_GET_INFO;
	frame->message.request_id = sent_request.request_id;
	frame->message.total_size = offered_size;
	return 0;
}

/* The old partial is deleted before the first byte, so its space is free. */
ZTEST(services_ftp_client, test_a_partial_does_not_take_the_space_of_its_own_restart)
{
	static const char partial[] = KFSW_FTP_ROOT_PATH "/large.bin.part";
	struct kfsw_ftp_transfer_result result;
	uint8_t block[256] = {0};
	struct fs_statvfs volume;
	struct fs_file_t file;

	zassert_ok(fs_statvfs(KFSW_FTP_ROOT_PATH, &volume));
	offered_size = (uint32_t)(volume.f_bfree * volume.f_frsize * 3U / 5U);
	offered_size -= offered_size % sizeof(block);
	fs_file_t_init(&file);
	zassert_ok(fs_open(&file, partial, FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC));
	for (uint32_t written = 0U; written < offered_size; written += sizeof(block)) {
		zassert_equal(fs_write(&file, block, sizeof(block)), sizeof(block));
	}
	zassert_ok(fs_close(&file));

	__wrap_kfsw_ftp_link_receive_fake.custom_fake = offer_then_go_silent;
	/* Accepted, and then the scripted peer sends no data. */
	zassert_equal(kfsw_ftp_get(REMOTE_NODE, "large.bin", "large.bin", &result), -ETIMEDOUT);
	(void)fs_unlink(partial);
	(void)fs_unlink(KFSW_FTP_ROOT_PATH "/large.bin.part.map");
}

/* Nothing can continue a range, so its partial must not stay and hold space. */
ZTEST(services_ftp_client, test_a_failed_range_leaves_no_partial)
{
	const struct kfsw_ftp_options options = {.range = true, .length = 64U};
	struct kfsw_ftp_transfer_result result;
	struct fs_dirent entry;

	offered_size = options.length;
	__wrap_kfsw_ftp_link_receive_fake.custom_fake = offer_then_go_silent;
	zassert_equal(kfsw_ftp_get_ex(REMOTE_NODE, "whole.bin", "range.bin", &options, &result),
		      -ETIMEDOUT);
	zassert_equal(fs_stat(KFSW_FTP_ROOT_PATH "/range.bin.part.map", &entry), -ENOENT);
	zassert_equal(fs_stat(KFSW_FTP_ROOT_PATH "/range.bin.part", &entry), -ENOENT,
		      "the partial was left behind");
}

ZTEST(services_ftp_client, test_authority_denial_wire_status_is_distinct)
{
	zassert_equal(kfsw_ftp_errno_to_wire_status(-EACCES), KFSW_FTP_STATUS_DENIED);
	zassert_equal(kfsw_ftp_wire_status_to_errno(KFSW_FTP_STATUS_DENIED), -EACCES);
}
