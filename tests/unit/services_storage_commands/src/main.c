#include <errno.h>
#include <string.h>

#include <zephyr/devicetree.h>
#include <zephyr/fs/fs.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include <kfsw/platform/storage.h>
#include <kfsw/services/command.h>
#include <kfsw/services/ftp.h>
#include <kfsw/services/hk.h>
#include <kfsw/services/parameter.h>
#include <kfsw/services/storage_commands.h>

#define STORAGE_ID DT_FIXED_PARTITION_ID(DT_CHOSEN(kfsw_storage_partition))
#define TEST_TABLE 30U
#define SAVED_PATH KFSW_STORAGE_MOUNT_POINT "/params/parameters.dat"
#define FILE_PATH KFSW_STORAGE_MOUNT_POINT "/kept.txt"

static uint32_t setting = 1U;
static bool transfer_running;

static const struct kfsw_param_definition definitions[] = {
	{
		.type = KFSW_PARAM_U32,
		.flags = KFSW_PARAM_FLAG_PERSISTENT,
		.name = "setting",
		.value = &setting,
	},
};

static const struct kfsw_param_definition_set parameters = {
	.table = TEST_TABLE,
	.name = "storagecmd",
	.definitions = definitions,
	.count = ARRAY_SIZE(definitions),
};

int __real_kfsw_ftp_get_stats(struct kfsw_ftp_stats *stats);
int __wrap_kfsw_ftp_get_stats(struct kfsw_ftp_stats *stats)
{
	int result = __real_kfsw_ftp_get_stats(stats);

	stats->busy = transfer_running;
	return result;
}

/* As another node sends it, on any link. */
static int send(uint16_t id, const char *pin, struct kfsw_command_result *result)
{
	static const struct kfsw_command_source ground = {
		.node = 19U, .via_csp = true, .interface = "KISS"};
	const struct kfsw_command_arg arg = {.type = KFSW_COMMAND_TYPE_TEXT, .value.text = pin};

	return kfsw_command_invoke_id(id, &arg, (pin != NULL) ? 1U : 0U, &ground, result);
}

static bool exists(const char *path)
{
	struct fs_dirent entry;

	return fs_stat(path, &entry) == 0;
}

static void open_file(struct fs_file_t *file)
{
	fs_file_t_init(file);
	zassert_ok(fs_open(file, FILE_PATH, FS_O_CREATE | FS_O_WRITE));
}

static void write_file(void)
{
	struct fs_file_t file;

	open_file(&file);
	zassert_equal(fs_write(&file, "kept", 4U), 4);
	zassert_ok(fs_close(&file));
}

static void check_busy(const char *detail)
{
	struct kfsw_command_result result;

	/* The registry keeps -EBUSY for a command that did not start; the reply says busy. */
	zassert_equal(send(KFSW_COMMAND_ID_STORAGE_FORMAT, CONFIG_KFSW_NODE_PIN, &result), -EIO);
	zassert_equal(result.status, KFSW_COMMAND_BUSY);
	zassert_str_equal(result.detail, detail);
	zassert_true(kfsw_storage_is_ready());
	zassert_true(exists(FILE_PATH), "a refused format deleted a file");
}

static void check_formatted(void)
{
	struct kfsw_command_result result;

	zassert_ok(send(KFSW_COMMAND_ID_STORAGE_FORMAT, CONFIG_KFSW_NODE_PIN, &result));
	zassert_equal(result.status, KFSW_COMMAND_OK);
	zassert_true(kfsw_storage_is_ready());
	zassert_false(exists(FILE_PATH));
	zassert_true(exists(KFSW_FTP_STORAGE_ROOT "/build"), "no file can be uploaded");
	/* Usable now, and still a sound filesystem at the next boot. */
	write_file();
	zassert_ok(kfsw_storage_unmount());
	zassert_ok(kfsw_storage_mount());
	zassert_true(exists(FILE_PATH));
}

static void *setup(void)
{
	static const struct kfsw_param_definition_set *const parameter_sets[] = {&parameters};
	static const struct kfsw_command_definition_set *const command_sets[] = {
		&kfsw_storage_command_definitions};

	zassert_ok(kfsw_storage_init());
	zassert_ok(kfsw_storage_mount());
	zassert_ok(kfsw_param_init(parameter_sets, ARRAY_SIZE(parameter_sets)));
	zassert_ok(kfsw_hk_init());
	zassert_ok(kfsw_command_init(command_sets, ARRAY_SIZE(command_sets)));
	return NULL;
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	transfer_running = false;
	setting = 7U;
	zassert_ok(kfsw_storage_mount());
	zassert_ok(kfsw_param_persist_save());
	write_file();
}

