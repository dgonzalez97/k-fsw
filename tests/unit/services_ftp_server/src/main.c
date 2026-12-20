#include <string.h>

#include <zephyr/devicetree.h>
#include <zephyr/fs/fs.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/crc.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include <kfsw/platform/storage.h>
#include <kfsw/services/ftp.h>

#include "ftp_internal.h"
#include "ftp_link.h"

int legacy_ftp_encode(uint8_t *buffer, size_t capacity, const struct kfsw_ftp_message *message,
		      size_t *encoded_size);
int legacy_ftp_decode(const uint8_t *buffer, size_t size, struct kfsw_ftp_message *message);

#define STORAGE_PARTITION_NODE DT_CHOSEN(kfsw_storage_partition)
#define STORAGE_PARTITION_ID DT_FIXED_PARTITION_ID(STORAGE_PARTITION_NODE)
#define MAX_RESPONSES 16
#define TEST_PAYLOAD 64U

/*
 * File transfer server request handling over a fake link: missing files, paths
 * outside the sandbox, writes to the read-only root and unknown opcodes. Every
 * refusal must reach the peer as a status.
 */

/* The request the fake link will hand over, and the responses it collects. */
static struct {
	struct kfsw_ftp_message request;
	uint8_t path[KFSW_FTP_MAX_PATH_SIZE + 1U];
	uint8_t data[TEST_PAYLOAD];
	int receive_result;
	bool receive_consumed;

	unsigned int sends;
	unsigned int releases;
	struct kfsw_ftp_message response[MAX_RESPONSES];
	uint8_t response_data[MAX_RESPONSES][KFSW_FTP_CHUNK_SIZE];
} link_fake;

int __wrap_kfsw_ftp_link_receive(struct kfsw_ftp_link *link, struct kfsw_ftp_link_frame *frame)
{
	ARG_UNUSED(link);
	if (link_fake.receive_result != 0) {
		return link_fake.receive_result;
	}
	if (link_fake.receive_consumed) {
		return -ETIMEDOUT;
	}
	link_fake.receive_consumed = true;
	frame->message = link_fake.request;
	frame->buffer = &link_fake;
	return 0;
}

void __wrap_kfsw_ftp_link_release(struct kfsw_ftp_link_frame *frame)
{
	link_fake.releases++;
	frame->buffer = NULL;
}

int __wrap_kfsw_ftp_link_send(struct kfsw_ftp_link *link, const struct kfsw_ftp_message *message)
{
	ARG_UNUSED(link);
	if (link_fake.sends < MAX_RESPONSES) {
		link_fake.response[link_fake.sends] = *message;
		if (message->data_size != 0U) {
			memcpy(link_fake.response_data[link_fake.sends], message->data,
			       message->data_size);
			link_fake.response[link_fake.sends].data =
				link_fake.response_data[link_fake.sends];
		}
	}
	link_fake.sends++;
	return 0;
}

uint16_t __wrap_kfsw_ftp_link_max_payload(void)
{
	return TEST_PAYLOAD;
}

static void erase_storage_partition(void)
{
	const struct flash_area *area;
	int result;

	zassert_ok(flash_area_open(STORAGE_PARTITION_ID, &area),
		   "the storage partition would not open");
	result = flash_area_flatten(area, 0, area->fa_size);
	flash_area_close(area);
	zassert_ok(result, "the storage partition would not erase");
}

/* Builds the request the fake link will deliver on the next serve. */
static uint64_t time_offset;
static uint16_t source_node;

static void given_request(uint8_t opcode, const char *path)
{
	time_offset = 0U;
	memset(&link_fake, 0, sizeof(link_fake));
	link_fake.request.opcode = opcode;
	link_fake.request.request_id = 0x1234U;
	if (path != NULL) {
		size_t length = strlen(path);

		zassert_true(length <= KFSW_FTP_MAX_PATH_SIZE, "the test path is too long");
		memcpy(link_fake.path, path, length);
		link_fake.request.path = link_fake.path;
		link_fake.request.path_size = (uint16_t)length;
	}
}

static void serve(void)
{
	/* All legacy requests pass through the old client codec and new server
	 * decoder. Static storage keeps borrowed payloads valid while serving. */
	static uint8_t old_wire[KFSW_FTP_PROTOCOL_HEADER_SIZE + KFSW_FTP_MAX_PATH_SIZE +
				KFSW_FTP_CHUNK_SIZE];
	if (link_fake.request.opcode >= 1 && link_fake.request.opcode <= 17) {
		size_t size;
		zassert_ok(
			legacy_ftp_encode(old_wire, sizeof(old_wire), &link_fake.request, &size));
		zassert_ok(kfsw_ftp_protocol_decode(old_wire, size, &link_fake.request));
	}
	struct kfsw_ftp_link link = {.connection = NULL, .peer = source_node};

	kfsw_ftp_serve_connection(&link);
}

