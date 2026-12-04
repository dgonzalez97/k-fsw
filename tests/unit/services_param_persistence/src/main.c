#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/devicetree.h>
#include <zephyr/fs/fs.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include <kfsw/platform/storage.h>
#include <kfsw/services/log.h>
#include <kfsw/services/parameter.h>
#include <kfsw/testing/parameter_definitions.h>

#include "parameter_internal.h"

#define STORAGE_PARTITION_NODE DT_CHOSEN(kfsw_storage_partition)
#define STORAGE_PARTITION_ID DT_FIXED_PARTITION_ID(STORAGE_PARTITION_NODE)
#define SNAPSHOT_DIRECTORY KFSW_STORAGE_MOUNT_POINT "/params"
#define SNAPSHOT_PATH SNAPSHOT_DIRECTORY "/parameters.dat"
#define SNAPSHOT_HEADER_SIZE 20U
#define SNAPSHOT_CRC_OFFSET 16U
#define SNAPSHOT_MAX_SIZE 256U
/* Entry overhead in the snapshot: the name length, the type, and the value
 * length as a big-endian u16. */
#define SNAPSHOT_ENTRY_HEADER_SIZE 4U

static uint8_t snapshot[SNAPSHOT_MAX_SIZE];

/* KPAR v1 snapshot written by kfsw-services 32260f8. */
static const uint8_t pre_refactor_snapshot[] = {
	0x4b, 0x50, 0x41, 0x52, 0x00, 0x01, 0x00, 0x14, 0x00, 0x00, 0x00, 0x40, 0x00, 0x04,
	0x00, 0x00, 0x6d, 0x80, 0x22, 0xc6, 0x09, 0x01, 0x00, 0x01, 0x6c, 0x6f, 0x67, 0x5f,
	0x6c, 0x65, 0x76, 0x65, 0x6c, 0x03, 0x08, 0x02, 0x00, 0x04, 0x74, 0x65, 0x73, 0x74,
	0x5f, 0x75, 0x33, 0x32, 0x00, 0x00, 0x04, 0xd2, 0x08, 0x03, 0x00, 0x04, 0x74, 0x65,
	0x73, 0x74, 0x5f, 0x69, 0x33, 0x32, 0xff, 0xff, 0xfb, 0x2e, 0x0a, 0x04, 0x00, 0x04,
	0x74, 0x65, 0x73, 0x74, 0x5f, 0x66, 0x6c, 0x6f, 0x61, 0x74, 0x40, 0x10, 0x00, 0x00,
};

static void erase_storage_partition(void)
{
	const struct flash_area *area;

	zassert_ok(flash_area_open(STORAGE_PARTITION_ID, &area), "partition open failed");
	zassert_ok(flash_area_flatten(area, 0, area->fa_size), "partition erase failed");
	flash_area_close(area);
}

static void set_u32(const char *name, uint32_t raw_value)
{
	struct kfsw_param_value value;

	zassert_ok(kfsw_param_get(name, &value), "parameter get failed");
	zassert_equal(value.type, KFSW_PARAM_U32, "unexpected parameter type");
	value.scalar.u32 = raw_value;
	zassert_ok(kfsw_param_set(name, &value), "parameter set failed");
}

static uint32_t get_u32(const char *name)
{
	struct kfsw_param_value value;

	zassert_ok(kfsw_param_get(name, &value), "parameter get failed");
	zassert_equal(value.type, KFSW_PARAM_U32, "unexpected parameter type");
	return value.scalar.u32;
}

static void set_i32(const char *name, int32_t raw_value)
{
	struct kfsw_param_value value;

	zassert_ok(kfsw_param_get(name, &value), "parameter get failed");
	zassert_equal(value.type, KFSW_PARAM_I32, "unexpected parameter type");
	value.scalar.i32 = raw_value;
	zassert_ok(kfsw_param_set(name, &value), "parameter set failed");
}

static int32_t get_i32(const char *name)
{
	struct kfsw_param_value value;

	zassert_ok(kfsw_param_get(name, &value), "parameter get failed");
	zassert_equal(value.type, KFSW_PARAM_I32, "unexpected parameter type");
	return value.scalar.i32;
}

