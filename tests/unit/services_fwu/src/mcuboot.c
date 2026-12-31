#include <errno.h>

#include <bootutil/bootutil_public.h>
#include <zephyr/dfu/mcuboot.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/crc.h>
#include <zephyr/ztest.h>

#include <kfsw/services/fwu.h>

#define PRIMARY DT_FIXED_PARTITION_ID(DT_NODELABEL(slot0_partition))
#define SECONDARY DT_FIXED_PARTITION_ID(DT_NODELABEL(slot1_partition))

static const uint8_t sample[] = {1, 2, 3, 4, 5, 6, 7, 8};
static int failed_area;
static int forced_swap;
static unsigned int erases;
static unsigned int reads;
static bool fail_erase;
static bool mask_next_test;

int __real_mcuboot_swap_type(void);
int __wrap_mcuboot_swap_type(void)
{
	int swap = forced_swap != 0 ? forced_swap : __real_mcuboot_swap_type();

	if (mask_next_test && swap == BOOT_SWAP_TYPE_TEST) {
		mask_next_test = false;
		return BOOT_SWAP_TYPE_NONE;
	}
	return swap;
}

int __real_flash_area_read(const struct flash_area *area, off_t offset, void *data, size_t size);
int __wrap_flash_area_read(const struct flash_area *area, off_t offset, void *data, size_t size)
{
	reads++;
	return area->fa_id == failed_area ? -EIO : __real_flash_area_read(area, offset, data, size);
}

int __real_flash_area_flatten(const struct flash_area *area, off_t offset, size_t size);
int __wrap_flash_area_flatten(const struct flash_area *area, off_t offset, size_t size)
{
	erases++;
	return fail_erase ? -EIO : __real_flash_area_flatten(area, offset, size);
}

static void reset_slot(uint8_t id)
{
	const struct flash_area *area;

	zassert_ok(flash_area_open(id, &area));
	zassert_ok(__real_flash_area_flatten(area, 0, area->fa_size));
	flash_area_close(area);
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	failed_area = -1;
	forced_swap = 0;
	mask_next_test = false;
	fail_erase = false;
	reset_slot(PRIMARY);
	reset_slot(SECONDARY);
	zassert_ok(kfsw_fwu_abort());
	erases = 0;
}

static int begin(void)
{
	return kfsw_fwu_begin(sizeof(sample), crc32_ieee(sample, sizeof(sample)));
}

static void stage(void)
{
	zassert_ok(begin());
	zassert_ok(kfsw_fwu_write(0, sample, sizeof(sample)));
	zassert_ok(kfsw_fwu_finish());
	zassert_equal(mcuboot_swap_type(), BOOT_SWAP_TYPE_TEST);
}

ZTEST(fwu_mcuboot, test_unconfirmed_primary_even_when_no_revert_is_reported)
{
	const struct flash_area *area;

	/* Model a padded primary with magic but no image_ok or copy_done. */
	zassert_ok(flash_area_open(PRIMARY, &area));
	zassert_ok(boot_set_next(area, false, false));
	flash_area_close(area);
	zassert_equal(mcuboot_swap_type(), BOOT_SWAP_TYPE_NONE);
	zassert_equal(boot_is_img_confirmed(), IS_ENABLED(CONFIG_KFSW_GOLDEN_IMAGE));
	zassert_equal(begin(), -EBUSY);
	zassert_equal(erases, 0U);
	/* Model a confirmed slot0 even when the fixture executes from Golden. */
	zassert_ok(boot_set_confirmed());
	stage();
}

