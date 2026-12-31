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

#include "../fixtures/v1_2_3_snapshot.h"

#include "parameter_internal.h"

#define STORAGE_PARTITION_NODE DT_CHOSEN(kfsw_storage_partition)
#define STORAGE_PARTITION_ID DT_FIXED_PARTITION_ID(STORAGE_PARTITION_NODE)
#define SNAPSHOT_DIRECTORY KFSW_STORAGE_MOUNT_POINT "/params"
#define SNAPSHOT_PATH SNAPSHOT_DIRECTORY "/parameters.dat"
#define SNAPSHOT_HEADER_SIZE 20U
#define SNAPSHOT_CRC_OFFSET 16U
/* Room for the v1.2.3 fixture and a current-schema save of every table here. */
#define SNAPSHOT_MAX_SIZE 1024U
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

/* Set to split each write, as a file system may, and to fail after the first part. */
static size_t write_part;
static int write_error;
static int rename_error;
static unsigned int parts_written;

ssize_t __real_fs_write(struct fs_file_t *file, const void *data, size_t size);
ssize_t __wrap_fs_write(struct fs_file_t *file, const void *data, size_t size)
{
	if (write_part == 0U) {
		return __real_fs_write(file, data, size);
	}
	if ((parts_written++ > 0U) && (write_error != 0)) {
		return write_error;
	}
	return __real_fs_write(file, data, MIN(size, write_part));
}

int __real_fs_rename(const char *from, const char *to);
int __wrap_fs_rename(const char *from, const char *to)
{
	return rename_error != 0 ? rename_error : __real_fs_rename(from, to);
}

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

/* ------------------------------------------------ v1.2.3 snapshot migration
 *
 * The current schema of core table 23 ("migration"). Each entry evolved from
 * the old schema the release writer saved (fixtures/v1_2_3_writer.c) in one
 * way; KPAR v1 best-effort loading decides each entry's outcome. The full
 * outcome table is in fixtures/README.md.
 */
#define M_DEFAULT 7U
static uint32_t m_same, m_moved, m_new_name, m_validated, m_unpersisted, m_owner, m_read_only,
	m_hex, m_added;
static int32_t m_signed;
static uint8_t m_data[6];
static char m_str_fit[8];
static char m_str_long[8];
static unsigned int same_changed;
static unsigned int signed_changed;

static void on_same_changed(const union kfsw_param_scalar *value)
{
	ARG_UNUSED(value);
	same_changed++;
}

static void on_signed_changed(const union kfsw_param_scalar *value)
{
	ARG_UNUSED(value);
	signed_changed++;
}

/* The current release accepts at most 10; the old one saved 50. */
static int validate_small(const union kfsw_param_scalar *value)
{
	return (value->u32 <= 10U) ? 0 : -EINVAL;
}

