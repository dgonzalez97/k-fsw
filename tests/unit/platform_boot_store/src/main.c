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

ZTEST(boot_store, test_mount_refusal_and_entry_upgrade)
{
	uint8_t left, maximum;
	struct kfsw_boot_entry entry = {.last_image = KFSW_BOOT_PRIMARY};
	uint8_t legacy[8] = {'G', 1U, 1U, 0U};

	zassert_equal(kfsw_boot_store_read(&left, &maximum), -ENODEV);
	zassert_equal(kfsw_boot_store_write(3U, 3U), -ENODEV);
	zassert_equal(kfsw_boot_store_read_entry(&entry), -ENODEV);
	zassert_equal(kfsw_boot_store_write_entry(&entry), -ENODEV);
	mount_error = -EDEADLK;
	zassert_equal(kfsw_boot_store_open(), -EDEADLK);
	mount_error = -ESPIPE;
	zassert_equal(kfsw_boot_store_open(), -ESPIPE);
	zassert_equal(flatten_calls, 0U);
	mount_error = 0;
	zassert_ok(kfsw_boot_store_open());
	zassert_equal(kfsw_boot_store_read(&left, &maximum), -ENOENT);
	for (uint8_t pending = 0U; pending <= 1U; pending++) {
		legacy[2] = pending;
		sys_put_le32(crc32_ieee(legacy, 4U), &legacy[4]);
		zassert_equal(nvs_write(mounted, 2U, legacy, sizeof(legacy)), sizeof(legacy));
		zassert_equal(kfsw_boot_store_read_entry(&entry), -ENOENT,
			      "B007 guard must never become entry evidence");
	}
	entry = (struct kfsw_boot_entry){KFSW_BOOT_GOLDEN, KFSW_BOOT_REASON_BUDGET, 256U};
	zassert_ok(kfsw_boot_store_write_entry(&entry));
	off_t unchanged = mounted->ate_wra;
	zassert_ok(kfsw_boot_store_write_entry(&entry));
	zassert_equal(mounted->ate_wra, unchanged, "identical evidence wears no flash");
	entry = (struct kfsw_boot_entry){0};
	zassert_ok(kfsw_boot_store_read_entry(&entry));
	zassert_equal(entry.last_image, KFSW_BOOT_GOLDEN);
	zassert_equal(entry.reason, KFSW_BOOT_REASON_BUDGET);
	zassert_equal(entry.entries, 256U);
	uint8_t damaged[10] = {'G', 2U, 0U, 0U};
	zassert_equal(nvs_write(mounted, 3U, damaged, 5U), 5,
		      "interrupted record represented by a short NVS value");
	zassert_ok(kfsw_boot_store_read_entry(&entry));
	zassert_equal(entry.entries, 256U);
	for (uint16_t i = 0; i <= CONFIG_KFSW_BOOT_STORE_HISTORY_MAX; i++) {
		/* The short record above already took one place in the history. */
		if (i < CONFIG_KFSW_BOOT_STORE_HISTORY_MAX) {
			zassert_ok(kfsw_boot_store_read_entry(&entry));
		}
		damaged[4] = (uint8_t)i;
		zassert_equal(nvs_write(mounted, 3U, damaged, sizeof(damaged)), sizeof(damaged));
	}
	zassert_equal(kfsw_boot_store_read_entry(&entry), -EBADMSG);
	zassert_ok(kfsw_boot_store_open());
	zassert_equal(mount_calls, 3U);
}

/* A budget record as written at reset, with a valid or damaged CRC. */
static void write_budget_raw(uint8_t left, uint8_t maximum, bool damaged)
{
	uint8_t record[8] = {'B', 1U, left, maximum};

	sys_put_le32(crc32_ieee(record, 4U) ^ (damaged ? 1U : 0U), &record[4]);
	zassert_equal(nvs_write(mounted, 1U, record, sizeof(record)), sizeof(record));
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
		zassert_ok(kfsw_boot_store_read(&left, &maximum), "lost after %u", i);
		zassert_equal(left, 1U);
		write_budget_raw((uint8_t)(i % 6U), 5U, true);
	}
	zassert_equal(kfsw_boot_store_read(&left, &maximum), -EBADMSG);
}

/* A good CRC proves the bytes, not their meaning: another layout must not be used. */
ZTEST(boot_store, test_with_valid_crc_a_foreign_record_is_passed_over)
{
	const uint8_t budgets[][4] = {
		{'X', 1U, 5U, 5U}, {'B', 2U, 5U, 5U}, {'B', 1U, 4U, 4U}, {'B', 1U, 0U, 0U}};
	const uint8_t entries[][4] = {{'X', 2U, KFSW_BOOT_PRIMARY, 0U},
				      {'G', 3U, KFSW_BOOT_PRIMARY, 0U},
				      {'G', 2U, KFSW_BOOT_GOLDEN + 1U, 0U},
				      {'G', 2U, 0U, KFSW_BOOT_REASON_PRIMARY_INVALID + 1U}};
	struct kfsw_boot_entry entry = {KFSW_BOOT_GOLDEN, KFSW_BOOT_REASON_BUDGET, 7U};
	uint8_t record[12] = {0};
	uint8_t left;
	uint8_t maximum;

	zassert_ok(kfsw_boot_store_open());
	for (size_t i = 0U; i < ARRAY_SIZE(budgets); i++) {
		zassert_ok(kfsw_boot_store_write(2U, 5U));
		memcpy(record, budgets[i], 4U);
		sys_put_le32(crc32_ieee(record, 4U), &record[4]);
		zassert_equal(nvs_write(mounted, 1U, record, 8U), 8);
		zassert_ok(kfsw_boot_store_read(&left, &maximum));
		zassert_true(left == 2U && maximum == 5U, "budget record %zu was used", i);
	}
	zassert_ok(kfsw_boot_store_write(2U, 5U));
	memcpy(record, (uint8_t[]){'B', 1U, 5U, 5U}, 4U);
	sys_put_le32(crc32_ieee(record, 4U), &record[4]);
	zassert_equal(nvs_write(mounted, 1U, record, 9U), 9);
	zassert_ok(kfsw_boot_store_read(&left, &maximum));
	zassert_equal(left, 2U, "a longer record was used");

	for (size_t i = 0U; i < ARRAY_SIZE(entries); i++) {
		zassert_ok(kfsw_boot_store_write_entry(&entry));
		memcpy(record, entries[i], 4U);
		sys_put_le16(99U, &record[4]);
		sys_put_le32(crc32_ieee(record, 6U), &record[6]);
		zassert_equal(nvs_write(mounted, 3U, record, 10U), 10);
		zassert_ok(kfsw_boot_store_read_entry(&entry));
		zassert_equal(entry.entries, 7U, "entry record %zu was used", i);
	}
}

ZTEST_SUITE(boot_store, NULL, NULL, NULL, NULL, NULL);