ZTEST(fwu_mcuboot, test_initial_image_and_owned_test_replacement_and_cancel)
{
	const struct kfsw_fwu_owner other = {.kind = KFSW_FWU_OWNER_FTP, .peer = 17};
	const struct kfsw_fwu_image image = {.size = sizeof(sample)};
	struct kfsw_fwu_handle handle = {0};
	struct kfsw_fwu_status status;

	stage();
	zassert_equal(kfsw_fwu_session_begin(&other, &image, 0, &handle, &status), -EBUSY);
	zassert_equal(handle.generation, 0U);
	zassert_equal(erases, 1U);
	stage();
	zassert_equal(erases, 2U);
	fail_erase = true;
	zassert_equal(kfsw_fwu_abort(), -EIO);
	fail_erase = false;
	zassert_ok(kfsw_fwu_abort());
	zassert_equal(mcuboot_swap_type(), BOOT_SWAP_TYPE_NONE);
}

ZTEST(fwu_mcuboot, test_owner_can_cancel_after_swap_readback_fails)
{
	struct kfsw_fwu_status status;

	zassert_ok(begin());
	zassert_ok(kfsw_fwu_write(0, sample, sizeof(sample)));
	mask_next_test = true;
	zassert_equal(kfsw_fwu_finish(), -EIO);
	zassert_ok(kfsw_fwu_get_status(&status));
	zassert_equal(status.state, KFSW_FWU_FAILED);
	zassert_false(status.swap_scheduled);
	zassert_equal(mcuboot_swap_type(), BOOT_SWAP_TYPE_TEST);
	failed_area = SECONDARY;
	zassert_equal(kfsw_fwu_abort(), -EBUSY);
	zassert_equal(erases, 1U);
	failed_area = -1;
	zassert_ok(kfsw_fwu_abort());
	zassert_equal(mcuboot_swap_type(), BOOT_SWAP_TYPE_NONE);
	zassert_ok(boot_request_upgrade(BOOT_UPGRADE_TEST));
	zassert_equal(begin(), -EBUSY);
	zassert_equal(erases, 2U);
}

ZTEST(fwu_mcuboot, test_unowned_test_and_permanent_are_protected)
{
	zassert_ok(boot_request_upgrade(BOOT_UPGRADE_TEST));
	zassert_equal(begin(), -EBUSY);
	reset_slot(SECONDARY);
	zassert_ok(boot_request_upgrade(BOOT_UPGRADE_PERMANENT));
	zassert_equal(begin(), -EBUSY);
	zassert_equal(erases, 0U);
}

static void write_slot(uint8_t id, off_t from_end, const void *data, size_t size)
{
	const struct flash_area *area;

	zassert_ok(flash_area_open(id, &area));
	zassert_ok(flash_area_write(area, (off_t)area->fa_size - from_end, data, size));
	flash_area_close(area);
}

static void damage_secondary_magic(void)
{
	write_slot(SECONDARY, sizeof(sample), sample, sizeof(sample));
	zassert_equal(mcuboot_swap_type(), BOOT_SWAP_TYPE_NONE);
	/* MCUboot itself cannot use the slot again. */
	zassert_not_ok(boot_request_upgrade(BOOT_UPGRADE_TEST));
}

ZTEST(fwu_mcuboot, test_damaged_secondary_magic_can_be_erased)
{
	const struct flash_area *area;

	/* First with an initial image, then with a confirmed one. */
	damage_secondary_magic();
	stage();
	reset_slot(SECONDARY);
	zassert_ok(kfsw_fwu_abort());
	zassert_ok(flash_area_open(PRIMARY, &area));
	zassert_ok(boot_set_next(area, false, true));
	flash_area_close(area);
	damage_secondary_magic();
	stage();
	/* An abort clears it too. */
	zassert_ok(kfsw_fwu_abort());
	zassert_ok(begin());
	damage_secondary_magic();
	zassert_ok(kfsw_fwu_abort());
	stage();
}

