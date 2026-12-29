#include <errno.h>
#include <string.h>
#include <zephyr/fs/fs.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/ztest.h>
#include <kfsw/platform/storage.h>
#include "journal_store.h"

static struct kfsw_journal_store store;
static bool fail_header;
ssize_t __real_fs_write(struct fs_file_t *file, const void *data, size_t size);
ssize_t __wrap_fs_write(struct fs_file_t *file, const void *data, size_t size)
{
	return fail_header ? -ENOSPC : __real_fs_write(file, data, size);
}

static void *setup(void)
{
	const struct flash_area *area;

	zassert_ok(
		flash_area_open(DT_FIXED_PARTITION_ID(DT_CHOSEN(kfsw_storage_partition)), &area));
	zassert_ok(flash_area_flatten(area, 0, area->fa_size));
	flash_area_close(area);
	zassert_ok(kfsw_storage_init());
	zassert_ok(kfsw_storage_mount());
	return NULL;
}

static void before(void *unused)
{
	ARG_UNUSED(unused);
	(void)fs_unlink(KFSW_JOURNAL_PATH);
	zassert_ok(kfsw_journal_store_open(&store));
}

static struct kfsw_journal_record append(uint16_t id, uint64_t boot)
{
	struct kfsw_journal_record record = {.boot = boot,
					     .utc_valid = true,
					     .utc_seconds = 1900000000,
					     .event = {.source = KFSW_EVENT_SOURCE_APP,
						       .id = id,
						       .severity = KFSW_EVENT_ERROR,
						       .monotonic_us = 123456,
						       .payload_size = 2,
						       .payload = {0xaa, 0xbb}}};

	zassert_ok(kfsw_journal_store_append(&store, &record));
	return record;
}

ZTEST(journal_store, test_restart_retains_boot_payload_and_times)
{
	struct kfsw_journal_store reopened;
	struct kfsw_journal_record record;

	(void)append(123, 1);
	zassert_ok(kfsw_journal_store_open(&reopened));
	zassert_equal(reopened.held, 1);
	zassert_equal(reopened.highest_boot, 1);
	zassert_ok(kfsw_journal_store_get(&reopened, 0, &record));
	zassert_equal(record.event.id, 123);
	zassert_equal(record.event.monotonic_us, 123456);
	zassert_equal(record.utc_seconds, 1900000000);
	zassert_true(record.utc_valid);
	zassert_mem_equal(record.event.payload, "\xaa\xbb", 2);
	store = reopened;
	(void)append(124, reopened.highest_boot + 1);
	zassert_ok(kfsw_journal_store_get(&store, 0, &record));
	zassert_equal(record.boot, 2);
	zassert_equal(record.sequence, 2);
}

ZTEST(journal_store, test_newer_sources_survive_reopen)
{
	static const enum kfsw_event_source sources[] = {
		KFSW_EVENT_SOURCE_TABLE, KFSW_EVENT_SOURCE_SCRUB, KFSW_EVENT_SOURCE_LIMITS,
		KFSW_EVENT_SOURCE_FWU, KFSW_EVENT_SOURCE_HEALTH};
	struct kfsw_journal_record record = {
		.boot = 1U,
		.event = {.severity = KFSW_EVENT_ERROR,
			  .payload_size = 2U,
			  .payload = {0xaa, 0xbb}},
	};

	for (size_t i = 0U; i < ARRAY_SIZE(sources); i++) {
		record.sequence = 0U;
		record.event.source = (uint16_t)sources[i];
		record.event.id = (uint16_t)i;
		zassert_ok(kfsw_journal_store_append(&store, &record));
	}
	zassert_ok(kfsw_journal_store_open(&store));
	zassert_equal(store.held, ARRAY_SIZE(sources));
	zassert_equal(store.corrupt, 0U);
	for (size_t i = 0U; i < ARRAY_SIZE(sources); i++) {
		zassert_ok(kfsw_journal_store_get(&store, (uint16_t)(ARRAY_SIZE(sources) - i - 1U),
						  &record));
		zassert_equal(record.event.source, sources[i]);
		zassert_equal(record.event.id, i);
		zassert_equal(record.event.payload_size, 2U);
		zassert_mem_equal(record.event.payload, "\xaa\xbb", 2U);
	}
}

