#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/kvss/nvs.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>
#include <zephyr/ztest.h>

#include <kfsw/platform/boot_store.h>

static int mount_error;
static unsigned int mount_calls;
static unsigned int flatten_calls;
static bool bad_crc;
static int read_error;
static int write_result = -1;
static int corrupt_field = -1;
static ssize_t record_length = 8;

static struct nvs_fs *mounted;

int __real_nvs_mount(struct nvs_fs *fs);
int __wrap_nvs_mount(struct nvs_fs *fs)
{
	mounted = fs;
	mount_calls++;
	return mount_error != 0 ? mount_error : __real_nvs_mount(fs);
}

int __real_flash_area_flatten(const struct flash_area *area, off_t offset, size_t size);
int __wrap_flash_area_flatten(const struct flash_area *area, off_t offset, size_t size)
{
	flatten_calls++;
	return __real_flash_area_flatten(area, offset, size);
}

ssize_t __real_nvs_read(struct nvs_fs *fs, uint16_t id, void *data, size_t size);
ssize_t __wrap_nvs_read(struct nvs_fs *fs, uint16_t id, void *data, size_t size)
{
	uint8_t *record = data;
	ssize_t result = __real_nvs_read(fs, id, data, size);

	if (id != 2U) {
		return result;
	}
	if (read_error != 0) {
		return read_error;
	}
	if (result == 8) {
		if (corrupt_field >= 0) {
			record[corrupt_field] = 2U;
			sys_put_le32(crc32_ieee(record, 4U), &record[4]);
		}
		if (bad_crc) {
			record[4] ^= 1U;
		}
		return record_length;
	}
	return result;
}

ssize_t __real_nvs_write(struct nvs_fs *fs, uint16_t id, const void *data, size_t size);
ssize_t __wrap_nvs_write(struct nvs_fs *fs, uint16_t id, const void *data, size_t size)
{
	if (id == 2U && write_result != -1) {
		return write_result;
	}
	return __real_nvs_write(fs, id, data, size);
}

ZTEST(boot_store, test_mount_refusal_and_guard_records)
{
	uint8_t left = UINT8_MAX;
	uint8_t maximum = UINT8_MAX;
	bool pending = false;

	zassert_equal(kfsw_boot_store_read(&left, &maximum), -ENODEV);
	zassert_equal(kfsw_boot_store_write(3U, 3U), -ENODEV);
	zassert_equal(kfsw_boot_store_read_golden_pending(&pending), -ENODEV);
	zassert_equal(kfsw_boot_store_write_golden_pending(true), -ENODEV);

	mount_error = -EDEADLK;
	zassert_equal(kfsw_boot_store_open(), -EDEADLK);
	zassert_equal(mount_calls, 1U);
	mount_error = -ESPIPE;
	zassert_equal(kfsw_boot_store_open(), -ESPIPE);
	zassert_equal(mount_calls, 2U);
	zassert_equal(flatten_calls, 0U);
	mount_error = 0;
	zassert_ok(kfsw_boot_store_open());
	zassert_equal(kfsw_boot_store_read(&left, &maximum), -ENOENT);
	zassert_equal(kfsw_boot_store_read_golden_pending(&pending), -ENOENT);

	zassert_ok(kfsw_boot_store_write(2U, 5U));
	zassert_ok(kfsw_boot_store_write_golden_pending(true));
	zassert_ok(kfsw_boot_store_write_golden_pending(true));
	zassert_ok(kfsw_boot_store_read_golden_pending(&pending));
	zassert_true(pending);
	zassert_ok(kfsw_boot_store_write_golden_pending(false));
	zassert_ok(kfsw_boot_store_read_golden_pending(&pending));
	zassert_false(pending);
	zassert_ok(kfsw_boot_store_read(&left, &maximum));
	zassert_equal(left, 2U);
	zassert_equal(maximum, 5U);

	for (corrupt_field = 0; corrupt_field < 4; corrupt_field++) {
		zassert_equal(kfsw_boot_store_read_golden_pending(&pending), -EBADMSG, "field %d",
			      corrupt_field);
	}
	corrupt_field = -1;
	bad_crc = true;
	zassert_equal(kfsw_boot_store_read_golden_pending(&pending), -EBADMSG);
	bad_crc = false;
	const ssize_t lengths[] = {0, 1, 7, 9};

	for (size_t i = 0; i < ARRAY_SIZE(lengths); i++) {
		record_length = lengths[i];
		zassert_equal(kfsw_boot_store_read_golden_pending(&pending), -EBADMSG);
	}
	record_length = 8;
	read_error = -EIO;
	zassert_equal(kfsw_boot_store_read_golden_pending(&pending), -EIO);
	read_error = 0;
	write_result = -EIO;
	zassert_equal(kfsw_boot_store_write_golden_pending(true), -EIO);
	write_result = 4;
	zassert_equal(kfsw_boot_store_write_golden_pending(true), -EIO);
	write_result = -1;
	zassert_ok(kfsw_boot_store_write_golden_pending(true));
	zassert_ok(kfsw_boot_store_open());
	zassert_equal(mount_calls, 3U);
	zassert_ok(kfsw_boot_store_read_golden_pending(&pending));
	zassert_true(pending);
}

/* A budget record as written at reset, with a valid or damaged CRC. */
static void write_budget_raw(uint8_t left, uint8_t maximum, bool damaged)
{
	uint8_t record[8] = {'B', 1U, left, maximum};

	sys_put_le32(crc32_ieee(record, 4U) ^ (damaged ? 1U : 0U), &record[4]);
	zassert_equal(__real_nvs_write(mounted, 1U, record, sizeof(record)), sizeof(record));
}

/* B204: a damaged newest record continues from the last good one in history. */
ZTEST(boot_store, test_with_history_a_damaged_budget_record_continues)
{
	uint8_t left = UINT8_MAX;
	uint8_t maximum = UINT8_MAX;

	zassert_ok(kfsw_boot_store_open());
	zassert_not_null(mounted);

	zassert_ok(kfsw_boot_store_write(3U, 5U));
	zassert_ok(kfsw_boot_store_write(2U, 5U));
	write_budget_raw(5U, 5U, true);
	zassert_ok(kfsw_boot_store_read(&left, &maximum));
	zassert_equal(left, 2U, "the damaged record granted a fresh budget");
	zassert_equal(maximum, 5U);

	/* A CRC-valid record that makes no sense is passed over the same way. */
	write_budget_raw(9U, 5U, false);
	zassert_ok(kfsw_boot_store_read(&left, &maximum));
	zassert_equal(left, 2U);

	/* A good write is read back again. */
	zassert_ok(kfsw_boot_store_write(1U, 5U));
	zassert_ok(kfsw_boot_store_read(&left, &maximum));
	zassert_equal(left, 1U);

	/* Nothing good left in the kept history: the caller restarts from max. */
	/* Distinct bytes each time: NVS does not store an identical write. */
	for (unsigned int i = 0U; i <= CONFIG_KFSW_BOOT_STORE_HISTORY_MAX; i++) {
		write_budget_raw((uint8_t)(i % 6U), 5U, true);
	}
	zassert_equal(kfsw_boot_store_read(&left, &maximum), -EBADMSG);
}

ZTEST_SUITE(boot_store, NULL, NULL, NULL, NULL, NULL);
