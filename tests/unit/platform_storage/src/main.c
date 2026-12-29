#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/devicetree.h>
#include <zephyr/fs/fs.h>
#include <zephyr/fs/littlefs.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/ztest.h>

#include <kfsw/platform/storage.h>

#define STORAGE_PARTITION_NODE DT_CHOSEN(kfsw_storage_partition)
#define STORAGE_PARTITION_ID DT_FIXED_PARTITION_ID(STORAGE_PARTITION_NODE)
#define STORAGE_TEST_PATH KFSW_STORAGE_MOUNT_POINT "/unit-test"

#define PAGE_SIZE 4096U
#define NO_PAGE UINT32_MAX
#define EVERY_PAGE (UINT32_MAX - 1U)

int __real_flash_area_write(const struct flash_area *area, off_t offset, const void *data,
			    size_t size);

/* Writes let through before one is refused; negative refuses none. */
static int writes_before_refusal = -1;
static uint32_t bad_page = NO_PAGE;
static unsigned int refused;

/* A flash cell that cannot be programmed answers -EIO, as the STM32 driver does. */
int __wrap_flash_area_write(const struct flash_area *area, off_t offset, const void *data,
			    size_t size)
{
	bool refuse = (bad_page == EVERY_PAGE) || ((uint32_t)offset / PAGE_SIZE == bad_page);

	if (writes_before_refusal >= 0) {
		refuse = refuse || (writes_before_refusal == 0);
		writes_before_refusal--;
	}
	if (refuse) {
		refused++;
		return -EIO;
	}
	return __real_flash_area_write(area, offset, data, size);
}

static void erase_storage_partition(void)
{
	const struct flash_area *area;
	int result;

	result = flash_area_open(STORAGE_PARTITION_ID, &area);
	zassert_ok(result, "failed to open storage partition");
	result = flash_area_flatten(area, 0, area->fa_size);
	flash_area_close(area);
	zassert_ok(result, "failed to erase storage partition");
}

static void *storage_setup(void)
{
	erase_storage_partition();
	zassert_ok(kfsw_storage_init(), "storage init failed");
	zassert_ok(kfsw_storage_mount(), "first-boot storage mount failed");
	return NULL;
}

ZTEST(platform_storage, test_basic_file_operation)
{
	static const char expected[] = "K-FSW storage unit test";
	struct fs_file_t file;
	char actual[sizeof(expected)] = {0};
	ssize_t result;

	fs_file_t_init(&file);
	zassert_ok(fs_open(&file, STORAGE_TEST_PATH, FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC),
		   "file create failed");
	result = fs_write(&file, expected, sizeof(expected));
	zassert_equal(result, sizeof(expected), "file write failed");
	zassert_ok(fs_close(&file), "file close after write failed");

	fs_file_t_init(&file);
	zassert_ok(fs_open(&file, STORAGE_TEST_PATH, FS_O_READ), "file reopen failed");
	result = fs_read(&file, actual, sizeof(actual));
	zassert_equal(result, sizeof(actual), "file read failed");
	zassert_mem_equal(actual, expected, sizeof(expected), "file content mismatch");
	zassert_ok(fs_close(&file), "file close after read failed");
	zassert_ok(fs_unlink(STORAGE_TEST_PATH), "file delete failed");
}

ZTEST(platform_storage, test_corrupt_non_erased_media_is_not_formatted)
{
	const struct flash_area *area;
	uint8_t corrupt_byte = 0U;
	uint8_t actual_byte = UINT8_MAX;
	int result;

	zassert_ok(kfsw_storage_unmount(), "storage unmount failed");
	erase_storage_partition();

	zassert_ok(flash_area_open(STORAGE_PARTITION_ID, &area), "partition open failed");
	zassert_ok(flash_area_write(area, 0, &corrupt_byte, sizeof(corrupt_byte)),
		   "corrupt marker write failed");
	flash_area_close(area);

	result = kfsw_storage_mount();
	zassert_equal(result, -EFAULT, "corrupt media was not rejected");
	zassert_false(kfsw_storage_is_ready(), "corrupt media reported ready");

	zassert_ok(flash_area_open(STORAGE_PARTITION_ID, &area), "partition reopen failed");
	zassert_ok(flash_area_read(area, 0, &actual_byte, sizeof(actual_byte)),
		   "corrupt marker read failed");
	flash_area_close(area);
	zassert_equal(actual_byte, corrupt_byte, "corrupt media was automatically formatted");

	erase_storage_partition();
	zassert_ok(kfsw_storage_mount(), "storage recovery mount failed");
}