ZTEST(journal_store, test_next_record_by_sequence)
{
	struct kfsw_journal_record record;
	uint64_t sequence = 0U;

	zassert_equal(kfsw_journal_store_get_after(&store, 0U, &record), -ENOENT);
	for (unsigned int i = 0; i < 11; i++) {
		(void)append(i, 1);
	}
	/* Eight are held, so the first three are gone. */
	for (unsigned int i = 3; i < 11; i++) {
		zassert_ok(kfsw_journal_store_get_after(&store, sequence, &record));
		zassert_equal(record.event.id, i);
		sequence = record.sequence;
	}
	zassert_equal(kfsw_journal_store_get_after(&store, sequence, &record), -ENOENT);
	zassert_equal(kfsw_journal_store_get_after(&store, UINT64_MAX, &record), -ENOENT);
	store.ready = false;
	zassert_equal(kfsw_journal_store_get_after(&store, 0U, &record), -ENODEV);
}

ZTEST(journal_store, test_unknown_sources_are_corrupt_even_with_a_valid_crc)
{
	static const uint16_t invalid_sources[] = {0U, KFSW_EVENT_SOURCE_LAST + 1U, 200U};
	struct kfsw_journal_record record = {
		.boot = 1U,
		.event = {.severity = KFSW_EVENT_ERROR},
	};

	for (size_t i = 0U; i < ARRAY_SIZE(invalid_sources); i++) {
		record.sequence = 0U;
		record.event.source = invalid_sources[i];
		zassert_ok(kfsw_journal_store_append(&store, &record));
	}
	zassert_ok(kfsw_journal_store_open(&store));
	zassert_equal(store.held, 0U);
	zassert_equal(store.corrupt, ARRAY_SIZE(invalid_sources));
}

ZTEST(journal_store, test_rotation_stays_bounded_and_newest_first)
{
	struct fs_dirent info;
	struct kfsw_journal_record record;

	for (unsigned int i = 0; i < 20; i++) {
		(void)append(i, 1);
	}
	zassert_ok(fs_stat(KFSW_JOURNAL_PATH, &info));
	zassert_equal(info.size, KFSW_JOURNAL_HEADER_SIZE + 8 * KFSW_JOURNAL_RECORD_SIZE);
	zassert_ok(kfsw_journal_store_open(&store));
	zassert_equal(store.held, 8);
	for (unsigned int i = 0; i < 8; i++) {
		zassert_ok(kfsw_journal_store_get(&store, i, &record));
		zassert_equal(record.event.id, 19 - i);
	}
	zassert_equal(kfsw_journal_store_get(&store, 8, &record), -ENOENT);
}

ZTEST(journal_store, test_truncated_tail_keeps_complete_records)
{
	struct fs_file_t file;
	struct kfsw_journal_record record;

	for (unsigned int i = 0; i < 3; i++) {
		(void)append(i, 1);
	}
	fs_file_t_init(&file);
	zassert_ok(fs_open(&file, KFSW_JOURNAL_PATH, FS_O_WRITE));
	zassert_ok(
		fs_truncate(&file, KFSW_JOURNAL_HEADER_SIZE + 2 * KFSW_JOURNAL_RECORD_SIZE + 10));
	zassert_ok(fs_close(&file));
	zassert_ok(kfsw_journal_store_open(&store));
	zassert_equal(store.held, 2);
	zassert_equal(store.corrupt, 1);
	zassert_ok(kfsw_journal_store_get(&store, 0, &record));
	zassert_equal(record.event.id, 1);
	(void)append(4, 2);
	zassert_ok(kfsw_journal_store_open(&store));
	zassert_equal(store.held, 3);
	zassert_equal(store.corrupt, 0);
}

static void corrupt(off_t offset)
{
	struct fs_file_t file;
	uint8_t byte = 0xff;

	fs_file_t_init(&file);
	zassert_ok(fs_open(&file, KFSW_JOURNAL_PATH, FS_O_WRITE));
	zassert_ok(fs_seek(&file, offset, FS_SEEK_SET));
	zassert_equal(fs_write(&file, &byte, 1), 1);
	zassert_ok(fs_close(&file));
}

