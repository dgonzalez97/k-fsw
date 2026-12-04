/*
 * Snapshot producer for the B034 migration fixture. It is built as the
 * persistence suite's test source in a v1.2.3 workspace (see README.md), so
 * the bytes come from the release's own kfsw_param_persist_save().
 *
 * It registers the release's log, test-support and PARAM tables plus the
 * old-schema table "migration" (core table 23), turns autosave off, sets the
 * saved values, saves once and prints the file as @FIXTURE hex lines.
 */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <zephyr/devicetree.h>
#include <zephyr/fs/fs.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include <kfsw/platform/storage.h>
#include <kfsw/services/log.h>
#include <kfsw/services/parameter.h>
#include <kfsw/testing/parameter_definitions.h>

#define STORAGE_PARTITION_NODE DT_NODELABEL(storage_partition)
#define STORAGE_PARTITION_ID DT_FIXED_PARTITION_ID(STORAGE_PARTITION_NODE)
#define SNAPSHOT_PATH KFSW_STORAGE_MOUNT_POINT "/params/parameters.dat"
#define PERSISTENT KFSW_PARAM_FLAG_PERSISTENT

/* Old schema. Each entry evolves differently in the consumer (main.c). */
static uint32_t m_same, m_moved, m_removed, m_old_name, m_signed, m_validated, m_unpersisted,
	m_owner, m_read_only, m_hex;
static uint8_t m_data[4];
static char m_str_fit[16];
static char m_str_long[16];

#define U32(off, var, nm, fl)                                                                      \
	{.offset = (off), .type = KFSW_PARAM_U32, .flags = (fl), .name = (nm), .value = &(var)}

static const struct kfsw_param_definition migration_old[] = {
	U32(0x00, m_same, "m_same", PERSISTENT),
	U32(0x04, m_moved, "m_moved", PERSISTENT),
	U32(0x08, m_removed, "m_removed", PERSISTENT),
	U32(0x0c, m_old_name, "m_old_name", PERSISTENT),
	U32(0x10, m_signed, "m_signed", PERSISTENT),
	U32(0x14, m_validated, "m_validated", PERSISTENT),
	U32(0x18, m_unpersisted, "m_unpersisted", PERSISTENT),
	U32(0x1c, m_owner, "m_owner", PERSISTENT),
	U32(0x20, m_read_only, "m_read_only", PERSISTENT),
	U32(0x24, m_hex, "m_hex", PERSISTENT),
	{.offset = 0x28,
	 .type = KFSW_PARAM_DATA,
	 .capacity = sizeof(m_data),
	 .flags = PERSISTENT,
	 .name = "m_data",
	 .value = m_data},
	{.offset = 0x30,
	 .type = KFSW_PARAM_STRING,
	 .capacity = sizeof(m_str_fit),
	 .flags = PERSISTENT,
	 .name = "m_str_fit",
	 .value = m_str_fit},
	{.offset = 0x40,
	 .type = KFSW_PARAM_STRING,
	 .capacity = sizeof(m_str_long),
	 .flags = PERSISTENT,
	 .name = "m_str_long",
	 .value = m_str_long},
};

static const struct kfsw_param_definition_set migration_old_set = {
	.table = 23U,
	.name = "migration",
	.definitions = migration_old,
	.count = ARRAY_SIZE(migration_old),
};

static void set_value(const char *name, enum kfsw_param_type type, const void *data, size_t size)
{
	struct kfsw_param_value value;

	memset(&value, 0, sizeof(value));
	value.type = type;
	value.size = size;
	if ((type == KFSW_PARAM_STRING) || (type == KFSW_PARAM_DATA)) {
		memcpy(value.bytes, data, size);
	} else {
		memcpy(&value.scalar, data, size);
	}
	int result = kfsw_param_set(name, &value);

	zassert_ok(result, "%s refused: %d", name, result);
}

static void set_u32(const char *name, uint32_t number)
{
	set_value(name, KFSW_PARAM_U32, &number, sizeof(number));
}

ZTEST(v1_2_3_writer, test_write_fixture)
{
	static uint8_t bytes[1024];
	const struct kfsw_param_definition_set *const sets[] = {
		&kfsw_log_param_definitions,
		&kfsw_test_param_definitions,
		&kfsw_param_param_definitions,
		&migration_old_set,
	};
	const struct flash_area *area;
	const uint8_t data[] = {1U, 2U, 3U, 4U};
	struct fs_dirent entry;
	struct fs_file_t file;
	uint8_t level = 4U;
	int32_t negative = -7;
	char line[2U * 32U + 1U];

	zassert_ok(flash_area_open(STORAGE_PARTITION_ID, &area));
	zassert_ok(flash_area_flatten(area, 0, area->fa_size));
	flash_area_close(area);
	zassert_ok(kfsw_storage_init());
	zassert_ok(kfsw_storage_mount());
	zassert_ok(kfsw_param_init(sets, ARRAY_SIZE(sets)));

	/* Off first, so only the one explicit save below writes the file. */
	level = 0U;
	set_value("param_autosave", KFSW_PARAM_U8, &level, 1U);

	level = 4U;
	set_value("log_level", KFSW_PARAM_U8, &level, 1U);
	set_u32("test_u32", 777U);
	set_value("test_i32", KFSW_PARAM_I32, &negative, sizeof(negative));
	uint32_t hex = 0xA5A5A5A5U;

	set_value("test_hex", KFSW_PARAM_X32, &hex, sizeof(hex));

	set_u32("m_same", 1001U);
	set_u32("m_moved", 1002U);
	set_u32("m_removed", 1003U);
	set_u32("m_old_name", 1004U);
	set_u32("m_signed", 1005U);
	set_u32("m_validated", 50U);
	set_u32("m_unpersisted", 1010U);
	set_u32("m_owner", 1011U);
	set_u32("m_read_only", 1012U);
	set_u32("m_hex", 0xDEADBEEFU);
	set_value("m_data", KFSW_PARAM_DATA, data, sizeof(data));
	set_value("m_str_fit", KFSW_PARAM_STRING, "short", sizeof("short"));
	set_value("m_str_long", KFSW_PARAM_STRING, "much-too-long", sizeof("much-too-long"));

	zassert_ok(kfsw_param_persist_save());

	zassert_ok(fs_stat(SNAPSHOT_PATH, &entry));
	zassert_true(entry.size <= sizeof(bytes));
	fs_file_t_init(&file);
	zassert_ok(fs_open(&file, SNAPSHOT_PATH, FS_O_READ));
	zassert_equal(fs_read(&file, bytes, entry.size), (ssize_t)entry.size);
	zassert_ok(fs_close(&file));

	printk("@FIXTURE size=%u\n", (unsigned int)entry.size);
	for (size_t start = 0U; start < entry.size; start += 32U) {
		size_t end = MIN(start + 32U, (size_t)entry.size);
		size_t used = 0U;

		for (size_t index = start; index < end; index++) {
			used += snprintf(&line[used], sizeof(line) - used, "%02x", bytes[index]);
		}
		printk("@FIXTURE %s\n", line);
	}
	printk("@FIXTURE end\n");
}

ZTEST_SUITE(v1_2_3_writer, NULL, NULL, NULL, NULL, NULL);