static const struct kfsw_param_definition migration_current[] = {
	{.offset = 0x00,
	 .type = KFSW_PARAM_U32,
	 .flags = KFSW_PARAM_FLAG_PERSISTENT,
	 .name = "m_same",
	 .former_name = "m_prev",
	 .value = &m_same,
	 .default_value = {.u32 = M_DEFAULT},
	 .changed = on_same_changed},
	/* m_removed is gone; m_old_name became m_new_name. */
	{.offset = 0x0c,
	 .type = KFSW_PARAM_U32,
	 .flags = KFSW_PARAM_FLAG_PERSISTENT,
	 .name = "m_new_name",
	 .value = &m_new_name,
	 .default_value = {.u32 = M_DEFAULT}},
	{.offset = 0x10,
	 .type = KFSW_PARAM_I32,
	 .flags = KFSW_PARAM_FLAG_PERSISTENT,
	 .name = "m_signed",
	 .value = &m_signed,
	 .default_value = {.i32 = (int32_t)M_DEFAULT},
	 .changed = on_signed_changed},
	{.offset = 0x14,
	 .type = KFSW_PARAM_U32,
	 .flags = KFSW_PARAM_FLAG_PERSISTENT,
	 .name = "m_validated",
	 .value = &m_validated,
	 .default_value = {.u32 = M_DEFAULT},
	 .validate = validate_small},
	{.offset = 0x18,
	 .type = KFSW_PARAM_U32,
	 .flags = 0U,
	 .name = "m_unpersisted",
	 .value = &m_unpersisted,
	 .default_value = {.u32 = M_DEFAULT}},
	{.offset = 0x1c,
	 .type = KFSW_PARAM_U32,
	 .flags = KFSW_PARAM_FLAG_PERSISTENT | KFSW_PARAM_FLAG_OWNER_STORE,
	 .name = "m_owner",
	 .value = &m_owner,
	 .default_value = {.u32 = M_DEFAULT}},
	{.offset = 0x20,
	 .type = KFSW_PARAM_U32,
	 .flags = KFSW_PARAM_FLAG_PERSISTENT | KFSW_PARAM_FLAG_READ_ONLY,
	 .name = "m_read_only",
	 .value = &m_read_only,
	 .default_value = {.u32 = M_DEFAULT}},
	{.offset = 0x24,
	 .type = KFSW_PARAM_X32,
	 .flags = KFSW_PARAM_FLAG_PERSISTENT,
	 .name = "m_hex",
	 .value = &m_hex,
	 .default_value = {.u32 = M_DEFAULT}},
	{.offset = 0x28,
	 .type = KFSW_PARAM_DATA,
	 .capacity = sizeof(m_data),
	 .flags = KFSW_PARAM_FLAG_PERSISTENT,
	 .name = "m_data",
	 .value = m_data},
	{.offset = 0x40,
	 .type = KFSW_PARAM_STRING,
	 .capacity = sizeof(m_str_fit),
	 .flags = KFSW_PARAM_FLAG_PERSISTENT,
	 .name = "m_str_fit",
	 .value = m_str_fit,
	 .default_text = "dflt"},
	{.offset = 0x48,
	 .type = KFSW_PARAM_STRING,
	 .capacity = sizeof(m_str_long),
	 .flags = KFSW_PARAM_FLAG_PERSISTENT,
	 .name = "m_str_long",
	 .value = m_str_long,
	 .default_text = "dflt"},
	/* Moved from offset 0x04: the snapshot is keyed by name, not ID. */
	{.offset = 0x50,
	 .type = KFSW_PARAM_U32,
	 .flags = KFSW_PARAM_FLAG_PERSISTENT,
	 .name = "m_moved",
	 .value = &m_moved,
	 .default_value = {.u32 = M_DEFAULT}},
	/* New in the current schema; absent from the old file. */
	{.offset = 0x54,
	 .type = KFSW_PARAM_U32,
	 .flags = KFSW_PARAM_FLAG_PERSISTENT,
	 .name = "m_added",
	 .value = &m_added,
	 .default_value = {.u32 = M_DEFAULT}},
};

static const struct kfsw_param_definition_set migration_current_set = {
	.table = 23U,
	.name = "migration",
	.definitions = migration_current,
	.count = ARRAY_SIZE(migration_current),
};

/* Every migration value set to one number, written straight to the storage
 * the test owns: restore_defaults skips non-persistent and owner-store
 * entries, and the read-only one cannot be set through the API. */
static void seed_migration(uint32_t number, const char *text)
{
	m_same = m_moved = m_new_name = m_validated = m_unpersisted = number;
	m_owner = m_read_only = m_hex = m_added = number;
	m_signed = (int32_t)number;
	memset(m_data, (int)(number & 0xffU), sizeof(m_data));
	(void)strncpy(m_str_fit, text, sizeof(m_str_fit) - 1U);
	m_str_fit[sizeof(m_str_fit) - 1U] = '\0';
	(void)strncpy(m_str_long, text, sizeof(m_str_long) - 1U);
	m_str_long[sizeof(m_str_long) - 1U] = '\0';
	same_changed = 0U;
	signed_changed = 0U;
}

