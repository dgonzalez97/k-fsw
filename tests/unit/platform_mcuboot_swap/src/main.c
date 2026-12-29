/* The boot hook with the real MCUboot swap and signature code on simulated flash. */
#include <setjmp.h>
#include <string.h>

#include <zephyr/storage/flash_map.h>
#include <zephyr/ztest.h>

#include <bootutil/boot_hooks.h>
#include <bootutil/bootutil.h>
#include <bootutil/bootutil_log.h>
#include <bootutil/bootutil_public.h>
#include <bootutil/image.h>
#include <bootutil/sign_key.h>
#include <kfsw/platform/boot_store.h>

#include "fixtures.h"

BOOT_LOG_MODULE_REGISTER(mcuboot);

#define FLIGHT PARTITION_ID(slot0_partition)
#define STAGED PARTITION_ID(slot1_partition)
#define GOLDEN DT_FIXED_PARTITION_ID(DT_CHOSEN(kfsw_golden_partition))
#define SECTOR 4096U
#define NEVER UINT32_MAX

static const unsigned int public_key_len = sizeof(trusted_public_key);
const struct bootutil_key bootutil_keys[] = {
	{.key = trusted_public_key, .len = &public_key_len},
};
const int bootutil_key_cnt = ARRAY_SIZE(bootutil_keys);

/* Power fails in place of the flash operation after `power_left` more succeed. */
static uint32_t power_left = NEVER;
static jmp_buf power_cut;

int __real_flash_area_write(const struct flash_area *area, off_t offset, const void *data,
			    size_t size);
int __real_flash_area_erase(const struct flash_area *area, off_t offset, size_t size);

static void spend_power(void)
{
	if (power_left == 0U) {
		longjmp(power_cut, 1);
	}
	if (power_left != NEVER) {
		power_left--;
	}
}

int __wrap_flash_area_write(const struct flash_area *area, off_t offset, const void *data,
			    size_t size)
{
	spend_power();
	return __real_flash_area_write(area, offset, data, size);
}

int __wrap_flash_area_erase(const struct flash_area *area, off_t offset, size_t size)
{
	spend_power();
	return __real_flash_area_erase(area, offset, size);
}

void mcuboot_watchdog_feed(void)
{
}

static void put(int id, off_t offset, const uint8_t *image, size_t size)
{
	const struct flash_area *area;
	uint8_t block[8];

	zassert_ok(flash_area_open(id, &area));
	zassert_ok(flash_area_erase(area, 0, area->fa_size));
	for (size_t at = 0; at < size; at += sizeof(block)) {
		memset(block, 0xff, sizeof(block));
		memcpy(block, &image[at], MIN(sizeof(block), size - at));
		zassert_ok(flash_area_write(area, offset + at, block, sizeof(block)));
	}
	flash_area_close(area);
}

static bool holds(int id, off_t offset, const uint8_t *image, size_t size)
{
	const struct flash_area *area;
	static uint8_t stored[16384];

	zassert_true(size <= sizeof(stored));
	zassert_ok(flash_area_open(id, &area));
	zassert_ok(flash_area_read(area, offset, stored, size));
	flash_area_close(area);
	return memcmp(stored, image, size) == 0;
}

#define PUT(id, offset, image) put(id, offset, image, sizeof(image))
#define HOLDS(id, offset, image) holds(id, offset, image, sizeof(image))

/* One reset: false when power failed before the bootloader chose an image. */
static bool boot(struct boot_rsp *rsp)
{
	if (setjmp(power_cut) != 0) {
		return false;
	}
	zassert_equal(boot_go_hook(rsp), FIH_SUCCESS);
	return true;
}

static off_t boot_offset(void)
{
	struct boot_rsp rsp = {0};

	power_left = NEVER;
	zassert_true(boot(&rsp));
	return rsp.br_image_off;
}

static void set_budget(uint8_t left)
{
	const struct kfsw_boot_entry entry = {.last_image = KFSW_BOOT_PRIMARY};

	zassert_ok(kfsw_boot_store_open());
	zassert_ok(kfsw_boot_store_write(left, 3U));
	zassert_ok(kfsw_boot_store_write_entry(&entry));
}