ZTEST(platform_storage, test_info_and_invalid_argument)
{
	struct kfsw_storage_info info;

	zassert_equal(kfsw_storage_get_info(NULL), -EINVAL, "NULL info was accepted");
	zassert_ok(kfsw_storage_get_info(&info), "storage info failed");
	zassert_true(info.ready, "storage info did not report ready");
	zassert_equal(strcmp(info.filesystem, "LittleFS"), 0, "wrong filesystem");
	zassert_equal(strcmp(info.mount_point, KFSW_STORAGE_MOUNT_POINT), 0, "wrong mount point");
	zassert_not_null(info.backend, "missing backend name");
	zassert_true(info.total_bytes > 0U, "total capacity was not reported");
	zassert_true(info.free_bytes > 0U, "free capacity was not reported");
	zassert_true(info.free_bytes <= info.total_bytes, "free capacity exceeds total");
}

ZTEST(platform_storage, test_lifecycle_is_idempotent)
{
	zassert_ok(kfsw_storage_init(), "repeated init failed");
	zassert_ok(kfsw_storage_mount(), "repeated mount failed");
	zassert_true(kfsw_storage_is_ready(), "storage is not ready");
}

ZTEST(platform_storage, test_unmounted_state_is_reported)
{
	struct kfsw_storage_info info;

	zassert_ok(kfsw_storage_unmount(), "storage unmount failed");
	zassert_ok(kfsw_storage_unmount(), "repeated unmount failed");
	zassert_false(kfsw_storage_is_ready(), "unmounted storage reported ready");
	zassert_ok(kfsw_storage_get_info(&info), "unmounted storage info failed");
	zassert_false(info.ready, "unmounted info reported ready");
	zassert_equal(info.total_bytes, 0U, "unmounted total capacity is nonzero");
	zassert_equal(info.free_bytes, 0U, "unmounted free capacity is nonzero");
	zassert_ok(kfsw_storage_mount(), "remount failed");
}

FS_LITTLEFS_DECLARE_CUSTOM_CONFIG(stale_littlefs, 4, 512, 512, 512, 8);

/* A file left on the RAM disk before the mount, as SRAM2 keeps one across a reset. */
static void leave_stale_file(void)
{
	struct fs_mount_t stale = {
		.type = FS_LITTLEFS,
		.fs_data = &stale_littlefs,
		.storage_dev = (void *)"TMP",
		.mnt_point = "/stale",
		.flags = FS_MOUNT_FLAG_USE_DISK_ACCESS,
	};
	struct fs_file_t file;

	zassert_ok(fs_mount(&stale));
	fs_file_t_init(&file);
	zassert_ok(fs_open(&file, "/stale/left.bin", FS_O_CREATE | FS_O_WRITE));
	zassert_equal(fs_write(&file, "x", 1U), 1);
	zassert_ok(fs_close(&file));
	zassert_ok(fs_unmount(&stale));
}