static void write_file(const char *path, const char *contents)
{
	struct fs_file_t file;
	size_t length = strlen(contents);

	(void)fs_mkdir(KFSW_FTP_STORAGE_ROOT);
	fs_file_t_init(&file);
	zassert_ok(fs_open(&file, path, FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC),
		   "the fixture file would not open");
	zassert_equal(fs_write(&file, contents, length), (ssize_t)length,
		      "the fixture file was not written");
	zassert_ok(fs_close(&file), "the fixture file would not close");
}

static void *ftp_setup(void)
{
	erase_storage_partition();
	zassert_ok(kfsw_storage_init(), "storage did not start");
	zassert_ok(kfsw_storage_mount(), "storage did not mount");
	zassert_ok(kfsw_ftp_init(), "the file transfer service did not start");
	return NULL;
}

uint64_t __real_kfsw_time_monotonic_ms(void);
uint64_t __wrap_kfsw_time_monotonic_ms(void)
{
	return __real_kfsw_time_monotonic_ms() + time_offset;
}

static void ftp_before(void *fixture)
{
	ARG_UNUSED(fixture);
#if CONFIG_KFSW_FTP_PROTECTED_READ
	kfsw_ftp_unlock(UINT16_MAX);
#endif
	source_node = 0U;
	memset(&link_fake, 0, sizeof(link_fake));
}

ZTEST_SUITE(kfsw_ftp_server, NULL, ftp_setup, ftp_before, NULL, NULL);

/*
 * A request that can't be delivered still gets an answer.
 */
ZTEST(kfsw_ftp_server, test_a_request_that_never_arrived_is_still_answered)
{
	memset(&link_fake, 0, sizeof(link_fake));
	link_fake.receive_result = -EIO;

	serve();

	zassert_equal(link_fake.sends, 1U, "a failed receive produced no answer");
	zassert_equal(link_fake.response[0].status, KFSW_FTP_STATUS_INVALID_REQUEST,
		      "a failed receive was not reported as a bad request");
}

/* A transport error gets a different status, telling the peer not to resend. */
ZTEST(kfsw_ftp_server, test_an_unsupported_frame_says_unsupported)
{
	memset(&link_fake, 0, sizeof(link_fake));
	link_fake.receive_result = -EPROTONOSUPPORT;

	serve();

	zassert_equal(link_fake.sends, 1U, "an unsupported frame produced no answer");
	zassert_equal(link_fake.response[0].status, KFSW_FTP_STATUS_UNSUPPORTED,
		      "an unsupported frame was reported as merely invalid");
}

/* An opcode from a version this build does not know is refused, not ignored. */
ZTEST(kfsw_ftp_server, test_an_unknown_opcode_is_refused)
{
	given_request(200U, "/thing");

	serve();

	zassert_equal(link_fake.sends, 1U, "an unknown opcode produced no answer");
	zassert_equal(link_fake.response[0].status, KFSW_FTP_STATUS_INVALID_REQUEST,
		      "an unknown opcode was not refused");
	zassert_equal(link_fake.releases, 1U, "the request frame was not released");
}

/*
 * Paths outside the root are refused.
 */
ZTEST(kfsw_ftp_server, test_a_path_climbing_out_of_the_sandbox_is_refused)
{
	given_request(KFSW_FTP_OP_STAT_REQUEST, "/../../etc/passwd");

	serve();

	zassert_equal(link_fake.sends, 1U, "an escaping path produced no answer");
	zassert_equal(link_fake.response[0].status, KFSW_FTP_STATUS_INVALID_PATH,
		      "a path climbing out of the sandbox was not refused");
}

ZTEST(kfsw_ftp_server, test_a_request_with_no_path_is_refused)
{
	given_request(KFSW_FTP_OP_STAT_REQUEST, NULL);

	serve();

	zassert_equal(link_fake.sends, 1U, "a request with no path produced no answer");
	zassert_equal(link_fake.response[0].status, KFSW_FTP_STATUS_INVALID_PATH,
		      "a request naming nothing was accepted");
}

/*
 * Writes to the read-only root are refused before a file is opened.
 */
ZTEST(kfsw_ftp_server, test_writing_into_the_read_only_root_is_refused)
{
	given_request(KFSW_FTP_OP_MKDIR_REQUEST, "/hk/mine");

	serve();

	zassert_equal(link_fake.sends, 1U, "a write into the read-only root produced no answer");
	zassert_equal(link_fake.response[0].opcode, KFSW_FTP_OP_MKDIR_RESPONSE,
		      "the refusal did not answer the request it refused");
	zassert_not_equal(link_fake.response[0].status, KFSW_FTP_STATUS_OK,
			  "a directory was created inside the read-only root");
}

ZTEST(kfsw_ftp_server, test_uploading_into_the_read_only_root_is_refused)
{
	given_request(KFSW_FTP_OP_PUT_REQUEST, "/hk/report0.bin");
	link_fake.request.total_size = 4U;

	serve();

	zassert_equal(link_fake.sends, 1U, "an upload into the read-only root produced no answer");
	zassert_not_equal(link_fake.response[0].status, KFSW_FTP_STATUS_OK,
			  "a file was accepted into the read-only root");
}