/* A confirmed flight image and a verified update waiting for its trial. */
static void stage_update(void)
{
	power_left = NEVER;
	PUT(FLIGHT, 0, old_image);
	PUT(STAGED, SECTOR, new_image);
	zassert_ok(boot_set_pending(0));
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	power_left = NEVER;
	PUT(GOLDEN, 0, golden_image);
	set_budget(3U);
}

ZTEST(mcuboot_swap, test_trial_revert_and_confirm)
{
	const off_t flight = PARTITION_OFFSET(slot0_partition);

	stage_update();
	zassert_equal(boot_offset(), flight);
	zassert_true(HOLDS(FLIGHT, 0, new_image));
	/* Nobody confirmed the trial, so the next reset brings the old image back. */
	zassert_equal(boot_offset(), flight);
	zassert_true(HOLDS(FLIGHT, 0, old_image));
	zassert_equal(boot_offset(), flight);
	zassert_true(HOLDS(FLIGHT, 0, old_image));

	set_budget(3U);
	stage_update();
	zassert_equal(boot_offset(), flight);
	zassert_ok(boot_set_confirmed());
	for (int reset = 0; reset < 2; reset++) {
		zassert_equal(boot_offset(), flight);
		zassert_true(HOLDS(FLIGHT, 0, new_image));
	}
}

/*
 * Cut power at every flash operation of the swap, or of the revert, with no
 * boot attempts left. The next reset must finish the swap first: a trial still
 * starts and a reverted image is whole before Golden is chosen.
 */
static uint32_t cut_every_operation(bool revert)
{
	uint32_t cuts = 0U;

	for (;; cuts++) {
		struct boot_rsp rsp;

		stage_update();
		if (revert) {
			(void)boot_offset();
		}
		set_budget(0U);
		power_left = cuts;
		if (boot(&rsp)) {
			break;
		}
		const off_t chosen = boot_offset();

		if (HOLDS(FLIGHT, 0, new_image)) {
			zassert_false(revert, "cut %u: revert lost", cuts);
			zassert_equal(chosen, PARTITION_OFFSET(slot0_partition), "cut %u", cuts);
		} else {
			zassert_true(HOLDS(FLIGHT, 0, old_image), "cut %u: mixed image", cuts);
			zassert_true(revert, "cut %u: trial lost", cuts);
			zassert_equal(chosen, DT_REG_ADDR(DT_CHOSEN(kfsw_golden_partition)),
				      "cut %u", cuts);
		}
	}
	return cuts;
}

ZTEST(mcuboot_swap, test_resume_before_golden_choice)
{
	const uint32_t swap = cut_every_operation(false);
	const uint32_t revert = cut_every_operation(true);

	TC_PRINT("interrupted %u swap and %u revert operations\n", swap, revert);
	/* Every sector of both images takes at least an erase and a write. */
	zassert_true(swap > 10U && revert > 10U);
}

ZTEST(mcuboot_swap, test_real_signed_golden_selection)
{
	const off_t flight = PARTITION_OFFSET(slot0_partition);
	struct boot_rsp rsp = {0};

	PUT(FLIGHT, 0, old_image);
	put(STAGED, 0, NULL, 0U);
	set_budget(0U);
	zassert_true(boot(&rsp));
	zassert_equal(rsp.br_image_off, DT_REG_ADDR(DT_CHOSEN(kfsw_golden_partition)));
	zassert_true(rsp.br_hdr != NULL &&
		     memcmp(rsp.br_hdr, golden_image, sizeof(*rsp.br_hdr)) == 0);
	/* Golden runs in place: flight is not touched. */
	zassert_true(HOLDS(FLIGHT, 0, old_image));

	PUT(GOLDEN, 0, golden_other_key);
	zassert_equal(boot_offset(), flight);
	PUT(GOLDEN, 0, golden_other_address);
	zassert_equal(boot_offset(), flight);

	/* With no valid image at all, nothing starts. */
	put(FLIGHT, 0, NULL, 0U);
	zassert_not_equal(boot_go_hook(&rsp), FIH_SUCCESS);
}

ZTEST_SUITE(mcuboot_swap, NULL, NULL, before, NULL, NULL);
