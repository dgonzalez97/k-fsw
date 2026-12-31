#include <errno.h>
#include <string.h>

#include <zephyr/devicetree.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>
#include <zephyr/sys/crc.h>
#include <zephyr/ztest.h>

#include <kfsw/services/fwu.h>
#include <kfsw/services/scrub.h>

#define SLOT0_ID DT_FIXED_PARTITION_ID(DT_NODELABEL(slot0_partition))
#define SLOT1_ID DT_FIXED_PARTITION_ID(DT_NODELABEL(slot1_partition))

/* The bootloader's image header on flash, little endian: the magic at 0, the
 * header size at 8, the image size at 12. The service reads the same bytes.
 */
#define IMAGE_HEADER_MAGIC 0x96f3b83dUL
#define IMAGE_HEADER_BYTES 32U
#define BODY_SIZE 512U
/* The simulated part writes in 8-byte blocks, as the real one does. */
#define WRITE_BLOCK 8U

static int read_error;

int __real_flash_area_read(const struct flash_area *area, off_t offset, void *data, size_t size);
int __wrap_flash_area_read(const struct flash_area *area, off_t offset, void *data, size_t size)
{
	return read_error != 0 ? read_error : __real_flash_area_read(area, offset, data, size);
}

static void write_image(uint8_t area_id, uint32_t offset, uint8_t fill)
{
	const struct flash_area *area;
	uint8_t header[IMAGE_HEADER_BYTES] = {0};
	uint8_t body[BODY_SIZE];

	sys_put_le32(IMAGE_HEADER_MAGIC, header);
	sys_put_le16(IMAGE_HEADER_BYTES, &header[8]);
	sys_put_le32(BODY_SIZE, &header[12]);
	memset(body, fill, sizeof(body));
	zassert_ok(flash_area_open(area_id, &area));
	zassert_ok(flash_area_flatten(area, 0, area->fa_size));
	zassert_ok(flash_area_write(area, offset, header, sizeof(header)));
	zassert_ok(flash_area_write(area, offset + sizeof(header), body, sizeof(body)));
	flash_area_close(area);
}

/* Flash goes from one to zero without an erase, which is what a decayed bit
 * does to a programmed image. The write covers a whole block because that is
 * the smallest the part accepts.
 */
static void clear_one_block(uint8_t area_id, uint32_t offset)
{
	const struct flash_area *area;
	uint8_t block[WRITE_BLOCK] = {0};

	zassert_ok(flash_area_open(area_id, &area));
	zassert_ok(flash_area_write(area, ROUND_DOWN(offset, WRITE_BLOCK), block, sizeof(block)));
	flash_area_close(area);
}

static void erase_region(uint8_t area_id)
{
	const struct flash_area *area;

	zassert_ok(flash_area_open(area_id, &area));
	zassert_ok(flash_area_flatten(area, 0, area->fa_size));
	flash_area_close(area);
}

static struct kfsw_scrub_result sweep(enum kfsw_scrub_region region)
{
	struct kfsw_scrub_result result;

	zassert_ok(kfsw_scrub_sweep_region(region));
	zassert_ok(kfsw_scrub_get_result(region, &result));
	return result;
}

/* The references are what survives a reset in a real node, so each case starts
 * without them.
 */
extern uint32_t kfsw_scrub_references[KFSW_SCRUB_REGIONS];

static void reset_regions(void *fixture)
{
	ARG_UNUSED(fixture);

	read_error = 0;
	memset(kfsw_scrub_references, 0, sizeof(uint32_t) * KFSW_SCRUB_REGIONS);
	erase_region(SLOT0_ID);
	erase_region(SLOT1_ID);
	(void)kfsw_scrub_sweep();
}

ZTEST(scrub, test_erased_region_is_empty_not_ok)
{
	struct kfsw_scrub_result result = sweep(KFSW_SCRUB_SLOT0);

	zassert_equal(result.state, KFSW_SCRUB_EMPTY, "state %u", result.state);
	zassert_equal(result.bytes, 0U);
}