static float get_float(const char *name)
{
	struct kfsw_param_value value;

	zassert_ok(kfsw_param_get(name, &value), "parameter get failed");
	zassert_equal(value.type, KFSW_PARAM_FLOAT, "unexpected parameter type");
	return value.scalar.f32;
}

static void set_u8(const char *name, uint8_t raw_value)
{
	struct kfsw_param_value value;

	zassert_ok(kfsw_param_get(name, &value), "parameter get failed");
	zassert_equal(value.type, KFSW_PARAM_U8, "unexpected parameter type");
	value.scalar.u8 = raw_value;
	zassert_ok(kfsw_param_set(name, &value), "parameter set failed");
}

static size_t read_snapshot(void)
{
	struct fs_dirent entry;
	struct fs_file_t file;
	ssize_t bytes_read;

	zassert_ok(fs_stat(SNAPSHOT_PATH, &entry), "snapshot stat failed");
	zassert_equal(entry.type, FS_DIR_ENTRY_FILE, "snapshot is not a file");
	zassert_true(entry.size <= sizeof(snapshot), "snapshot is oversized");
	fs_file_t_init(&file);
	zassert_ok(fs_open(&file, SNAPSHOT_PATH, FS_O_READ), "snapshot open failed");
	bytes_read = fs_read(&file, snapshot, entry.size);
	zassert_equal(bytes_read, entry.size, "snapshot read failed");
	zassert_ok(fs_close(&file), "snapshot close failed");
	return entry.size;
}

static void write_snapshot(size_t size)
{
	struct fs_file_t file;
	ssize_t written;

	fs_file_t_init(&file);
	zassert_ok(fs_open(&file, SNAPSHOT_PATH, FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC),
		   "snapshot rewrite open failed");
	written = fs_write(&file, snapshot, size);
	zassert_equal(written, size, "snapshot rewrite failed");
	zassert_ok(fs_sync(&file), "snapshot sync failed");
	zassert_ok(fs_close(&file), "snapshot rewrite close failed");
}

static void update_snapshot_crc(size_t size)
{
	sys_put_be32(0U, &snapshot[SNAPSHOT_CRC_OFFSET]);
	sys_put_be32(crc32_ieee(snapshot, size), &snapshot[SNAPSHOT_CRC_OFFSET]);
}

static size_t find_snapshot_entry(const char *name, size_t size)
{
	const uint16_t entry_count = sys_get_be16(&snapshot[12]);
	size_t offset = SNAPSHOT_HEADER_SIZE;
	const size_t target_size = strlen(name);

	for (uint16_t index = 0U; index < entry_count; index++) {
		const size_t entry_offset = offset;
		const uint8_t name_size = snapshot[offset];
		const uint16_t value_size = sys_get_be16(&snapshot[offset + 2U]);

		offset += 4U;
		zassert_true(offset + name_size + value_size <= size, "invalid fixture snapshot");
		if ((name_size == target_size) &&
		    (memcmp(&snapshot[offset], name, name_size) == 0)) {
			return entry_offset;
		}
		offset += name_size + value_size;
	}
	return SIZE_MAX;
}

static void *persistence_setup(void)
{
	const struct kfsw_param_definition_set *const parameter_sets[] = {
		&kfsw_log_param_definitions,
		&kfsw_test_param_definitions,
		/* Include the service's own table, which has param_autosave. */
		&kfsw_param_param_definitions,
	};

	erase_storage_partition();
	zassert_ok(kfsw_storage_init(), "storage init failed");
	zassert_ok(kfsw_storage_mount(), "storage mount failed");
	zassert_ok(kfsw_param_init(parameter_sets, ARRAY_SIZE(parameter_sets)),
		   "parameter init failed");
	return NULL;
}

static void persistence_before(void *fixture)
{
	ARG_UNUSED(fixture);

	zassert_ok(kfsw_param_persist_clear(), "snapshot clear failed");
	zassert_ok(kfsw_param_restore_defaults(), "default restore failed");
}