static void *persistence_setup(void)
{
	static uint64_t counter;
	static struct kfsw_param_definition wide = {
		.type = KFSW_PARAM_U64,
		.flags = KFSW_PARAM_FLAG_PERSISTENT,
		.name = "wide_counter",
		.value = &counter,
	};
	static const struct kfsw_param_definition_set wide_set = {
		.table = 22U,
		.name = "wide",
		.definitions = &wide,
		.count = 1U,
	};
	const struct kfsw_param_definition_set *const parameter_sets[] = {
		&kfsw_log_param_definitions,
		&kfsw_test_param_definitions,
		/* Include the service's own table, which has param_autosave. */
		&kfsw_param_param_definitions,
		/* The current schema the v1.2.3 fixture is loaded into. */
		&migration_current_set,
		&wide_set,
	};

	/* KPAR v1 has no 64-bit type. The owner may still keep its own counter. */
	zassert_equal(kfsw_param_init(parameter_sets, ARRAY_SIZE(parameter_sets)), -ENOTSUP);
	zassert_false(kfsw_param_is_initialized());
	wide.flags |= KFSW_PARAM_FLAG_OWNER_STORE;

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

ZTEST(param_persistence, test_only_saved_entries_are_restored)
{
	struct kfsw_param_value edit;

	set_u32("test_u32", 100U);
	zassert_ok(kfsw_param_get("test_u32", &edit));
	edit.scalar.u32 = 200U;
	zassert_ok(kfsw_param_set_volatile("test_u32", &edit));
	set_i32("test_i32", -77);
	zassert_ok(kfsw_param_persist_save_one("m_same"));
	zassert_ok(kfsw_param_persist_verify("m_prev"));
	zassert_equal(kfsw_param_persist_verify("test_u32"), -ESTALE);
	zassert_equal(kfsw_param_persist_verify("m_owner"), -ENOENT);
	zassert_equal(kfsw_param_persist_save_one("m_owner"), -ENOENT);
	zassert_equal(kfsw_param_persist_verify("m_added"), -ENOENT);
	zassert_equal(get_u32("test_u32"), 200U);
	zassert_ok(kfsw_param_persist_load());
	zassert_equal(get_u32("test_u32"), 100U);
	zassert_equal(get_i32("test_i32"), -77);
	zassert_true(kfsw_param_persist_restored("m_same"));
	zassert_true(kfsw_param_persist_restored("m_prev"));
	zassert_false(kfsw_param_persist_restored("m_added"));
	zassert_ok(kfsw_param_persist_clear());
	zassert_equal(kfsw_param_persist_load(), -ENOENT);
	zassert_false(kfsw_param_persist_restored("m_same"));
}

/* An older image, which knows only the former name, saved after a newer one. */
ZTEST(param_persistence, test_the_current_name_wins_over_a_former_one)
{
	const size_t bytes = SNAPSHOT_ENTRY_HEADER_SIZE + 6U + 4U;

	for (int former_first = 0; former_first < 2; former_first++) {
		set_u32("m_same", 77U);
		size_t size = read_snapshot();
		size_t offset = find_snapshot_entry("m_same", size);

		zassert_not_equal(offset, SIZE_MAX);
		memcpy(snapshot + size, snapshot + offset, bytes);
		size_t former = former_first != 0 ? offset : size;

		memcpy(snapshot + former + SNAPSHOT_ENTRY_HEADER_SIZE, "m_prev", 6U);
		snapshot[former + SNAPSHOT_ENTRY_HEADER_SIZE + 6U] ^= 0x55U;
		sys_put_be16(sys_get_be16(snapshot + 12U) + 1U, snapshot + 12U);
		size += bytes;
		sys_put_be32(size - SNAPSHOT_HEADER_SIZE, snapshot + 8U);
		update_snapshot_crc(size);
		write_snapshot(size);

		zassert_ok(kfsw_param_restore_defaults());
		zassert_ok(kfsw_param_persist_load());
		zassert_equal(get_u32("m_same"), 77U);
		zassert_ok(kfsw_param_persist_verify("m_same"));
		/* The next save of it leaves one entry. */
		zassert_ok(kfsw_param_persist_save_one("m_same"));
		size = read_snapshot();
		zassert_equal(find_snapshot_entry("m_prev", size), SIZE_MAX);
		zassert_not_equal(find_snapshot_entry("m_same", size), SIZE_MAX);
	}
}

/* The write path of a scoped save: the file is read, compacted, then replaced. */
ZTEST(param_persistence, test_an_interrupted_scoped_save_keeps_every_entry)
{
	int *const faults[] = {&write_error, &rename_error};
	struct kfsw_param_value value;

	set_u32("test_u32", 100U);
	set_i32("test_i32", -77);
	zassert_ok(kfsw_param_get("test_u32", &value));
	for (size_t i = 0U; i < ARRAY_SIZE(faults); i++) {
		value.scalar.u32 = 200U;
		zassert_ok(kfsw_param_set_volatile("test_u32", &value));
		write_part = 16U;
		parts_written = 0U;
		*faults[i] = -EIO;
		int result = kfsw_param_persist_save_one("test_u32");

		*faults[i] = 0;
		write_part = 0U;
		zassert_equal(result, -EIO);
		zassert_ok(kfsw_param_restore_defaults());
		zassert_ok(kfsw_param_persist_load());
		zassert_equal(get_u32("test_u32"), 100U);
		zassert_equal(get_i32("test_i32"), -77);
	}
}

ZTEST(param_persistence, test_duplicate_and_ambiguous_names_fail_before_callbacks)
{
	static const char *const invalid[] = {"m_same", "m\0same"};

	for (size_t i = 0U; i < ARRAY_SIZE(invalid); i++) {
		zassert_ok(kfsw_param_persist_save());
		size_t size = read_snapshot();
		size_t offset = find_snapshot_entry("m_same", size);
		size_t bytes = SNAPSHOT_ENTRY_HEADER_SIZE + 6U + 4U;

		zassert_not_equal(offset, SIZE_MAX);
		zassert_true(size + bytes <= sizeof(snapshot));
		memcpy(snapshot + size, snapshot + offset, bytes);
		memcpy(snapshot + size + SNAPSHOT_ENTRY_HEADER_SIZE, invalid[i], 6U);
		sys_put_be16(sys_get_be16(snapshot + 12U) + 1U, snapshot + 12U);
		size += bytes;
		sys_put_be32(size - SNAPSHOT_HEADER_SIZE, snapshot + 8U);
		update_snapshot_crc(size);
		write_snapshot(size);
		unsigned int calls = same_changed;

		zassert_equal(kfsw_param_persist_load(), -EBADMSG);
		zassert_equal(kfsw_param_persist_verify("m_same"), -EBADMSG);
		zassert_equal(kfsw_param_persist_save_one("test_u32"), -EBADMSG);
		zassert_equal(same_changed, calls);
		zassert_equal(read_snapshot(), size);
	}
}

ZTEST(param_persistence, test_scoped_update_preserves_unknown_and_incompatible_entries)
{
	set_u32("test_u32", 20U);
	set_u32("m_same", 12U);
	size_t size = read_snapshot();
	size_t offset = find_snapshot_entry("m_same", size);

	zassert_not_equal(offset, SIZE_MAX);
	snapshot[offset + SNAPSHOT_ENTRY_HEADER_SIZE] = 'z';
	update_snapshot_crc(size);
	write_snapshot(size);
	set_u32("test_u32", 40U);
	size = read_snapshot();
	zassert_not_equal(find_snapshot_entry("z_same", size), SIZE_MAX);
	zassert_equal(find_snapshot_entry("m_same", size), SIZE_MAX);
	zassert_ok(kfsw_param_persist_load());
	zassert_false(kfsw_param_persist_restored("m_same"));
	zassert_true(kfsw_param_persist_restored("test_u32"));
	zassert_equal(get_u32("test_u32"), 40U);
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

	/* Owner-store values live with their owner, not in the snapshot; a
	 * persistent read-only value is still in it. */
	if (((info->flags & KFSW_PARAM_FLAG_PERSISTENT) == 0U) || (info->node != 0U) ||
	    ((info->flags & KFSW_PARAM_FLAG_OWNER_STORE) != 0U)) {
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
	zassert_equal(find_snapshot_entry("wide_counter", size), SIZE_MAX);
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
	static uint8_t checked[sizeof(snapshot)];
	struct kfsw_param_value value;
	size_t entry_offset;
	size_t value_offset;
	size_t size;

	/* Off before anything is set: with autosave on, setting the sentinel below
	 * saved a fresh snapshot over the crafted one, so the load read a valid 3
	 * and the test passed without ever loading the invalid value. */
	set_u8("param_autosave", 0U);

	set_u8("log_level", 2U);
	zassert_ok(kfsw_param_persist_save(), "save failed");
	size = read_snapshot();
	entry_offset = find_snapshot_entry("log_level", size);
	zassert_not_equal(entry_offset, SIZE_MAX, "log level entry missing");
	value_offset = entry_offset + 4U + strlen("log_level");
	snapshot[value_offset] = 5U;
	update_snapshot_crc(size);
	write_snapshot(size);

	set_u8("log_level", 3U);

	/* Right before loading: the file on disk is still the crafted one, with a
	 * valid CRC and the invalid owner value. */
	zassert_equal(read_snapshot(), size, "the snapshot changed size before the load");
	zassert_equal(snapshot[value_offset], 5U, "the invalid value is no longer on disk");
	memcpy(checked, snapshot, size);
	update_snapshot_crc(size);
	zassert_mem_equal(checked, snapshot, size, "the crafted snapshot's CRC is not valid");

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

/* A save that stops half way must leave the last good snapshot in place. */
ZTEST(param_persistence, test_an_interrupted_save_keeps_the_last_snapshot)
{
	struct kfsw_param_value value;
	int result;

	set_u8("param_autosave", 0U);
	set_u8("log_level", 2U);
	zassert_ok(kfsw_param_persist_save());
	set_u8("log_level", 3U);
	write_part = 16U;
	write_error = -ENOSPC;
	parts_written = 0U;
	result = kfsw_param_persist_save();
	write_error = 0;
	write_part = 0U;
	zassert_equal(result, -ENOSPC);
	zassert_true(parts_written > 1U);
	zassert_ok(kfsw_param_persist_load(), "the last snapshot was replaced");
	zassert_ok(kfsw_param_get("log_level", &value));
	zassert_equal(value.scalar.u8, 2U);

	/* Short writes alone are normal: the rest follows. */
	set_u8("log_level", 3U);
	write_part = 16U;
	result = kfsw_param_persist_save();
	write_part = 0U;
	zassert_ok(result);
	set_u8("log_level", 2U);
	zassert_ok(kfsw_param_persist_load(), "a snapshot written in parts is not whole");
	zassert_ok(kfsw_param_get("log_level", &value));
	zassert_equal(value.scalar.u8, 3U);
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

ZTEST(param_persistence, test_snapshot_count_excludes_owner_storage)
{
	struct kfsw_param_stats stats;
	struct kfsw_param_value sampled;
	uint16_t kept = 1U;

	/* The wide counter in table 22 is saved by its owner. */
	zassert_ok(kfsw_param_persist_table_count(22U, &kept));
	zassert_equal(kept, 0U);
	zassert_ok(kfsw_param_persist_table_count(KFSW_LOG_PARAM_TABLE_ID, &kept));
	zassert_true(kept > 0U, "log_level belongs to the snapshot");

	/* m_owner and wide_counter survive reset outside the shared file. */
	zassert_ok(kfsw_param_persist_save());
	zassert_true(read_snapshot() >= SNAPSHOT_HEADER_SIZE);
	zassert_ok(kfsw_param_get_stats(&stats));
	zassert_equal(stats.persistent, sys_get_be16(&snapshot[12]) + 2U);
	zassert_ok(kfsw_param_get("param_persistent", &sampled));
	zassert_equal(sampled.scalar.u16, stats.persistent);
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

static K_THREAD_STACK_DEFINE(worker_stack, 2048);
static struct k_thread worker_thread;
static K_SEM_DEFINE(autosave_reading, 0, 1);
static K_SEM_DEFINE(autosave_read, 0, 1);

static void read_autosave(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	k_sem_give(&autosave_reading);
	(void)kfsw_param_autosave_enabled();
	k_sem_give(&autosave_read);
}

ZTEST(param_persistence, test_autosave_read_waits_for_table_writer)
{
	kfsw_param_table_lock();
	k_thread_create(&worker_thread, worker_stack, K_THREAD_STACK_SIZEOF(worker_stack),
			read_autosave, NULL, NULL, NULL, 1, 0, K_NO_WAIT);
	int started = k_sem_take(&autosave_reading, K_SECONDS(1));
	int early = k_sem_take(&autosave_read, K_MSEC(10));

	kfsw_param_table_unlock();
	zassert_ok(k_thread_join(&worker_thread, K_SECONDS(1)));
	zassert_ok(started);
	zassert_equal(early, -EAGAIN, "read the setting during an unfinished table update");
	zassert_ok(k_sem_take(&autosave_read, K_NO_WAIT));
}

static void save_snapshot(void *result, void *b, void *c)
{
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	*(int *)result = kfsw_param_persist_save();
}

ZTEST(param_persistence, test_concurrent_writers_count_each_save_once)
{
	struct kfsw_param_stats before;
	struct kfsw_param_stats after;
	int other = -EINPROGRESS;

	zassert_ok(kfsw_param_get_stats(&before));
	k_thread_create(&worker_thread, worker_stack, K_THREAD_STACK_SIZEOF(worker_stack),
			save_snapshot, &other, NULL, NULL, 1, 0, K_NO_WAIT);
	int local = kfsw_param_persist_save();

	zassert_ok(k_thread_join(&worker_thread, K_SECONDS(1)));
	zassert_ok(local);
	zassert_ok(other);
	zassert_ok(kfsw_param_get_stats(&after));
	zassert_equal(after.saves, before.saves + 2U);
}

ZTEST(param_persistence, test_owner_store_write_skips_snapshot)
{
	struct kfsw_param_stats before;
	struct kfsw_param_stats after;

	zassert_true(kfsw_param_autosave_enabled());
	zassert_ok(kfsw_param_get_stats(&before));
	set_u32("m_owner", 901U);
	zassert_equal(get_u32("m_owner"), 901U);
	zassert_ok(kfsw_param_get_stats(&after));
	zassert_equal(after.saves, before.saves);
	zassert_equal(after.save_failures, before.save_failures);
	zassert_equal(kfsw_param_persist_load(), -ENOENT);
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
	struct kfsw_param_info owner;
	uint16_t volatile_id = 0U;

	(void)kfsw_param_take_persistent_accepted();

	zassert_ok(kfsw_param_get_info("m_owner", &owner));
	kfsw_param_value_accepted(owner.id);
	zassert_false(kfsw_param_take_persistent_accepted());

	zassert_ok(kfsw_param_get_info("log_level", &info));
	zassert_true((info.flags & KFSW_PARAM_FLAG_PERSISTENT) != 0U);
	kfsw_param_value_accepted(info.id);
	/* A later owner-managed write must leave the pending snapshot intact. */
	kfsw_param_value_accepted(owner.id);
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
static void write_fixture(void)
{
	zassert_true(sizeof(v1_2_3_snapshot) <= sizeof(snapshot), "fixture larger than buffer");
	memcpy(snapshot, v1_2_3_snapshot, sizeof(v1_2_3_snapshot));
	write_snapshot(sizeof(v1_2_3_snapshot));
}

static void assert_fixture_on_disk(const char *when)
{
	zassert_equal(read_snapshot(), sizeof(v1_2_3_snapshot), "fixture length changed %s", when);
	zassert_mem_equal(snapshot, v1_2_3_snapshot, sizeof(v1_2_3_snapshot),
			  "fixture bytes changed %s", when);
}

/* Outcomes after loading the v1.2.3 file over RAM value `kept` / text `kept_text`. */
static void assert_migration_outcomes(uint32_t kept, const char *kept_text)
{
	struct kfsw_param_value value;
	uint8_t kept_data[sizeof(m_data)];

	/* Restored. */
	zassert_equal(m_same, 1001U, "same name and encoding was not restored");
	zassert_equal(m_moved, 1002U, "a moved ID was not restored by name");
	zassert_equal(m_read_only, 1012U, "a persistent read-only value was not restored");
	zassert_equal(m_hex, 0xDEADBEEFU, "U32 bits were not restored into X32");
	zassert_str_equal(m_str_fit, "short", "a string that still fits was not restored");

	/* Retained. */
	zassert_equal(m_new_name, kept, "a renamed entry took the old name's value");
	zassert_equal(m_signed, (int32_t)kept, "U32 was restored into I32");
	zassert_equal(m_validated, kept, "a value the current validator rejects was restored");
	zassert_equal(m_unpersisted, kept, "a no longer persistent value was restored");
	zassert_equal(m_owner, kept, "an owner-store value was restored from the snapshot");
	zassert_equal(m_added, kept, "a new entry changed although the file lacks it");
	memset(kept_data, (int)(kept & 0xffU), sizeof(kept_data));
	zassert_mem_equal(m_data, kept_data, sizeof(m_data), "DATA of another capacity restored");
	zassert_str_equal(m_str_long, kept_text, "a string too long for its capacity was restored");

	/* Removed and renamed names do not reappear. */
	zassert_equal(kfsw_param_get("m_removed", &value), -ENOENT);
	zassert_equal(kfsw_param_get("m_old_name", &value), -ENOENT);

	/* Callbacks: only for entries that were applied. */
	zassert_true(same_changed > 0U, "a restored entry did not notify its owner");
	zassert_equal(signed_changed, 0U, "a skipped entry notified its owner");

	/* Inherited entries from the release tables. */
	zassert_equal(get_u32("test_u32"), 777U, "test_u32 was not restored");
	zassert_equal(get_i32("test_i32"), -7, "test_i32 was not restored");
	zassert_ok(kfsw_param_get("test_hex", &value));
	zassert_equal(value.scalar.u32, 0xA5A5A5A5U, "test_hex was not restored");
	zassert_ok(kfsw_param_get("log_level", &value));
	zassert_equal(value.scalar.u8, 4U, "log_level was not restored");
	zassert_equal(kfsw_log_get_level(), 4U, "the restored log level was not applied");
	zassert_false(kfsw_param_autosave_enabled(), "the saved autosave setting was not restored");
}

static void load_fixture_over(uint32_t kept, const char *kept_text)
{
	set_u8("param_autosave", 0U);
	write_fixture();
	seed_migration(kept, kept_text);
	assert_fixture_on_disk("before the load");

	zassert_ok(kfsw_param_persist_load(), "the v1.2.3 snapshot was rejected");
	assert_migration_outcomes(kept, kept_text);
	assert_fixture_on_disk("by the first load");

	/* A repeated load ends in the same state and leaves the file alone. */
	seed_migration(kept, kept_text);
	zassert_ok(kfsw_param_persist_load(), "a repeated load failed");
	assert_migration_outcomes(kept, kept_text);
	assert_fixture_on_disk("by the repeated load");
}

ZTEST(param_persistence, test_v1_2_3_snapshot_over_compiled_defaults)
{
	load_fixture_over(M_DEFAULT, "dflt");
}

ZTEST(param_persistence, test_v1_2_3_snapshot_over_ram_sentinels)
{
	/* Neither the defaults nor anything saved, so a retained value is
	 * told apart from a reset. */
	load_fixture_over(99U, "sent");
}

ZTEST(param_persistence, test_v1_2_3_fixture_is_the_frozen_release_artifact)
{
	zassert_equal(sizeof(v1_2_3_snapshot), 383U);
	zassert_mem_equal(v1_2_3_snapshot, "KPAR", 4U, "not a KPAR snapshot");
}