ZTEST(scrub, test_an_image_without_a_reference_is_unknown)
{
	struct kfsw_scrub_result result;

	write_image(SLOT0_ID, 0U, 0xA5U);
	result = sweep(KFSW_SCRUB_SLOT0);

	zassert_equal(result.state, KFSW_SCRUB_UNKNOWN, "state %u", result.state);
	/* The header says how much to read, so the erased tail is not swept. */
	zassert_equal(result.bytes, IMAGE_HEADER_BYTES + BODY_SIZE, "bytes %u", result.bytes);
	zassert_not_equal(result.measured, 0U);
	zassert_equal(result.reference, 0U);
}

ZTEST(scrub, test_learning_makes_the_next_sweep_ok)
{
	struct kfsw_scrub_result result;

	write_image(SLOT0_ID, 0U, 0xA5U);
	zassert_ok(kfsw_scrub_learn(KFSW_SCRUB_SLOT0));

	result = sweep(KFSW_SCRUB_SLOT0);
	zassert_equal(result.state, KFSW_SCRUB_OK, "state %u", result.state);
	zassert_equal(result.reference, result.measured);
}

ZTEST(scrub, test_a_changed_byte_is_a_mismatch_counted_once)
{
	struct kfsw_scrub_status before;
	struct kfsw_scrub_status after;
	struct kfsw_scrub_result result;

	write_image(SLOT0_ID, 0U, 0xA5U);
	zassert_ok(kfsw_scrub_learn(KFSW_SCRUB_SLOT0));
	zassert_equal(kfsw_scrub_get_status(NULL), -EINVAL);
	zassert_ok(kfsw_scrub_get_status(&before));

	clear_one_block(SLOT0_ID, IMAGE_HEADER_BYTES + WRITE_BLOCK);
	result = sweep(KFSW_SCRUB_SLOT0);
	zassert_equal(result.state, KFSW_SCRUB_MISMATCH, "state %u", result.state);
	zassert_not_equal(result.measured, result.reference);

	/* Latched: the same decayed image is one finding, not one per sweep. */
	result = sweep(KFSW_SCRUB_SLOT0);
	zassert_equal(result.state, KFSW_SCRUB_MISMATCH);
	kfsw_scrub_get_status(&after);
	zassert_equal(after.mismatches, before.mismatches + 1U, "counted %u",
		      after.mismatches - before.mismatches);
}

ZTEST(scrub, test_a_damaged_header_is_a_change_counted_once)
{
	struct kfsw_scrub_result result;
	struct kfsw_scrub_status before;
	struct kfsw_scrub_status after;

	write_image(SLOT0_ID, 0U, 0xA5U);
	zassert_ok(kfsw_scrub_learn(KFSW_SCRUB_SLOT0));
	zassert_ok(kfsw_scrub_get_status(&before));

	/* Without its magic number the image can't be told from erased flash. */
	clear_one_block(SLOT0_ID, 0U);
	(void)sweep(KFSW_SCRUB_SLOT0);
	result = sweep(KFSW_SCRUB_SLOT0);
	zassert_equal(result.state, KFSW_SCRUB_EMPTY, "state %u", result.state);
	zassert_ok(kfsw_scrub_get_status(&after));
	zassert_equal(after.mismatches, before.mismatches + 1U);
}

/* 32 + 0xfffffff0 wraps to 16 bytes, which would pass as a small image. */
ZTEST(scrub, test_a_size_that_wraps_is_not_an_image)
{
	const struct flash_area *area;
	uint8_t header[IMAGE_HEADER_BYTES] = {0};

	sys_put_le32(IMAGE_HEADER_MAGIC, header);
	sys_put_le16(IMAGE_HEADER_BYTES, &header[8]);
	sys_put_le32(0xfffffff0U, &header[12]);
	zassert_ok(flash_area_open(SLOT0_ID, &area));
	zassert_ok(flash_area_write(area, 0U, header, sizeof(header)));
	flash_area_close(area);
	zassert_equal(kfsw_scrub_learn(KFSW_SCRUB_SLOT0), -ENOENT);
	zassert_equal(sweep(KFSW_SCRUB_SLOT0).state, KFSW_SCRUB_EMPTY);
}