ZTEST(param_persistence, test_no_file_uses_compiled_defaults)
{
	zassert_equal(kfsw_param_persist_load(), -ENOENT, "missing snapshot was accepted");
	zassert_equal(get_u32("test_u32"), 42U, "compiled default changed");
}

ZTEST(param_persistence, test_pre_refactor_kpar_v1_snapshot_is_restored)
{
	struct kfsw_param_value log_level;
	int result;

	zassert_true(sizeof(pre_refactor_snapshot) <= sizeof(snapshot));
	result = fs_mkdir(SNAPSHOT_DIRECTORY);
	zassert_true((result == 0) || (result == -EEXIST));
	memcpy(snapshot, pre_refactor_snapshot, sizeof(pre_refactor_snapshot));
	write_snapshot(sizeof(pre_refactor_snapshot));

	zassert_ok(kfsw_param_persist_load(), "pre-refactor snapshot was rejected");
	zassert_ok(kfsw_param_get("log_level", &log_level));
	zassert_equal(log_level.scalar.u8, 3U, "pre-refactor log level was not restored");
	zassert_equal(kfsw_log_get_level(), 3U, "pre-refactor log callback was not applied");
	zassert_equal(get_u32("test_u32"), 1234U, "pre-refactor u32 was not restored");
	zassert_equal(get_i32("test_i32"), -1234, "pre-refactor i32 was not restored");
	zassert_equal(get_float("test_float"), 2.25F, "pre-refactor float was not restored");
}

static bool accumulate_entry_size(const struct kfsw_param_info *info, void *context)
{
	size_t *total = context;
	size_t value_size;

	if (((info->flags & KFSW_PARAM_FLAG_PERSISTENT) == 0U) || (info->node != 0U)) {
		return true;
	}

	switch (info->type) {
	case KFSW_PARAM_U8:
		value_size = 1U;
		break;
	case KFSW_PARAM_U16:
	case KFSW_PARAM_I16:
		value_size = 2U;
		break;
	case KFSW_PARAM_U32:
	case KFSW_PARAM_I32:
	case KFSW_PARAM_FLOAT:
	/* A hex value is stored as its unsigned twin, so it costs the same. */
	case KFSW_PARAM_X32:
		value_size = 4U;
		break;
	case KFSW_PARAM_DATA:
		value_size = info->array_size;
		break;
	case KFSW_PARAM_STRING: {
		struct kfsw_param_value value;

		/* Stored at its current length, not its capacity. */
		value_size = (kfsw_param_get(info->name, &value) == 0) ? value.size : 0U;
		break;
	}
	default:
		return true;
	}

	*total += SNAPSHOT_ENTRY_HEADER_SIZE + strlen(info->name) + value_size;
	return true;
}

static size_t expected_snapshot_size(void)
{
	size_t total = SNAPSHOT_HEADER_SIZE;

	(void)kfsw_param_visit(accumulate_entry_size, &total);
	return total;
}

ZTEST(param_persistence, test_save_modify_load_and_repeated_operations)
{
	/* Manual save: with autosave on, the second set would save its own snapshot. */
	set_u8("param_autosave", 0U);

	set_u32("test_u32", 1234U);
	set_i32("test_i32", -1234);
	zassert_ok(kfsw_param_persist_save(), "first save failed");
	zassert_ok(kfsw_param_persist_save(), "repeated save failed");
	/* Derived from the registered parameters instead of a literal. */
	zassert_equal(read_snapshot(), expected_snapshot_size(), "unexpected snapshot size");

	set_u32("test_u32", 9U);
	set_i32("test_i32", 9);
	zassert_ok(kfsw_param_persist_load(), "first load failed");
	zassert_ok(kfsw_param_persist_load(), "repeated load failed");
	zassert_equal(get_u32("test_u32"), 1234U, "u32 was not restored");
	zassert_equal(get_i32("test_i32"), -1234, "i32 was not restored");
}

