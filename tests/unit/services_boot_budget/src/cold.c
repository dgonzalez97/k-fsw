/* The first load of the budget in a run. The service caches the first record it
 * loads, so each way of starting is a build of its own.
 */

#include <errno.h>

#include <zephyr/kvss/nvs.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/ztest.h>

#include <kfsw/platform/boot_store.h>
#include <kfsw/services/boot_budget.h>

#define BUDGET_NODE DT_CHOSEN(kfsw_boot_budget_partition)

/* Set from the first instruction, so the start-up read of the entry fails too. */
static int open_error = -EIO;
static int read_error;
#if COLD_IMPLAUSIBLE
static bool implausible = true;
#endif

int __real_kfsw_boot_store_open(void);
int __wrap_kfsw_boot_store_open(void)
{
	return open_error != 0 ? open_error : __real_kfsw_boot_store_open();
}

int __real_kfsw_boot_store_read(uint8_t *left, uint8_t *maximum);
int __wrap_kfsw_boot_store_read(uint8_t *left, uint8_t *maximum)
{
#if COLD_IMPLAUSIBLE
	if ((read_error == 0) && implausible) {
		*left = 4U;
		*maximum = 3U;
		return 0;
	}
#endif
	return read_error != 0 ? read_error : __real_kfsw_boot_store_read(left, maximum);
}

static void check_unavailable(int error)
{
	uint8_t left = 0U;
	uint8_t maximum = 0U;

	kfsw_boot_budget_get(&left, &maximum);
	zassert_equal(left, UINT8_MAX);
	zassert_equal(maximum, UINT8_MAX);
	zassert_equal(kfsw_boot_budget_set_left(1U), error);
	zassert_equal(kfsw_boot_budget_set_max(5U), error);
	zassert_equal(kfsw_boot_budget_refill(), error);
	zassert_equal(kfsw_boot_budget_mark_stable(), error);
}

static void erase_store(void)
{
	const struct flash_area *area;

	zassert_ok(flash_area_open(DT_FIXED_PARTITION_ID(BUDGET_NODE), &area));
	zassert_ok(flash_area_flatten(area, 0U, area->fa_size));
	flash_area_close(area);
}

#if COLD_DAMAGED
/* An intact NVS entry that is not a budget record, written before the store mounts. */
static void write_damaged_record(void)
{
	static struct nvs_fs fs;
	const struct flash_area *area;
	const uint8_t damaged[8] = {'B', 1U, 9U, 9U};

	zassert_ok(flash_area_open(DT_FIXED_PARTITION_ID(BUDGET_NODE), &area));
	fs.flash_device = flash_area_get_device(area);
	fs.offset = area->fa_off;
	fs.sector_size = (uint16_t)(area->fa_size / 2U);
	fs.sector_count = 2U;
	flash_area_close(area);
	zassert_ok(nvs_mount(&fs));
	zassert_equal(nvs_write(&fs, 1U, damaged, sizeof(damaged)), sizeof(damaged));
}
#endif

ZTEST(boot_budget_cold, test_first_load)
{
	struct kfsw_boot_entry entry;
	uint8_t left;
	uint8_t maximum;
	uint8_t stored_left;
	uint8_t stored_maximum;

	/* The store did not open at start-up: the evidence stays unavailable. */
	kfsw_boot_budget_get_entry(&entry);
	zassert_equal(entry.last_image, UINT8_MAX);
	zassert_equal(entry.reason, UINT8_MAX);
	zassert_equal(entry.entries, UINT16_MAX);

	erase_store();
	check_unavailable(-EIO);
#if COLD_DAMAGED
	write_damaged_record();
#endif
	open_error = 0;
	read_error = -ENXIO;
	check_unavailable(-ENXIO);
	read_error = 0;

#if COLD_DAMAGED
	zassert_equal(kfsw_boot_store_read(&stored_left, &stored_maximum), -EBADMSG);
#endif
	/* No usable record starts from the compiled limit and writes nothing. */
	kfsw_boot_budget_get(&left, &maximum);
	zassert_equal(left, CONFIG_KFSW_BOOT_ATTEMPTS_MAX);
	zassert_equal(maximum, CONFIG_KFSW_BOOT_ATTEMPTS_MAX);
	zassert_ok(kfsw_boot_budget_mark_stable());
#if COLD_DAMAGED
	zassert_equal(kfsw_boot_store_read(&stored_left, &stored_maximum), -EBADMSG);
#else
#if COLD_IMPLAUSIBLE
	implausible = false;
#endif
	zassert_equal(kfsw_boot_store_read(&stored_left, &stored_maximum), -ENOENT);
#endif

	/* The next write replaces it. */
	zassert_ok(kfsw_boot_budget_set_left(CONFIG_KFSW_BOOT_ATTEMPTS_MAX - 1U));
	zassert_ok(kfsw_boot_store_read(&stored_left, &stored_maximum));
	zassert_equal(stored_left, CONFIG_KFSW_BOOT_ATTEMPTS_MAX - 1U);
	zassert_equal(stored_maximum, CONFIG_KFSW_BOOT_ATTEMPTS_MAX);
}

ZTEST_SUITE(boot_budget_cold, NULL, NULL, NULL, NULL, NULL);