ZTEST(platform_storage, test_tmp_starts_empty)
{
	struct kfsw_storage_info info;
	struct fs_dirent entry;

	leave_stale_file();
	zassert_ok(kfsw_storage_tmp_mount());
	zassert_equal(fs_stat(KFSW_STORAGE_TMP_MOUNT_POINT "/left.bin", &entry), -ENOENT);

	zassert_ok(fs_mkdir(KFSW_STORAGE_TMP_MOUNT_POINT "/kept"));
	zassert_ok(kfsw_storage_tmp_mount(), "a second call while mounted is harmless");
	zassert_ok(fs_stat(KFSW_STORAGE_TMP_MOUNT_POINT "/kept", &entry));

	zassert_ok(kfsw_storage_get_tmp_info(&info));
	zassert_true(info.ready);
	zassert_str_equal(info.mount_point, KFSW_STORAGE_TMP_MOUNT_POINT);
	zassert_equal(info.total_bytes, 32U * 1024U);
	zassert_true((info.free_bytes > 0U) && (info.free_bytes < info.total_bytes));
}

static int save(uint8_t fill)
{
	uint8_t data[300];
	struct fs_file_t file;
	int result;
	int closed;

	memset(data, fill, sizeof(data));
	fs_file_t_init(&file);
	result = fs_open(&file, STORAGE_TEST_PATH ".tmp", FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC);
	if (result != 0) {
		return result;
	}
	result = (int)fs_write(&file, data, sizeof(data));
	closed = fs_close(&file);
	if (result < 0) {
		return result;
	}
	return (closed != 0) ? closed : fs_rename(STORAGE_TEST_PATH ".tmp", STORAGE_TEST_PATH);
}

static void check_saved(uint8_t fill)
{
	uint8_t data[300];
	struct fs_file_t file;

	fs_file_t_init(&file);
	zassert_ok(fs_open(&file, STORAGE_TEST_PATH, FS_O_READ));
	zassert_equal(fs_read(&file, data, sizeof(data)), sizeof(data));
	zassert_ok(fs_close(&file));
	for (size_t index = 0U; index < sizeof(data); index++) {
		zassert_equal(data[index], fill, "byte %zu", index);
	}
}

static void remount(void)
{
	zassert_ok(kfsw_storage_unmount());
	zassert_ok(kfsw_storage_mount());
}

ZTEST(platform_storage, test_one_refused_write_loses_nothing)
{
	bool reached = true;

	zassert_ok(save(0U));
	for (int position = 0; reached; position++) {
		uint8_t fill = (uint8_t)(position + 1);

		zassert_true(position < 200, "a save never ends");
		refused = 0U;
		writes_before_refusal = position;
		zassert_ok(save(fill), "refused write %d", position);
		reached = (refused != 0U);
		writes_before_refusal = -1;
		check_saved(fill);
		remount();
		check_saved(fill);
	}
}

ZTEST(platform_storage, test_a_page_that_takes_no_writes_is_left_out)
{
	unsigned int met = 0U;

	/* Pages 0 and 1 hold the root directory, which littlefs cannot move. */
	for (uint32_t page = 2U; page < 8U; page++) {
		bad_page = page;
		refused = 0U;
		for (uint8_t fill = 1U; fill < 40U; fill++) {
			zassert_ok(save(fill), "page %u", page);
			check_saved(fill);
		}
		met += refused;
		bad_page = NO_PAGE;
		remount();
		check_saved(39U);
	}
	zassert_true(met > 0U, "no write ever met the bad page");
}

ZTEST(platform_storage, test_flash_that_takes_no_writes_is_an_error_not_a_crash)
{
	zassert_ok(save(7U));
	bad_page = EVERY_PAGE;
	for (int attempt = 0; attempt < 5; attempt++) {
		zassert_true(save(8U) < 0);
	}
	bad_page = NO_PAGE;
	remount();
	check_saved(7U);
	zassert_ok(save(9U));
	check_saved(9U);
}

/* One failure must not leave the next test with refused writes. */
static void accept_writes(void *fixture)
{
	ARG_UNUSED(fixture);

	writes_before_refusal = -1;
	bad_page = NO_PAGE;
	refused = 0U;
}

ZTEST_SUITE(platform_storage, NULL, storage_setup, accept_writes, accept_writes, NULL);