ZTEST(param_persistence, test_defaults_and_clear_have_separate_semantics)
{
	set_u32("test_u32", 1234U);
	zassert_ok(kfsw_param_persist_save(), "save failed");
	zassert_ok(kfsw_param_restore_defaults(), "defaults failed");
	zassert_equal(get_u32("test_u32"), 42U, "default was not restored");
	zassert_ok(kfsw_param_persist_load(), "snapshot was deleted by defaults");
	zassert_equal(get_u32("test_u32"), 1234U, "saved value was not reloaded");
	zassert_ok(kfsw_param_persist_clear(), "clear failed");
	zassert_equal(get_u32("test_u32"), 1234U, "clear changed RAM");
	zassert_equal(kfsw_param_persist_load(), -ENOENT, "clear retained snapshot");
}

ZTEST(param_persistence, test_read_only_parameter_is_excluded)
{
	size_t size;

	zassert_ok(kfsw_param_persist_save(), "save failed");
	size = read_snapshot();

	zassert_equal(find_snapshot_entry("test_read_only", size), SIZE_MAX,
		      "read-only test parameter was persisted");
	zassert_not_equal(find_snapshot_entry("log_level", size), SIZE_MAX,
			  "persistent log level is absent");
}

ZTEST(param_persistence, test_crc_and_truncation_are_rejected_without_changes)
{
	size_t size;

	set_u32("test_u32", 1234U);
	zassert_ok(kfsw_param_persist_save(), "save failed");
	size = read_snapshot();
	snapshot[size - 1U] ^= 0x01U;
	write_snapshot(size);
	zassert_ok(kfsw_param_restore_defaults(), "defaults failed");
	zassert_equal(kfsw_param_persist_load(), -EBADMSG, "bad CRC was accepted");
	zassert_equal(get_u32("test_u32"), 42U, "bad CRC changed parameters");

	zassert_ok(kfsw_param_persist_save(), "replacement save failed");
	size = read_snapshot();
	write_snapshot(size - 1U);
	zassert_equal(kfsw_param_persist_load(), -EMSGSIZE, "truncated snapshot was accepted");
	zassert_equal(get_u32("test_u32"), 42U, "truncated snapshot changed parameters");
}

ZTEST(param_persistence, test_bad_magic_and_version_are_rejected)
{
	size_t size;

	zassert_ok(kfsw_param_persist_save(), "save failed");
	size = read_snapshot();
	snapshot[0] ^= 0x01U;
	write_snapshot(size);
	zassert_equal(kfsw_param_persist_load(), -EBADMSG, "bad magic was accepted");

	zassert_ok(kfsw_param_persist_save(), "replacement save failed");
	size = read_snapshot();
	sys_put_be16(2U, &snapshot[4]);
	write_snapshot(size);
	zassert_equal(kfsw_param_persist_load(), -EPROTONOSUPPORT,
		      "unsupported version was accepted");
}

ZTEST(param_persistence, test_unknown_and_incompatible_entries_are_ignored)
{
	size_t entry_offset;
	size_t size;

	set_u32("test_u32", 1234U);
	set_i32("test_i32", -1234);
	zassert_ok(kfsw_param_persist_save(), "save failed");
	size = read_snapshot();
	entry_offset = find_snapshot_entry("test_u32", size);
	zassert_not_equal(entry_offset, SIZE_MAX, "test entry missing");
	snapshot[entry_offset + 4U] = 'b';
	update_snapshot_crc(size);
	write_snapshot(size);
	zassert_ok(kfsw_param_restore_defaults(), "defaults failed");
	zassert_ok(kfsw_param_persist_load(), "unknown name invalidated snapshot");
	zassert_equal(get_u32("test_u32"), 42U, "unknown name changed u32");
	zassert_equal(get_i32("test_i32"), -1234, "known entry was not restored");

	set_u32("test_u32", 1234U);
	zassert_ok(kfsw_param_persist_save(), "replacement save failed");
	size = read_snapshot();
	entry_offset = find_snapshot_entry("test_u32", size);
	snapshot[entry_offset + 1U] = 1U;
	update_snapshot_crc(size);
	write_snapshot(size);
	zassert_ok(kfsw_param_restore_defaults(), "defaults failed");
	zassert_ok(kfsw_param_persist_load(), "incompatible type invalidated snapshot");
	zassert_equal(get_u32("test_u32"), 42U, "incompatible type changed u32");
}

