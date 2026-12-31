#include <errno.h>
#include <string.h>

#include <zephyr/drivers/flash.h>
#include <zephyr/drivers/flash/flash_simulator.h>
#include <zephyr/kvss/nvs.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>
#include <zephyr/ztest.h>

#define ROTATION_NODE DT_NODELABEL(test_rotation)
#define ROTATION_PAGE_SIZE (DT_REG_SIZE(ROTATION_NODE) / 2U)
#define BUDGET_ID 1U
#define ENTRY_ID 3U

/* Keep these mounts independent of the platform singleton and its mount spy. */
int __real_nvs_mount(struct nvs_fs *fs);

static off_t close_offset;
static unsigned int refusals;
static uint8_t before[2U * ROTATION_PAGE_SIZE];
static uint8_t after[2U * ROTATION_PAGE_SIZE];

static int refuse_close(const struct device *dev, off_t offset, uint8_t byte)
{
	ARG_UNUSED(dev);
	if (offset == close_offset && refusals == 0U) {
		refusals++;
		return -EIO; /* Reject the first byte, leaving the entire close slot erased. */
	}
	return byte;
}

static const struct flash_simulator_cb callbacks = {.write_byte = refuse_close};

static void check_close_refusal(bool automatic)
{
	const struct flash_area *area;
	uint8_t budget[8] = {'B', 1U, 2U, 5U};
	uint8_t entry[10] = {'G', 2U, 0U, 0U, 7U, 0U};
	uint8_t readback[sizeof(entry)] = {0};

	zassert_ok(flash_area_open(DT_FIXED_PARTITION_ID(ROTATION_NODE), &area));
	struct nvs_fs fs = {
		.flash_device = flash_area_get_device(area),
		.offset = area->fa_off,
		.sector_size = ROTATION_PAGE_SIZE,
		.sector_count = 2U,
	};
	flash_area_close(area);
	struct nvs_fs remounted = fs;

	zassert_ok(flash_flatten(fs.flash_device, fs.offset, sizeof(before)));
	zassert_ok(__real_nvs_mount(&fs));
	sys_put_le32(crc32_ieee(budget, 4U), &budget[4]);
	sys_put_le32(crc32_ieee(entry, 6U), &entry[6]);
	zassert_equal(nvs_write(&fs, BUDGET_ID, budget, sizeof(budget)), sizeof(budget));
	zassert_equal(nvs_write(&fs, ENTRY_ID, entry, sizeof(entry)), sizeof(entry));
	if (automatic) {
		/* Fill A exactly so the next budget update must close it. */
		size_t remaining = nvs_sector_max_data_size(&fs);

		zassert_true(remaining > 0U && remaining < ROTATION_PAGE_SIZE);
		memset(before, 0, remaining);
		zassert_equal(nvs_write(&fs, 4U, before, remaining), remaining);
	}
	zassert_ok(flash_read(fs.flash_device, fs.offset, before, sizeof(before)));

	/* In this fixture an NVS allocation entry occupies one 8-byte write block. */
	zassert_equal(flash_get_write_block_size(fs.flash_device), 8U);
	close_offset = fs.offset + ROTATION_PAGE_SIZE - 8U;
	refusals = 0U;
	uint8_t next[sizeof(budget)] = {'B', 1U, 1U, 5U};

	sys_put_le32(crc32_ieee(next, 4U), &next[4]);
	flash_simulator_set_callbacks(fs.flash_device, &callbacks);
	ssize_t result = automatic ? nvs_write(&fs, BUDGET_ID, next, sizeof(next))
				   : nvs_sector_use_next(&fs);
	flash_simulator_set_callbacks(fs.flash_device, NULL);

	zassert_equal(refusals, 1U);
	zexpect_equal(result, -EIO, "close refusal must reach the caller");
	zassert_false(fs.ready, "a failed close requires a remount");
	zassert_equal(nvs_write(&fs, BUDGET_ID, next, sizeof(next)), -EACCES);
	zassert_equal(nvs_sector_use_next(&fs), -EACCES);
	zassert_ok(flash_read(fs.flash_device, fs.offset, after, sizeof(after)));
	zexpect_equal(memcmp(before, after, ROTATION_PAGE_SIZE), 0, "source page A changed");
	zexpect_equal(
		memcmp(before + ROTATION_PAGE_SIZE, after + ROTATION_PAGE_SIZE, ROTATION_PAGE_SIZE),
		0, "destination page B changed");

	zassert_ok(__real_nvs_mount(&remounted));
	zexpect_equal(nvs_read(&remounted, BUDGET_ID, readback, sizeof(readback)), sizeof(budget));
	zexpect_equal(memcmp(readback, budget, sizeof(budget)), 0, "budget lost on remount");
	zexpect_equal(nvs_read(&remounted, ENTRY_ID, readback, sizeof(readback)), sizeof(entry));
	zexpect_equal(memcmp(readback, entry, sizeof(entry)), 0, "entry lost on remount");
}

ZTEST(boot_store_rotation, test_automatic_close_refusal_preserves_records)
{
	check_close_refusal(true);
}

ZTEST(boot_store_rotation, test_explicit_close_refusal_preserves_records)
{
	check_close_refusal(false);
}

ZTEST_SUITE(boot_store_rotation, NULL, NULL, NULL, NULL, NULL);