ZTEST(storage_commands, test_a_wrong_or_missing_pin_changes_nothing)
{
	static const uint16_t ids[] = {KFSW_COMMAND_ID_STORAGE_FORMAT, KFSW_COMMAND_ID_PARAM_CLEAR};
	struct kfsw_command_result result;

	for (size_t index = 0U; index < ARRAY_SIZE(ids); index++) {
		zassert_equal(send(ids[index], "4321", &result), -EACCES);
		zassert_equal(result.status, KFSW_COMMAND_DENIED);
		zassert_not_equal(send(ids[index], "", &result), 0);
		zassert_not_equal(send(ids[index], NULL, &result), 0);
		zassert_equal(result.status, KFSW_COMMAND_INVALID_ARGUMENT);
	}
	zassert_true(exists(FILE_PATH));
	zassert_true(exists(SAVED_PATH));
}

ZTEST(storage_commands, test_verify_reads_storage_without_mutating_ram)
{
	struct kfsw_command_result result;

	zassert_ok(send(KFSW_COMMAND_ID_PARAM_VERIFY, "setting", &result));
	zassert_str_equal(result.detail, "snapshot=matches");
	setting = 9U;
	zassert_not_equal(send(KFSW_COMMAND_ID_PARAM_VERIFY, "setting", &result), 0);
	zassert_equal(result.status, KFSW_COMMAND_FAILED);
	zassert_equal(setting, 9U);
	zassert_ok(kfsw_param_persist_load());
	zassert_equal(setting, 7U);
	zassert_ok(kfsw_param_persist_clear());
	zassert_not_equal(send(KFSW_COMMAND_ID_PARAM_VERIFY, "setting", &result), 0);
	zassert_false(exists(SAVED_PATH));
}

ZTEST(storage_commands, test_param_clear_deletes_the_file_and_keeps_ram)
{
	struct kfsw_command_result result;

	zassert_ok(send(KFSW_COMMAND_ID_PARAM_CLEAR, CONFIG_KFSW_NODE_PIN, &result));
	zassert_equal(result.status, KFSW_COMMAND_OK);
	zassert_false(exists(SAVED_PATH));
	zassert_equal(setting, 7U);
	zassert_true(exists(FILE_PATH));
}

ZTEST(storage_commands, test_format_empties_a_mounted_filesystem)
{
	check_formatted();
	zassert_false(exists(SAVED_PATH));
	zassert_equal(setting, 7U);
	zassert_ok(kfsw_param_persist_save());
	zassert_true(exists(SAVED_PATH));
}

ZTEST(storage_commands, test_format_is_refused_while_the_files_are_in_use)
{
	const struct kfsw_hk_entry entry = {.node = KFSW_HK_NODE_LOCAL,
					    .param_id = KFSW_PARAM_ID(TEST_TABLE, 0x00)};
	struct fs_file_t file;

	transfer_running = true;
	check_busy("a file transfer is running");
	transfer_running = false;

	open_file(&file);
	check_busy("a file is open");
	zassert_equal(kfsw_storage_format(), -EBUSY);
	zassert_ok(fs_close(&file));

	zassert_ok(kfsw_hk_define(0U, &entry, 1U));
	zassert_ok(kfsw_hk_set_store(0U, CONFIG_KFSW_HK_STORE_FLOOR_MS));
	check_busy("an HK report is being stored");
	zassert_ok(kfsw_hk_clear_store(0U));
	check_formatted();
}

ZTEST(storage_commands, test_format_repairs_a_filesystem_that_does_not_mount)
{
	const struct flash_area *area;
	uint8_t damage[256] = {0};

	zassert_ok(kfsw_storage_unmount());
	zassert_ok(flash_area_open(STORAGE_ID, &area));
	/* Both copies of the superblock are gone; the rest is not blank. */
	zassert_ok(flash_area_flatten(area, 0, area->fa_size));
	for (off_t offset = 0; offset < 16384; offset += sizeof(damage)) {
		zassert_ok(flash_area_write(area, offset, damage, sizeof(damage)));
	}
	flash_area_close(area);
	zassert_equal(kfsw_storage_mount(), -EFAULT);
	zassert_false(kfsw_storage_is_ready());

	check_formatted();
}

ZTEST_SUITE(storage_commands, NULL, setup, before, NULL, NULL);