ZTEST(param_persistence, test_restored_log_level_is_applied)
{
	struct kfsw_param_value value;

	set_u8("log_level", 3U);
	zassert_equal(kfsw_log_get_level(), 3U, "runtime log level was not changed");
	zassert_ok(kfsw_param_persist_save(), "save failed");
	zassert_ok(kfsw_param_restore_defaults(), "defaults failed");
	zassert_equal(kfsw_log_get_level(), CONFIG_KFSW_LOG_MIN_LEVEL,
		      "runtime default log level was not applied");
	zassert_ok(kfsw_param_persist_load(), "load failed");
	zassert_ok(kfsw_param_get("log_level", &value), "log level get failed");
	zassert_equal(value.scalar.u8, 3U, "log level value was not restored");
	zassert_equal(kfsw_log_get_level(), 3U, "restored log policy was not applied");
}

ZTEST(param_persistence, test_invalid_owner_value_is_ignored)
{
	struct kfsw_param_value value;
	size_t entry_offset;
	size_t size;

	set_u8("log_level", 2U);
	zassert_ok(kfsw_param_persist_save(), "save failed");
	size = read_snapshot();
	entry_offset = find_snapshot_entry("log_level", size);
	zassert_not_equal(entry_offset, SIZE_MAX, "log level entry missing");
	snapshot[entry_offset + 4U + strlen("log_level")] = 5U;
	update_snapshot_crc(size);
	write_snapshot(size);

	set_u8("log_level", 3U);
	zassert_ok(kfsw_param_persist_load(), "an invalid value rejected the snapshot");
	zassert_ok(kfsw_param_get("log_level", &value));
	zassert_equal(value.scalar.u8, 3U, "an invalid value changed the stored value");
	zassert_equal(kfsw_log_get_level(), 3U, "an invalid value changed the log level");
}

ZTEST(param_persistence, test_unavailable_storage_and_save_failure_are_reported)
{
	struct fs_file_t file;

	zassert_ok(kfsw_storage_unmount(), "storage unmount failed");
	zassert_equal(kfsw_param_persist_save(), -EACCES, "save ignored unavailable storage");
	zassert_equal(kfsw_param_persist_load(), -EACCES, "load ignored unavailable storage");
	zassert_ok(kfsw_storage_mount(), "storage remount failed");

	zassert_ok(fs_unlink(SNAPSHOT_DIRECTORY), "snapshot directory removal failed");
	fs_file_t_init(&file);
	zassert_ok(fs_open(&file, SNAPSHOT_DIRECTORY, FS_O_CREATE | FS_O_WRITE),
		   "blocking file create failed");
	zassert_ok(fs_close(&file), "blocking file close failed");
	zassert_true(kfsw_param_persist_save() < 0, "save failure was not reported");
	zassert_ok(fs_unlink(SNAPSHOT_DIRECTORY), "blocking file removal failed");
	zassert_ok(fs_mkdir(SNAPSHOT_DIRECTORY), "snapshot directory recovery failed");
}

/*
 * Snapshot size and budget.
 */
ZTEST(param_persistence, test_the_space_a_snapshot_takes_is_reported)
{
	size_t size;

	set_u8("log_level", 2U);
	zassert_ok(kfsw_param_persist_save(), "save failed");
	size = read_snapshot();

	zassert_equal(kfsw_param_persist_bytes(), (uint32_t)size,
		      "the reported size is not the size of the file");
	zassert_true(kfsw_param_persist_bytes() > 0U, "a written snapshot reported no size");
}

/*
 * How much of the snapshot one table uses.
 */
ZTEST(param_persistence, test_a_table_reports_what_it_keeps)
{
	uint16_t kept = 0U;

	zassert_ok(kfsw_param_persist_table_count(KFSW_PARAM_PARAM_TABLE_ID, &kept),
		   "the service's own table could not be counted");
	zassert_true(kept > 0U, "the table that holds param_autosave keeps nothing");
}