/* The wire half of resume; the engine half is in services_ftp_transfer. */
ZTEST(kfsw_ftp_server, test_an_upload_is_offered_the_partial_it_left_behind)
{
	static const char partial[] = "half";
	const uint32_t total = 16U;
	const uint32_t whole_crc = 0xC0FFEEU;

	write_file(KFSW_FTP_STORAGE_ROOT "/resume.bin.part", partial);
	zassert_ok(
		kfsw_ftp_partial_note_write(KFSW_FTP_STORAGE_ROOT "/resume.bin", total, whole_crc));

	given_request(KFSW_FTP_OP_PUT_REQUEST, "/resume.bin");
	link_fake.request.total_size = total;
	link_fake.request.crc32 = whole_crc;
	link_fake.request.flags = KFSW_FTP_FLAG_RESUME;

	serve();

	zassert_true(link_fake.sends >= 1U, "the upload was not answered");
	zassert_equal(link_fake.response[0].opcode, KFSW_FTP_OP_PUT_READY);
	zassert_equal(link_fake.response[0].status, KFSW_FTP_STATUS_OK);
	zassert_equal(link_fake.response[0].offset, (uint32_t)(sizeof(partial) - 1U),
		      "the ready reply should name the bytes already held");
}

/* A client that does not ask for it gets the original behaviour. */
ZTEST(kfsw_ftp_server, test_an_upload_without_the_resume_flag_starts_over)
{
	static const char partial[] = "half";
	const uint32_t total = 16U;
	const uint32_t whole_crc = 0xC0FFEEU;

	write_file(KFSW_FTP_STORAGE_ROOT "/plain.bin.part", partial);
	zassert_ok(
		kfsw_ftp_partial_note_write(KFSW_FTP_STORAGE_ROOT "/plain.bin", total, whole_crc));

	given_request(KFSW_FTP_OP_PUT_REQUEST, "/plain.bin");
	link_fake.request.total_size = total;
	link_fake.request.crc32 = whole_crc;

	serve();

	zassert_true(link_fake.sends >= 1U, "the upload was not answered");
	zassert_equal(link_fake.response[0].opcode, KFSW_FTP_OP_PUT_READY);
	zassert_equal(link_fake.response[0].offset, 0U,
		      "an upload that did not ask must start at 0");
}

/* An unknown flag is still refused. */
ZTEST(kfsw_ftp_server, test_an_upload_with_an_unknown_flag_is_refused)
{
	given_request(KFSW_FTP_OP_PUT_REQUEST, "/flagged.bin");
	link_fake.request.total_size = 4U;
	link_fake.request.flags = 0x80U;

	serve();

	zassert_equal(link_fake.sends, 1U, "the upload produced no answer");
	zassert_equal(link_fake.response[0].opcode, KFSW_FTP_OP_PUT_RESULT);
	zassert_not_equal(link_fake.response[0].status, KFSW_FTP_STATUS_OK);
}

/*
 * The download half of resume: the client says how much of this file it holds,
 * and this node sends only the rest.
 */
ZTEST(kfsw_ftp_server, test_a_download_sends_only_what_the_client_is_missing)
{
	static const char contents[] = "0123456789abcdef";
	const uint32_t total = (uint32_t)(sizeof(contents) - 1U);
	const uint32_t held = 8U;

	write_file(KFSW_FTP_STORAGE_ROOT "/down.bin", contents);
	given_request(KFSW_FTP_OP_GET_REQUEST, "/down.bin");
	link_fake.request.flags = KFSW_FTP_FLAG_RESUME;
	link_fake.request.offset = held;
	link_fake.request.total_size = total;
	link_fake.request.crc32 = crc32_ieee((const uint8_t *)contents, total);

	serve();

	zassert_true(link_fake.sends >= 3U, "the download was not answered with data");
	zassert_equal(link_fake.response[0].opcode, KFSW_FTP_OP_GET_INFO);
	zassert_equal(link_fake.response[0].status, KFSW_FTP_STATUS_OK);
	zassert_equal(link_fake.response[0].offset, held,
		      "the info reply should name the bytes the client already holds");
	zassert_equal(link_fake.response[1].opcode, KFSW_FTP_OP_GET_DATA);
	zassert_equal(link_fake.response[1].offset, held, "the first chunk restarted the file");
	zassert_equal(link_fake.response[1].data_size, (uint16_t)(total - held),
		      "the whole file was sent to a client that only needed the rest");
	zassert_mem_equal(link_fake.response[1].data, &contents[held], total - held,
			  "the chunk did not continue where the client left off");
}