ZTEST(journal_store, test_bad_crc_skips_only_damaged_slot)
{
	struct kfsw_journal_record record;

	for (unsigned int i = 0; i < 3; i++) {
		(void)append(i, 1);
	}
	corrupt(KFSW_JOURNAL_HEADER_SIZE + KFSW_JOURNAL_RECORD_SIZE + 32);
	zassert_ok(kfsw_journal_store_open(&store));
	zassert_equal(store.held, 2);
	zassert_equal(store.corrupt, 1);
	zassert_ok(kfsw_journal_store_get(&store, 0, &record));
	zassert_equal(record.event.id, 2);
	zassert_ok(kfsw_journal_store_get(&store, 1, &record));
	zassert_equal(record.event.id, 0);
}

ZTEST(journal_store, test_bad_header_is_kept_not_reformatted)
{
	struct fs_dirent before;
	struct fs_dirent after;

	(void)append(1, 1);
	zassert_ok(fs_stat(KFSW_JOURNAL_PATH, &before));
	corrupt(0);
	zassert_equal(kfsw_journal_store_open(&store), -EBADMSG);
	zassert_false(store.ready);
	zassert_ok(fs_stat(KFSW_JOURNAL_PATH, &after));
	zassert_equal(before.size, after.size);
}

/* LittleFS keeps a new file as soon as it is opened, so a power cut before the
 * header is written leaves it empty. It holds nothing to keep.
 */
ZTEST(journal_store, test_a_cut_while_creating_does_not_disable_the_journal)
{
	struct fs_file_t file;

	zassert_ok(fs_unlink(KFSW_JOURNAL_PATH));
	fs_file_t_init(&file);
	zassert_ok(fs_open(&file, KFSW_JOURNAL_PATH, FS_O_CREATE | FS_O_WRITE));
	zassert_ok(fs_close(&file));

	zassert_ok(kfsw_journal_store_open(&store));
	(void)append(7, 1);
	zassert_ok(kfsw_journal_store_open(&store));
	zassert_equal(store.held, 1);
}

ZTEST(journal_store, test_retry_same_slot_does_not_duplicate_record)
{
	struct kfsw_journal_record pending = append(55, 1);

	zassert_ok(kfsw_journal_store_open(&store));
	zassert_ok(kfsw_journal_store_append(&store, &pending));
	zassert_equal(store.held, 1);
	zassert_equal(store.next_sequence, 2);
	for (unsigned int i = 0; i < 8; i++) {
		(void)append(i, 1);
	}
	zassert_equal(kfsw_journal_store_append(&store, &pending), -ESTALE);
}

ZTEST(journal_store, test_initial_full_storage_can_recover_without_bad_header)
{
	struct fs_dirent info;

	zassert_ok(fs_unlink(KFSW_JOURNAL_PATH));
	fail_header = true;
	zassert_equal(kfsw_journal_store_open(&store), -ENOSPC);
	fail_header = false;
	zassert_equal(fs_stat(KFSW_JOURNAL_PATH, &info), -ENOENT);
	zassert_ok(kfsw_journal_store_open(&store));
	zassert_equal(store.held, 0);
}

ZTEST(journal_store, test_protected_rotation_and_reopen)
{
	struct kfsw_journal_record evidence = {.boot = 1,
					       .event = {.source = KFSW_EVENT_SOURCE_BOOT,
							 .id = 1,
							 .severity = KFSW_EVENT_INFO,
							 .payload_size = 5,
							 .payload = {1, 2, 3, 4, 5}}};
	struct kfsw_journal_record record;
	zassert_ok(kfsw_journal_store_append(&store, &evidence));
	evidence.sequence = 0;
	evidence.event.id = 2;
	zassert_ok(kfsw_journal_store_append(&store, &evidence));
	for (unsigned int i = 0; i < 40; i++) {
		(void)append(i, 2);
		evidence.sequence = 0;
		evidence.event.source = KFSW_EVENT_SOURCE_SCRUB;
		evidence.event.id = 1;
		zassert_ok(kfsw_journal_store_append(&store, &evidence));
	}
	zassert_equal(store.overwritten, 40U - CONFIG_KFSW_JOURNAL_CAPACITY);
	zassert_equal(store.protected_overwritten, 40U - CONFIG_KFSW_JOURNAL_EVIDENCE_DEPTH);
	zassert_ok(kfsw_journal_store_open(&store));
	zassert_equal(store.held, KFSW_JOURNAL_TOTAL_CAPACITY);
	zassert_equal(store.corrupt, 0);
	zassert_ok(kfsw_journal_store_get(&store, store.held - 1U, &record));
	zassert_equal(record.event.source, KFSW_EVENT_SOURCE_BOOT);
	zassert_equal(record.event.id, 1);
	zassert_mem_equal(record.event.payload, "\x01\x02\x03\x04\x05", 5);
	zassert_ok(kfsw_journal_store_get(&store, store.held - 2U, &record));
	zassert_equal(record.event.id, 2);
}