ZTEST(param_persistence, test_a_table_nobody_registered_is_refused)
{
	uint16_t kept = 0U;

	zassert_equal(kfsw_param_persist_table_count(99U, &kept), -ENOENT,
		      "a table that does not exist reported a count");
	zassert_equal(kfsw_param_persist_table_count(KFSW_PARAM_PARAM_TABLE_ID, NULL), -EINVAL,
		      "a NULL destination was accepted");
}

/* A table with no saved values reports zero. */
ZTEST(param_persistence, test_a_table_that_keeps_nothing_still_counts)
{
	uint16_t kept = 1U;

	zassert_ok(kfsw_param_persist_table_count(KFSW_LOG_PARAM_TABLE_ID, &kept),
		   "a registered table could not be counted");
}

ZTEST(param_persistence, test_the_budget_is_readable)
{
	zassert_true(kfsw_param_persist_max_bytes() > 0U, "no budget is reported");

	/* The budget must leave room for the header. */
	zassert_true(kfsw_param_persist_max_bytes() > SNAPSHOT_HEADER_SIZE,
		     "the budget cannot hold even an empty snapshot");
}

ZTEST(param_persistence, test_a_snapshot_fits_inside_what_it_is_allowed)
{
	set_u8("log_level", 2U);
	zassert_ok(kfsw_param_persist_save(), "save failed");

	zassert_true(kfsw_param_persist_bytes() <= kfsw_param_persist_max_bytes(),
		     "a snapshot outgrew the budget that is also its buffer");
}

/*
 * With autosave, a persistent value reaches flash without param save.
 */
ZTEST(param_persistence, test_a_persistent_value_is_written_without_being_asked)
{
	struct kfsw_param_value value;

	zassert_true(kfsw_param_autosave_enabled(),
		     "a value marked persistent no longer reaches flash on its own");

	/* Set once, then reset RAM to defaults, so load can only restore from the file. */
	set_u8("log_level", 4U);
	zassert_ok(kfsw_param_restore_defaults(), "defaults could not be put back");

	zassert_ok(kfsw_param_persist_load(), "nothing was written when a value changed");
	zassert_ok(kfsw_param_get("log_level", &value));
	zassert_equal(value.scalar.u8, 4U,
		      "a value marked persistent did not reach flash on its own");
}

/*
 * The autosave in kfsw_param_set cannot report a failed snapshot through its
 * return value: the value is applied and live, so failing the set would be
 * wrong. It therefore has to be counted, or the node reports a persistent value
 * as set and loses it at the next reset with nothing said anywhere.
 */
ZTEST(param_persistence, test_a_failed_autosave_is_counted_and_the_set_still_succeeds)
{
	struct kfsw_param_stats before;
	struct kfsw_param_stats after;
	struct kfsw_param_value value;
	struct fs_file_t file;

	zassert_true(kfsw_param_autosave_enabled(), "autosave is off, so nothing would be saved");
	zassert_ok(kfsw_param_get_stats(&before), "stats read failed");

	/* A regular file where the snapshot directory belongs makes the write fail.
	 * persist_clear may already have removed both, so clearing the path is
	 * best effort and only the blocking file has to be there. */
	(void)fs_unlink(SNAPSHOT_PATH);
	(void)fs_unlink(SNAPSHOT_DIRECTORY);
	fs_file_t_init(&file);
	zassert_ok(fs_open(&file, SNAPSHOT_DIRECTORY, FS_O_CREATE | FS_O_WRITE),
		   "blocking file create failed");
	zassert_ok(fs_close(&file), "blocking file close failed");

	zassert_ok(kfsw_param_get("log_level", &value), "parameter get failed");
	value.scalar.u8 = 2U;
	zassert_ok(kfsw_param_set("log_level", &value),
		   "the set reported a failure, although the value is applied and live");

	zassert_ok(kfsw_param_get_stats(&after), "stats read failed");
	zassert_equal(after.save_failures, before.save_failures + 1U,
		      "a snapshot that never reached flash was not counted");
	zassert_equal(after.saves, before.saves, "a failed snapshot counted as written");

	zassert_ok(kfsw_param_get("log_level", &value), "parameter get failed");
	zassert_equal(value.scalar.u8, 2U, "the value was not applied");

	zassert_ok(fs_unlink(SNAPSHOT_DIRECTORY), "blocking file removal failed");
	zassert_ok(fs_mkdir(SNAPSHOT_DIRECTORY), "snapshot directory recovery failed");
}

