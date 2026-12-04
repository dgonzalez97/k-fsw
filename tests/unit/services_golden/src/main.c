#include <errno.h>
#include <zephyr/ztest.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/kvss/nvs.h>
#include <zephyr/sys/byteorder.h>
#include <bootutil/image.h>
#include <kfsw/services/golden.h>
#include <kfsw/services/boot_budget.h>

static bool fail_write;
ssize_t __real_nvs_write(struct nvs_fs *fs, uint16_t id, const void *data, size_t size);
ssize_t __wrap_nvs_write(struct nvs_fs *fs, uint16_t id, const void *data, size_t size)
{
	return fail_write ? -EIO : __real_nvs_write(fs, id, data, size);
}

ZTEST(golden, test_present_enter_and_store_failure)
{
	const struct flash_area *area;
	uint8_t header[8] = {0};
	uint8_t left, maximum;
	zassert_ok(flash_area_open(DT_FIXED_PARTITION_ID(DT_CHOSEN(kfsw_golden_partition)), &area));
	zassert_ok(flash_area_flatten(area, 0U, area->fa_size));
	zassert_false(kfsw_golden_present());
	sys_put_le32(IMAGE_MAGIC, header);
	zassert_ok(flash_area_write(area, 0U, header, sizeof(header)));
	zassert_true(kfsw_golden_present());
	flash_area_close(area);
	zassert_ok(kfsw_boot_budget_refill());
	fail_write = true;
	zassert_equal(kfsw_golden_enter(), -EIO);
	kfsw_boot_budget_get(&left, &maximum);
	zassert_equal(left, maximum);
	fail_write = false;
	zassert_ok(kfsw_golden_enter());
	kfsw_boot_budget_get(&left, &maximum);
	zassert_equal(left, 0U);
	zassert_ok(kfsw_golden_enter());
	kfsw_boot_budget_get(&left, &maximum);
	zassert_equal(left, 0U);
}
ZTEST_SUITE(golden, NULL, NULL, NULL, NULL, NULL);