ZTEST(journal_store, test_legacy_journal_surplus_boot_records_yield_only_old_evidence)
{
	struct fs_file_t file;
	uint8_t bytes[KFSW_JOURNAL_RECORD_SIZE];
	uint8_t header[KFSW_JOURNAL_HEADER_SIZE];
	struct kfsw_journal_record record;
	for (uint16_t i = 0; i < CONFIG_KFSW_JOURNAL_CAPACITY; i++) {
		(void)append(i, 1);
	}
	fs_file_t_init(&file);
	zassert_ok(fs_open(&file, KFSW_JOURNAL_PATH, FS_O_READ | FS_O_WRITE));
	zassert_equal(fs_read(&file, header, sizeof(header)), sizeof(header));
	header[4] = 1U;
	sys_put_be32(CONFIG_KFSW_JOURNAL_CAPACITY, header + 8);
	sys_put_be32(crc32_ieee(header, 12), header + 12);
	zassert_ok(fs_seek(&file, 0, FS_SEEK_SET));
	zassert_equal(fs_write(&file, header, sizeof(header)), sizeof(header));
	for (size_t i = 0; i < CONFIG_KFSW_JOURNAL_CAPACITY; i++) {
		off_t offset = KFSW_JOURNAL_HEADER_SIZE + i * sizeof(bytes);
		zassert_ok(fs_seek(&file, offset, FS_SEEK_SET));
		zassert_equal(fs_read(&file, bytes, sizeof(bytes)), sizeof(bytes));
		sys_put_be16(KFSW_EVENT_SOURCE_BOOT, bytes + 44);
		sys_put_be16(1U, bytes + 46);
		sys_put_be32(crc32_ieee(bytes, 68), bytes + 68);
		zassert_ok(fs_seek(&file, offset, FS_SEEK_SET));
		zassert_equal(fs_write(&file, bytes, sizeof(bytes)), sizeof(bytes));
	}
	zassert_ok(fs_sync(&file));
	zassert_ok(fs_close(&file));
	zassert_ok(kfsw_journal_store_open(&store));
	zassert_equal(store.corrupt, 0);
	for (unsigned int i = 0; i < 40; i++) {
		(void)append(i, 2);
	}
	record = (struct kfsw_journal_record){.boot = 2,
					      .event = {.source = KFSW_EVENT_SOURCE_BOOT,
							.id = 2,
							.severity = KFSW_EVENT_WARNING}};
	zassert_ok(kfsw_journal_store_append(&store, &record));
	for (unsigned int i = 0; i < CONFIG_KFSW_JOURNAL_EVIDENCE_DEPTH; i++) {
		record.sequence = 0;
		record.event.source = KFSW_EVENT_SOURCE_SCRUB;
		record.event.id = 1;
		zassert_ok(kfsw_journal_store_append(&store, &record));
	}
	zassert_ok(kfsw_journal_store_open(&store));
	zassert_equal(store.corrupt, 0);
	zassert_equal(store.held, KFSW_JOURNAL_TOTAL_CAPACITY);
	zassert_ok(kfsw_journal_store_get(&store, store.held - 1U, &record));
	zassert_equal(record.event.source, KFSW_EVENT_SOURCE_BOOT);
	zassert_equal(record.event.id, 1);
	zassert_equal(record.sequence, CONFIG_KFSW_JOURNAL_CAPACITY);
}

ZTEST_SUITE(journal_store, NULL, setup, before, NULL, NULL);