/* A claim about content this node no longer has is refused, not stitched. */
ZTEST(kfsw_ftp_server, test_a_download_claim_for_other_content_starts_over)
{
	static const char contents[] = "0123456789abcdef";
	const uint32_t total = (uint32_t)(sizeof(contents) - 1U);

	write_file(KFSW_FTP_STORAGE_ROOT "/changed.bin", contents);
	given_request(KFSW_FTP_OP_GET_REQUEST, "/changed.bin");
	link_fake.request.flags = KFSW_FTP_FLAG_RESUME;
	link_fake.request.offset = 8U;
	link_fake.request.total_size = total;
	link_fake.request.crc32 = 0xDEADBEEFU;

	serve();

	zassert_true(link_fake.sends >= 3U, "the download was not answered with data");
	zassert_equal(link_fake.response[0].opcode, KFSW_FTP_OP_GET_INFO);
	zassert_equal(link_fake.response[0].offset, 0U,
		      "a claim about different content was honoured");
	zassert_equal(link_fake.response[1].data_size, (uint16_t)total,
		      "a refused claim should send the file whole");
}

/* Reading it is allowed. */
ZTEST(kfsw_ftp_server, test_the_read_only_root_can_still_be_read)
{
	(void)fs_mkdir(KFSW_FTP_READONLY_ROOT);
	write_file(KFSW_FTP_READONLY_ROOT "/sample.bin", "0123456789");

	given_request(KFSW_FTP_OP_STAT_REQUEST, "/hk/sample.bin");
	serve();

	zassert_equal(link_fake.sends, 1U, "a read of the read-only root produced no answer");
	zassert_equal(link_fake.response[0].status, KFSW_FTP_STATUS_OK,
		      "the read-only root could not be read");
	zassert_equal(link_fake.response[0].total_size, 10U, "the size reported is not the size");
}

ZTEST(kfsw_ftp_server, test_a_file_that_is_not_there_says_so)
{
	given_request(KFSW_FTP_OP_STAT_REQUEST, "/absent.bin");

	serve();

	zassert_equal(link_fake.sends, 1U, "a missing file produced no answer");
	zassert_equal(link_fake.response[0].status, KFSW_FTP_STATUS_NOT_FOUND,
		      "a missing file was not reported missing");
}

ZTEST(kfsw_ftp_server, test_a_directory_is_made_and_then_already_exists)
{
	given_request(KFSW_FTP_OP_MKDIR_REQUEST, "/made");
	serve();
	zassert_equal(link_fake.response[0].status, KFSW_FTP_STATUS_OK,
		      "the directory was not created");

	given_request(KFSW_FTP_OP_MKDIR_REQUEST, "/made");
	serve();
	zassert_equal(link_fake.response[0].status, KFSW_FTP_STATUS_ALREADY_EXISTS,
		      "making a directory twice was not reported as already existing");
}

static void assert_remove_response(uint8_t status)
{
	zassert_equal(link_fake.sends, 1U);
	zassert_equal(link_fake.response[0].opcode, KFSW_FTP_OP_REMOVE_RESPONSE);
	zassert_equal(link_fake.response[0].request_id, link_fake.request.request_id);
	zassert_equal(link_fake.response[0].status, status);
	zassert_equal(link_fake.releases, 1U);
}

ZTEST(kfsw_ftp_server, test_remove_file_and_empty_directory)
{
	struct fs_dirent entry;
	struct kfsw_ftp_stats before;
	struct kfsw_ftp_stats after;

	zassert_ok(kfsw_ftp_get_stats(&before));
	zassert_ok(fs_mkdir(KFSW_FTP_STORAGE_ROOT "/remove-empty"));
	write_file(KFSW_FTP_STORAGE_ROOT "/remove-empty/file", "remove me");
	given_request(KFSW_FTP_OP_REMOVE_REQUEST, "/remove-empty/file");
	serve();
	assert_remove_response(KFSW_FTP_STATUS_OK);
	zassert_equal(fs_stat(KFSW_FTP_STORAGE_ROOT "/remove-empty/file", &entry), -ENOENT);

	given_request(KFSW_FTP_OP_REMOVE_REQUEST, "/remove-empty");
	serve();
	assert_remove_response(KFSW_FTP_STATUS_OK);
	zassert_equal(fs_stat(KFSW_FTP_STORAGE_ROOT "/remove-empty", &entry), -ENOENT);
	zassert_ok(kfsw_ftp_get_stats(&after));
	zassert_equal(after.transfers, before.transfers);
	zassert_equal(after.failures, before.failures);
	zassert_equal(after.bytes, before.bytes);
}

ZTEST(kfsw_ftp_server, test_remove_refuses_nonempty_directory)
{
	struct fs_file_t file;
	struct fs_dirent entry;
	char contents[7];

	zassert_ok(fs_mkdir(KFSW_FTP_STORAGE_ROOT "/remove-full"));
	write_file(KFSW_FTP_STORAGE_ROOT "/remove-full/file", "keep me");
	given_request(KFSW_FTP_OP_REMOVE_REQUEST, "/remove-full");
	serve();
	assert_remove_response(KFSW_FTP_STATUS_NOT_EMPTY);
	zassert_ok(fs_stat(KFSW_FTP_STORAGE_ROOT "/remove-full", &entry));
	fs_file_t_init(&file);
	zassert_ok(fs_open(&file, KFSW_FTP_STORAGE_ROOT "/remove-full/file", FS_O_READ));
	zassert_equal(fs_read(&file, contents, sizeof(contents)), sizeof(contents));
	zassert_mem_equal(contents, "keep me", sizeof(contents));
	zassert_ok(fs_close(&file));
}