ZTEST(fwu_mcuboot, test_damaged_secondary_magic_keeps_the_other_refusals)
{
	const struct flash_area *area;
	const uint8_t flag[8] = {1U, 0xffU, 0xffU, 0xffU, 0xffU, 0xffU, 0xffU, 0xffU};
	struct boot_swap_state state;

	zassert_ok(begin());
	erases = 0U;
	damage_secondary_magic();
	failed_area = PRIMARY;
	zassert_equal(kfsw_fwu_abort(), -EBUSY);
	failed_area = SECONDARY;
	zassert_equal(kfsw_fwu_abort(), -EBUSY);
	failed_area = -1;
	/* image_ok, then copy_done of the second slot. */
	for (off_t from_end = 24; from_end <= 32; from_end += 8) {
		write_slot(SECONDARY, from_end, flag, sizeof(flag));
		zassert_ok(boot_read_swap_state_by_id(SECONDARY, &state));
		zassert_equal(state.magic, BOOT_MAGIC_BAD);
		zassert_equal(state.image_ok, from_end == 24 ? BOOT_FLAG_SET : BOOT_FLAG_UNSET);
		zassert_equal(state.copy_done, from_end == 32 ? BOOT_FLAG_SET : BOOT_FLAG_UNSET);
		zassert_equal(kfsw_fwu_abort(), -EBUSY);
		reset_slot(SECONDARY);
		damage_secondary_magic();
	}
	/* A running image on trial. */
	zassert_ok(flash_area_open(PRIMARY, &area));
	zassert_ok(boot_set_next(area, false, false));
	flash_area_close(area);
	zassert_equal(kfsw_fwu_abort(), -EBUSY);
	zassert_equal(erases, 0U);
}

ZTEST(fwu_mcuboot, test_read_errors_and_unknown_swaps_do_not_erase)
{
	const int unsafe[] = {BOOT_SWAP_TYPE_REVERT, BOOT_SWAP_TYPE_FAIL, BOOT_SWAP_TYPE_PANIC,
			      -EIO, 42};

	failed_area = PRIMARY;
	zassert_equal(begin(), -EBUSY);
	failed_area = SECONDARY;
	/* The public swap query alone masks the failed secondary read. */
	zassert_equal(mcuboot_swap_type(), BOOT_SWAP_TYPE_NONE);
	zassert_equal(begin(), -EBUSY);
	failed_area = -1;
	for (size_t i = 0; i < ARRAY_SIZE(unsafe); i++) {
		forced_swap = unsafe[i];
		zassert_equal(begin(), -EBUSY);
	}
	zassert_equal(erases, 0U);
}

ZTEST(fwu_mcuboot, test_recheck_before_flush_abort_and_activation)
{
	struct kfsw_fwu_status status;

	zassert_ok(begin());
	reads = 0U;
	zassert_ok(kfsw_fwu_write(0, sample, sizeof(sample)));
	zassert_equal(reads, 0U);
	failed_area = SECONDARY;
	zassert_equal(kfsw_fwu_verify(), -EBUSY);
	zassert_equal(kfsw_fwu_abort(), -EBUSY);
	zassert_ok(kfsw_fwu_get_status(&status));
	zassert_equal(status.committed, 0U);
	zassert_equal(status.state, KFSW_FWU_RECEIVING);
	zassert_equal(erases, 1U);
	failed_area = -1;
	zassert_ok(kfsw_fwu_verify());
	forced_swap = BOOT_SWAP_TYPE_PANIC;
	zassert_equal(kfsw_fwu_finish(), -EBUSY);
	zassert_equal(__real_mcuboot_swap_type(), BOOT_SWAP_TYPE_NONE);
	forced_swap = 0;
	zassert_ok(kfsw_fwu_finish());
}

ZTEST(fwu_mcuboot, test_bad_crc_cannot_trigger_erase_while_primary_is_unreadable)
{
	zassert_ok(kfsw_fwu_begin(sizeof(sample), crc32_ieee(sample, sizeof(sample)) ^ 1U));
	zassert_ok(kfsw_fwu_write(0, sample, sizeof(sample)));
	failed_area = PRIMARY;
	zassert_equal(kfsw_fwu_verify(), -EBUSY);
	zassert_equal(erases, 1U);
	failed_area = -1;
	zassert_equal(kfsw_fwu_verify(), -EILSEQ);
	zassert_equal(erases, 2U);
}

ZTEST_SUITE(fwu_mcuboot, NULL, NULL, before, NULL, NULL);