/* An update is written one sector in; the swap leaves the old image at the start. */
ZTEST(scrub, test_the_secondary_image_is_read_before_and_after_a_swap)
{
	struct kfsw_scrub_result result;

	zassert_not_equal(kfsw_fwu_slot_write_offset(), 0U,
			  "this test needs the offset FWU writes at");

	write_image(SLOT1_ID, 0U, 0x5AU);
	result = sweep(KFSW_SCRUB_SLOT1);
	zassert_equal(result.state, KFSW_SCRUB_UNKNOWN, "state %u", result.state);
	zassert_equal(result.bytes, IMAGE_HEADER_BYTES + BODY_SIZE);
	zassert_ok(kfsw_scrub_learn(KFSW_SCRUB_SLOT1));
	clear_one_block(SLOT1_ID, IMAGE_HEADER_BYTES + 64U);
	result = sweep(KFSW_SCRUB_SLOT1);
	zassert_equal(result.state, KFSW_SCRUB_MISMATCH, "state %u", result.state);
	kfsw_scrub_references[KFSW_SCRUB_SLOT1] = 0U;

	write_image(SLOT1_ID, kfsw_fwu_slot_write_offset(), 0x5AU);
	result = sweep(KFSW_SCRUB_SLOT1);
	zassert_equal(result.state, KFSW_SCRUB_UNKNOWN, "state %u", result.state);
}

ZTEST(scrub, test_a_region_this_build_lacks_reports_absent)
{
	struct kfsw_scrub_result result;

	zassert_equal(kfsw_scrub_sweep_region(KFSW_SCRUB_GOLDEN), -ENODEV);
	zassert_ok(kfsw_scrub_get_result(KFSW_SCRUB_GOLDEN, &result));
	zassert_equal(result.state, KFSW_SCRUB_ABSENT, "state %u", result.state);
	zassert_equal(kfsw_scrub_learn(KFSW_SCRUB_GOLDEN), -ENODEV);
}

ZTEST(scrub, test_an_unknown_region_is_refused)
{
	struct kfsw_scrub_result result;

	zassert_equal(kfsw_scrub_sweep_region(KFSW_SCRUB_REGIONS), -EINVAL);
	zassert_equal(kfsw_scrub_get_result(KFSW_SCRUB_REGIONS, &result), -EINVAL);
}

ZTEST(scrub, test_a_sweep_counts_and_timestamps_itself)
{
	struct kfsw_scrub_status before;
	struct kfsw_scrub_status after;

	kfsw_scrub_get_status(&before);
	zassert_true(kfsw_scrub_sweep() > 0);
	kfsw_scrub_get_status(&after);

	zassert_equal(after.sweeps, before.sweeps + 1U);
	zassert_equal(after.regions, 2U, "slot0 and slot1, not golden");
}

ZTEST(scrub, test_an_unreadable_image_is_a_change_and_never_a_reference)
{
	struct kfsw_scrub_result result;
	struct kfsw_scrub_status before;
	struct kfsw_scrub_status after;
	uint32_t reference;

	write_image(SLOT0_ID, 0U, 0xA5U);
	zassert_ok(kfsw_scrub_learn(KFSW_SCRUB_SLOT0));
	reference = kfsw_scrub_references[KFSW_SCRUB_SLOT0];
	zassert_ok(kfsw_scrub_get_status(&before));
	read_error = -EIO;
	result = sweep(KFSW_SCRUB_SLOT0);
	zassert_equal(result.state, KFSW_SCRUB_UNREADABLE, "state %u", result.state);
	zassert_equal(kfsw_scrub_learn(KFSW_SCRUB_SLOT0), -EIO);
	zassert_equal(kfsw_scrub_references[KFSW_SCRUB_SLOT0], reference);
	zassert_ok(kfsw_scrub_get_status(&after));
	zassert_equal(after.mismatches, before.mismatches + 1U);
	read_error = 0;
	result = sweep(KFSW_SCRUB_SLOT0);
	zassert_equal(result.state, KFSW_SCRUB_OK, "state %u", result.state);
}