ZTEST(kfsw_ftp_server, test_remove_refuses_readonly_paths)
{
	struct fs_dirent entry;
	const char *paths[] = {"/hk/remove.bin", "hk/remove.bin", "/hk", "/boot/file"};
	int result = fs_mkdir(KFSW_FTP_READONLY_ROOT);

	zassert_true((result == 0) || (result == -EEXIST));
	write_file(KFSW_FTP_READONLY_ROOT "/remove.bin", "housekeeping");
	for (size_t i = 0U; i < ARRAY_SIZE(paths); i++) {
		given_request(KFSW_FTP_OP_REMOVE_REQUEST, paths[i]);
		serve();
		assert_remove_response(KFSW_FTP_STATUS_READ_ONLY);
	}
	zassert_ok(fs_stat(KFSW_FTP_READONLY_ROOT "/remove.bin", &entry));
	zassert_equal(entry.size, strlen("housekeeping"));
}

ZTEST(kfsw_ftp_server, test_remove_refuses_roots_and_invalid_paths)
{
	const char *paths[] = {NULL, "", "/", "a/../b"};
	struct fs_dirent entry;

	for (size_t i = 0U; i < ARRAY_SIZE(paths); i++) {
		given_request(KFSW_FTP_OP_REMOVE_REQUEST, paths[i]);
		serve();
		assert_remove_response(KFSW_FTP_STATUS_INVALID_PATH);
	}
	zassert_ok(fs_stat(KFSW_FTP_STORAGE_ROOT, &entry));
	zassert_equal(entry.type, FS_DIR_ENTRY_DIR);
}

ZTEST(kfsw_ftp_server, test_remove_missing_path)
{
	given_request(KFSW_FTP_OP_REMOVE_REQUEST, "/remove-missing");
	serve();
	assert_remove_response(KFSW_FTP_STATUS_NOT_FOUND);
}

ZTEST(kfsw_ftp_server, test_remove_recovers_free_bytes)
{
	static char contents[16385];
	struct kfsw_storage_info before;
	struct kfsw_storage_info written;
	struct kfsw_storage_info removed;

	memset(contents, 'a', sizeof(contents) - 1U);
	zassert_ok(kfsw_storage_get_info(&before));
	write_file(KFSW_FTP_STORAGE_ROOT "/remove-space", contents);
	zassert_ok(kfsw_storage_get_info(&written));
	zassert_true(written.free_bytes < before.free_bytes);
	given_request(KFSW_FTP_OP_REMOVE_REQUEST, "/remove-space");
	serve();
	assert_remove_response(KFSW_FTP_STATUS_OK);
	zassert_ok(kfsw_storage_get_info(&removed));
	zassert_true(removed.free_bytes >= written.free_bytes + sizeof(contents) - 1U);
	printk("Remote remove recovered %llu free bytes\n",
	       (unsigned long long)(removed.free_bytes - written.free_bytes));
}

ZTEST(kfsw_ftp_server, test_remove_refuses_payload_fields)
{
	struct fs_dirent entry;

	write_file(KFSW_FTP_STORAGE_ROOT "/remove-invalid", "keep me");
	given_request(KFSW_FTP_OP_REMOVE_REQUEST, "/remove-invalid");
	link_fake.request.offset = 1U;
	serve();
	assert_remove_response(KFSW_FTP_STATUS_INVALID_REQUEST);
	zassert_ok(fs_stat(KFSW_FTP_STORAGE_ROOT "/remove-invalid", &entry));

	given_request(KFSW_FTP_OP_REMOVE_REQUEST, "/remove-invalid");
	link_fake.request.flags = KFSW_FTP_FLAG_RESUME;
	serve();
	assert_remove_response(KFSW_FTP_STATUS_INVALID_REQUEST);
	zassert_ok(fs_stat(KFSW_FTP_STORAGE_ROOT "/remove-invalid", &entry));
}

ZTEST(kfsw_ftp_server, test_a_file_is_reported_with_its_size)
{
	write_file(KFSW_FTP_STORAGE_ROOT "/sized.bin", "abcdefghij");

	given_request(KFSW_FTP_OP_STAT_REQUEST, "/sized.bin");
	serve();

	zassert_equal(link_fake.response[0].status, KFSW_FTP_STATUS_OK, "the file was not found");
	zassert_equal(link_fake.response[0].total_size, 10U, "the size reported is not the size");
}