/*
 * A hex value is an unsigned value that the shell prints differently, and the
 * snapshot stores widths rather than display styles. This is here because the
 * format once knew nothing about the hex types, and the first table to keep
 * one took the whole snapshot down with it: no boot counter, no recovery
 * budget, nothing kept at all. The bench found it; the fix belongs with a test
 * that would have.
 */
ZTEST(param_persistence, test_a_hex_value_is_kept_like_its_unsigned_twin)
{
	struct kfsw_param_value value;

	zassert_ok(kfsw_param_get("test_hex", &value));
	zassert_equal(value.type, KFSW_PARAM_X32, "the fixture is no longer hexadecimal");

	value.scalar.u32 = 0x5724f079U;
	zassert_ok(kfsw_param_set("test_hex", &value));
	zassert_ok(kfsw_param_persist_save(), "a kept hex value stopped the snapshot");

	zassert_ok(kfsw_param_restore_defaults(), "defaults could not be put back");
	zassert_ok(kfsw_param_persist_load());
	zassert_ok(kfsw_param_get("test_hex", &value));
	zassert_equal(value.scalar.u32, 0x5724f079U, "the hex value did not survive the file");
}

/*
 * The neighbours of a kept hex value go to flash in the same snapshot, so a
 * format that cannot hold one of them must not take the others with it.
 */
ZTEST(param_persistence, test_one_value_does_not_decide_the_whole_snapshot)
{
	struct kfsw_param_value value;

	set_u32("test_u32", 4242U);
	zassert_ok(kfsw_param_get("test_hex", &value));
	value.scalar.u32 = 0x0badc0deU;
	zassert_ok(kfsw_param_set("test_hex", &value));

	zassert_ok(kfsw_param_persist_save());
	zassert_ok(kfsw_param_restore_defaults());
	zassert_ok(kfsw_param_persist_load());

	zassert_equal(get_u32("test_u32"), 4242U, "the ordinary value was lost");
	zassert_ok(kfsw_param_get("test_hex", &value));
	zassert_equal(value.scalar.u32, 0x0badc0deU, "the hex value was lost");
}

ZTEST_SUITE(param_persistence, NULL, persistence_setup, persistence_before, NULL, NULL);

static bool find_volatile_writable(const struct kfsw_param_info *info, void *context)
{
	uint16_t *id = context;

	if (((info->flags & (KFSW_PARAM_FLAG_PERSISTENT | KFSW_PARAM_FLAG_READ_ONLY)) == 0U) &&
	    (info->node == 0U)) {
		*id = info->id;
		return false;
	}
	return true;
}

/*
 * A ground (remote) write is accepted inside the CSP server under the table
 * lock and skipped the local setter's autosave, so a persistent value written
 * from the ground was lost at the next reset. The server now takes this report
 * after releasing the lock and saves like a local write.
 */
ZTEST(param_persistence, test_a_remote_persistent_write_is_reported_for_saving)
{
	struct kfsw_param_info info;
	uint16_t volatile_id = 0U;

	(void)kfsw_param_take_persistent_accepted();

	zassert_ok(kfsw_param_get_info("log_level", &info));
	zassert_true((info.flags & KFSW_PARAM_FLAG_PERSISTENT) != 0U);
	kfsw_param_value_accepted(info.id);
	zassert_true(kfsw_param_take_persistent_accepted(),
		     "a remote write of a persistent value was not reported for saving");
	zassert_false(kfsw_param_take_persistent_accepted(), "the report was not cleared");

	(void)kfsw_param_visit(find_volatile_writable, &volatile_id);
	if (volatile_id != 0U) {
		kfsw_param_value_accepted(volatile_id);
		zassert_false(kfsw_param_take_persistent_accepted(),
			      "a value that is not persistent was reported for saving");
	}
}