ZTEST(scrub, test_an_empty_region_is_never_a_reference)
{
	kfsw_scrub_references[KFSW_SCRUB_SLOT0] = 7U;
	zassert_equal(kfsw_scrub_learn(KFSW_SCRUB_SLOT0), -ENOENT);
	zassert_equal(kfsw_scrub_references[KFSW_SCRUB_SLOT0], 7U);
}

ZTEST(scrub, test_a_size_past_the_slot_is_not_read)
{
	const struct flash_area *area;
	uint8_t header[IMAGE_HEADER_BYTES] = {0};
	struct kfsw_scrub_result result;

	zassert_ok(flash_area_open(SLOT0_ID, &area));
	sys_put_le32(IMAGE_HEADER_MAGIC, header);
	sys_put_le16(IMAGE_HEADER_BYTES, &header[8]);
	sys_put_le32(area->fa_size - IMAGE_HEADER_BYTES + 1U, &header[12]);
	zassert_ok(flash_area_write(area, 0, header, sizeof(header)));
	flash_area_close(area);
	result = sweep(KFSW_SCRUB_SLOT0);
	zassert_equal(result.state, KFSW_SCRUB_EMPTY, "state %u", result.state);
}

ZTEST(scrub, test_damage_after_learning_again_is_counted_again)
{
	struct kfsw_scrub_status before;
	struct kfsw_scrub_status after;

	write_image(SLOT0_ID, 0U, 0xA5U);
	zassert_ok(kfsw_scrub_learn(KFSW_SCRUB_SLOT0));
	zassert_ok(kfsw_scrub_get_status(&before));
	clear_one_block(SLOT0_ID, IMAGE_HEADER_BYTES + WRITE_BLOCK);
	(void)sweep(KFSW_SCRUB_SLOT0);
	zassert_ok(kfsw_scrub_learn(KFSW_SCRUB_SLOT0));
	clear_one_block(SLOT0_ID, IMAGE_HEADER_BYTES + (2U * WRITE_BLOCK));
	(void)sweep(KFSW_SCRUB_SLOT0);
	zassert_ok(kfsw_scrub_get_status(&after));
	zassert_equal(after.mismatches, before.mismatches + 2U);
}

ZTEST(scrub, test_the_periodic_sweep_runs_until_stopped)
{
	struct kfsw_scrub_status before;
	struct kfsw_scrub_status after;

	zassert_equal(kfsw_scrub_stop(), -EALREADY);
	zassert_ok(kfsw_scrub_get_status(&before));
	zassert_ok(kfsw_scrub_start());
	zassert_equal(kfsw_scrub_start(), -EALREADY);
	zassert_ok(kfsw_scrub_get_status(&after));
	zassert_true(after.running);
	zassert_equal(after.sweeps, before.sweeps + 1U, "the first sweep must not wait");
	k_sleep(K_MSEC((3 * CONFIG_KFSW_SCRUB_PERIOD_MS) + (CONFIG_KFSW_SCRUB_PERIOD_MS / 2)));
	zassert_ok(kfsw_scrub_get_status(&after));
	zassert_equal(after.sweeps, before.sweeps + 4U);
	zassert_ok(kfsw_scrub_stop());
	zassert_equal(kfsw_scrub_stop(), -EALREADY);
	k_sleep(K_MSEC(2 * CONFIG_KFSW_SCRUB_PERIOD_MS));
	zassert_ok(kfsw_scrub_get_status(&after));
	zassert_false(after.running);
	zassert_equal(after.sweeps, before.sweeps + 4U);
}

ZTEST_SUITE(scrub, NULL, NULL, reset_regions, NULL, NULL);