/* A listing ends with an explicit end marker. */
ZTEST(kfsw_ftp_server, test_a_listing_says_where_it_ends)
{
	bool saw_end = false;

	write_file(KFSW_FTP_STORAGE_ROOT "/listed.bin", "x");

	given_request(KFSW_FTP_OP_LIST_REQUEST, "/");
	serve();

	zassert_true(link_fake.sends >= 1U, "a listing produced nothing at all");
	for (unsigned int i = 0U; (i < link_fake.sends) && (i < MAX_RESPONSES); i++) {
		if (link_fake.response[i].opcode == KFSW_FTP_OP_LIST_END) {
			saw_end = true;
		}
	}
	zassert_true(saw_end, "a listing never said it had ended");
}

ZTEST(kfsw_ftp_server, test_listing_something_that_is_not_there_says_so)
{
	given_request(KFSW_FTP_OP_LIST_REQUEST, "/nowhere");
	serve();

	zassert_true(link_fake.sends >= 1U, "listing a missing directory produced no answer");
	zassert_not_equal(link_fake.response[0].status, KFSW_FTP_STATUS_OK,
			  "a directory that does not exist was listed");
}

/* GET_INFO must precede the file data. */
ZTEST(kfsw_ftp_server, test_a_download_announces_the_file_first)
{
	write_file(KFSW_FTP_STORAGE_ROOT "/download.bin", "hello ftp");

	given_request(KFSW_FTP_OP_GET_REQUEST, "/download.bin");
	serve();

	zassert_true(link_fake.sends >= 1U, "a download produced nothing");
	zassert_equal(link_fake.response[0].opcode, KFSW_FTP_OP_GET_INFO,
		      "a download did not announce the file before sending it");
	zassert_equal(link_fake.response[0].total_size, 9U,
		      "the download announced the wrong size");
}

ZTEST(kfsw_ftp_server, test_downloading_what_is_not_there_says_so)
{
	given_request(KFSW_FTP_OP_GET_REQUEST, "/missing.bin");
	serve();

	zassert_true(link_fake.sends >= 1U, "a download of a missing file produced no answer");
	zassert_equal(link_fake.response[0].status, KFSW_FTP_STATUS_NOT_FOUND,
		      "downloading a missing file was not reported missing");
}

/* The frame is released once, however the request ends. */
ZTEST(kfsw_ftp_server, test_a_served_request_is_given_back_once)
{
	write_file(KFSW_FTP_STORAGE_ROOT "/released.bin", "z");

	given_request(KFSW_FTP_OP_STAT_REQUEST, "/released.bin");
	serve();

	zassert_equal(link_fake.releases, 1U, "the request frame was released %u times",
		      link_fake.releases);
}

ZTEST(kfsw_ftp_server, test_a_refused_request_is_given_back_too)
{
	given_request(KFSW_FTP_OP_MKDIR_REQUEST, "/hk/nope");
	serve();

	zassert_equal(link_fake.releases, 1U,
		      "a request refused before it was served leaked its frame");
}

static void given_range(uint32_t offset, uint32_t length, uint32_t gap)
{
	given_request(KFSW_FTP_OP_GET_EXT_REQUEST, "/range.bin");
	link_fake.request.flags = KFSW_FTP_FLAG_RANGE;
	sys_put_be32(gap, link_fake.data);
	sys_put_be32(offset, link_fake.data + 4);
	sys_put_be32(length, link_fake.data + 8);
	link_fake.request.data = link_fake.data;
	link_fake.request.data_size = KFSW_FTP_OPTIONS_SIZE;
}

ZTEST(kfsw_ftp_server, test_range_is_exact_and_crc_covers_selected_bytes)
{
	static char content[501];
	memset(content, 'x', sizeof(content) - 1);
	content[10] = 'a';
	content[209] = 'b';
	write_file(KFSW_FTP_STORAGE_ROOT "/range.bin", content);
	given_range(10, 200, 1);
	serve();
	zassert_equal(link_fake.sends, 4);
	zassert_equal(link_fake.response[0].total_size, 200);
	zassert_equal(link_fake.response[0].crc32, crc32_ieee((uint8_t *)content + 10, 200));
	zassert_equal(link_fake.response[1].offset, 0);
	zassert_equal(link_fake.response[1].data_size, 192);
	zassert_mem_equal(link_fake.response[1].data, content + 10, 192);
	zassert_equal(link_fake.response[2].offset, 192);
	zassert_equal(link_fake.response[2].data_size, 8);
	zassert_mem_equal(link_fake.response[2].data, content + 202, 8);
	zassert_equal(link_fake.response[3].status, KFSW_FTP_STATUS_OK);
	struct kfsw_ftp_status status;
	zassert_ok(kfsw_ftp_status_local(true, &status));
	zassert_false(status.active);
	zassert_equal(status.bytes_done, 200);
	zassert_equal(status.bytes_total, 200);
	zassert_equal(status.last_error, 0);
}

ZTEST(kfsw_ftp_server, test_range_eof_empty_and_invalid_bounds)
{
	write_file(KFSW_FTP_STORAGE_ROOT "/range.bin", "0123456789");
	given_range(10, 0, 0);
	serve();
	zassert_equal(link_fake.sends, 2);
	zassert_equal(link_fake.response[0].crc32, 0);
	zassert_equal(link_fake.response[1].status, KFSW_FTP_STATUS_OK);
	const uint32_t offsets[] = {11, 9, UINT32_MAX, 0};
	const uint32_t lengths[] = {0, 2, 2, CONFIG_KFSW_FTP_MAX_RANGE_BYTES + 1U};
	for (size_t i = 0; i < ARRAY_SIZE(offsets); i++) {
		given_range(offsets[i], lengths[i], 0);
		serve();
		zassert_equal(link_fake.sends, 1);
		zassert_not_equal(link_fake.response[0].status, KFSW_FTP_STATUS_OK);
	}
}

ZTEST(kfsw_ftp_server, test_extended_options_are_strict_and_readonly_stays_protected)
{
	given_range(0, 1, CONFIG_KFSW_FTP_MAX_GAP_MS + 1U);
	serve();
	zassert_equal(link_fake.response[0].status, KFSW_FTP_STATUS_INVALID_REQUEST);
	given_range(0, 1, 0);
	link_fake.request.data_size--;
	serve();
	zassert_equal(link_fake.response[0].status, KFSW_FTP_STATUS_INVALID_REQUEST);
	given_range(0, 1, 0);
	link_fake.request.flags |= KFSW_FTP_FLAG_RESUME;
	serve();
	zassert_equal(link_fake.response[0].status, KFSW_FTP_STATUS_INVALID_REQUEST);
	given_request(KFSW_FTP_OP_PUT_EXT_REQUEST, "/hk/refuse");
	link_fake.request.data = link_fake.data;
	link_fake.request.data_size = KFSW_FTP_OPTIONS_SIZE;
	serve();
	zassert_equal(link_fake.response[0].status, KFSW_FTP_STATUS_READ_ONLY);
	struct kfsw_ftp_status status;
	zassert_ok(kfsw_ftp_status_local(true, &status));
	zassert_false(status.active);
	zassert_equal(status.last_error, -EROFS);
}

ZTEST(kfsw_ftp_server, test_status_reads_both_sides_without_disturbing_transfer)
{
	for (int side = 0; side < 2; side++) {
		kfsw_ftp_status_begin(side, 0xabcdef);
		kfsw_ftp_status_progress(side, 2, 10);
		k_sleep(K_MSEC(10));
		kfsw_ftp_status_progress(side, 5, 10);
		given_request(KFSW_FTP_OP_STATUS_REQUEST, NULL);
		link_fake.request.flags = side;
		serve();
		zassert_equal(link_fake.response[0].opcode, KFSW_FTP_OP_STATUS_RESPONSE);
		zassert_equal(link_fake.response[0].flags, 1);
		zassert_equal(link_fake.response[0].offset, 5);
		zassert_equal(link_fake.response[0].total_size, 10);
		zassert_true(link_fake.response[0].crc32 > 0);
		zassert_equal(sys_get_be32(link_fake.response[0].data), 0xabcdef);
		kfsw_ftp_status_end(side, -EIO);
		given_request(KFSW_FTP_OP_STATUS_REQUEST, NULL);
		link_fake.request.flags = side;
		serve();
		zassert_equal(link_fake.response[0].flags, 0);
		zassert_equal((int32_t)sys_get_be32(link_fake.response[0].data + 4), -EIO);
	}
	given_request(KFSW_FTP_OP_STATUS_REQUEST, "/invalid");
	serve();
	zassert_equal(link_fake.response[0].status, KFSW_FTP_STATUS_INVALID_REQUEST);
}

ZTEST(kfsw_ftp_server, test_busy_acceptor_answers_status_while_worker_is_active)
{
	struct kfsw_ftp_link link = {0};
	struct kfsw_ftp_status status;
	kfsw_ftp_status_begin(true, 54321);
	kfsw_ftp_status_progress(true, 20, 100);
	given_request(KFSW_FTP_OP_STATUS_REQUEST, NULL);
	link_fake.request.flags = 1;
	kfsw_ftp_serve_busy_connection(&link);
	zassert_equal(link_fake.response[0].opcode, KFSW_FTP_OP_STATUS_RESPONSE);
	zassert_equal(link_fake.response[0].flags, 1);
	zassert_equal(link_fake.response[0].offset, 20);
	given_request(KFSW_FTP_OP_GET_EXT_REQUEST, "/range.bin");
	kfsw_ftp_serve_busy_connection(&link);
	zassert_equal(link_fake.response[0].status, KFSW_FTP_STATUS_BUSY);
	zassert_ok(kfsw_ftp_status_local(true, &status));
	zassert_true(status.active);
	zassert_equal(status.request_id, 54321);
	kfsw_ftp_status_end(true, 0);
}

#if CONFIG_KFSW_FTP_PROTECTED_READ
ZTEST(kfsw_ftp_server, test_sensitive_paths_require_node_grant)
{
	const char *paths[] = {
		"/kfsw/boot/firmware_1.bin",     "/kfsw/boot/firmware_2.bin",
		"/kfsw/ftp/procedures/test.txt", "/kfsw/ftp/procedures/test.txt.part",
		"/kfsw/ftp/limits/limits.txt",   "/kfsw/ftp/limits/limits.txt.tmp",
		"/kfsw/ftp/limits/alternate.txt"};
	for (size_t i = 0; i < ARRAY_SIZE(paths); i++) {
		zassert_false(kfsw_ftp_read_allowed(42U, paths[i]));
	}
	kfsw_ftp_unlock(42U);
	for (size_t i = 0; i < ARRAY_SIZE(paths); i++) {
		zassert_true(kfsw_ftp_read_allowed(42U, paths[i]));
		zassert_false(kfsw_ftp_read_allowed(43U, paths[i]));
	}
	zassert_true(kfsw_ftp_read_allowed(43U, "/kfsw/ftp/limits-other/open.txt"));
	zassert_true(kfsw_ftp_read_allowed(43U, "/kfsw/ftp/open.txt"));
	zassert_true(kfsw_ftp_read_allowed(43U, "/kfsw/ftp/procedures-other/test.txt"));
	time_offset = 300001U;
	zassert_false(kfsw_ftp_read_allowed(42U, paths[0]));
	time_offset = 0U;
	kfsw_ftp_unlock(43U);
	zassert_false(kfsw_ftp_read_allowed(42U, paths[0]));
}
#endif

#if CONFIG_KFSW_FTP_PROTECTED_READ
ZTEST(kfsw_ftp_server, test_sensitive_get_and_stat_refused_before_file_access)
{
	const uint8_t operations[] = {KFSW_FTP_OP_GET_REQUEST, KFSW_FTP_OP_STAT_REQUEST};
	for (size_t i = 0; i < ARRAY_SIZE(operations); i++) {
		given_request(operations[i], "/procedures/missing");
		serve();
		zassert_equal(link_fake.response[0].status, kfsw_ftp_errno_to_wire_status(-EACCES));
		zassert_equal(link_fake.response[0].crc32, 0U);
	}
}
#endif

#if CONFIG_KFSW_FTP_PROTECTED_READ
#include "commands/command_definitions.h"
ZTEST(kfsw_ftp_server, test_registered_unlock_gates_full_resume_range_and_stat)
{
	const struct kfsw_command_definition_set *sets[] = {&kfsw_app_command_definitions};
	zassert_ok(kfsw_command_init(sets, ARRAY_SIZE(sets)));
	int rc = fs_mkdir(KFSW_FTP_STORAGE_ROOT "/procedures");
	zassert_true(rc == 0 || rc == -EEXIST);
	write_file(KFSW_FTP_STORAGE_ROOT "/procedures/protected", "sensitive-data");
	const struct kfsw_command_source source = {.node = 42U, .via_csp = true};
	struct kfsw_command_arg pin = {.type = KFSW_COMMAND_TYPE_TEXT,
				       .value.text = CONFIG_KFSW_NODE_PIN};
	struct kfsw_command_result result;
	for (int mode = 0; mode < 4; mode++) {
		for (int granted = 0; granted < 3; granted++) {
			/* A replacement grant revokes the preceding loop's grant. */
			kfsw_ftp_unlock(99U);
			if (granted != 0) {
				zassert_ok(kfsw_command_invoke_id(KFSW_COMMAND_ID_FTP_UNLOCK, &pin,
								  1U, &source, &result));
			}
			given_request(mode == 3   ? KFSW_FTP_OP_STAT_REQUEST
				      : mode == 2 ? KFSW_FTP_OP_GET_EXT_REQUEST
						  : KFSW_FTP_OP_GET_REQUEST,
				      "/procedures/protected");
			source_node = granted == 2 ? 43U : 42U;
			if (mode == 1) {
				link_fake.request.flags = KFSW_FTP_FLAG_RESUME;
			}
			if (mode == 2) {
				link_fake.request.flags = KFSW_FTP_FLAG_RANGE;
				memset(link_fake.data, 0, KFSW_FTP_OPTIONS_SIZE);
				sys_put_be32(4U, link_fake.data + 8U);
				link_fake.request.data = link_fake.data;
				link_fake.request.data_size = KFSW_FTP_OPTIONS_SIZE;
			}
			serve();
			zassert_equal(link_fake.response[0].status,
				      granted == 1 ? KFSW_FTP_STATUS_OK
						   : kfsw_ftp_errno_to_wire_status(-EACCES));
			if (granted != 1) {
				zassert_equal(link_fake.sends, 1U);
				zassert_equal(link_fake.response[0].crc32, 0U);
			}
		}
	}
}
#endif
