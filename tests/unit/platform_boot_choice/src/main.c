#include <zephyr/ztest.h>
#include <kfsw/platform/boot_choice.h>

ZTEST(boot_choice, test_decision_table)
{
	const uint8_t counts[] = {0U, 1U, 3U, 5U, 10U};

	for (unsigned int valid = 0U; valid <= 1U; valid++) {
		for (unsigned int trial = 0U; trial <= 1U; trial++) {
			for (size_t i = 0; i < ARRAY_SIZE(counts); i++) {
				uint8_t next;
				enum kfsw_boot_reason reason;
				uint8_t left = counts[i];
				bool primary = valid && (trial || left > 0U);
				enum kfsw_boot_image image =
					kfsw_boot_choose(valid, trial, left, &next, &reason);
				zassert_equal(image,
					      primary ? KFSW_BOOT_PRIMARY : KFSW_BOOT_GOLDEN);
				zassert_equal(next, primary && left > 0U ? left - 1U : left);
				zassert_equal(reason, !valid ? KFSW_BOOT_REASON_PRIMARY_INVALID
							     : (primary ? KFSW_BOOT_REASON_NONE
									: KFSW_BOOT_REASON_BUDGET));
			}
		}
	}
	zassert_equal(kfsw_boot_without_golden(true), KFSW_BOOT_PRIMARY);
	zassert_equal(kfsw_boot_without_golden(false), KFSW_BOOT_NONE);
}

ZTEST(boot_choice, test_entries_and_latch)
{
	struct kfsw_boot_entry entry = {.last_image = KFSW_BOOT_PRIMARY};
	uint8_t left = 3U;
	enum kfsw_boot_reason reason;

	for (unsigned int i = 0U; i < 3U; i++) {
		zassert_equal(kfsw_boot_choose(true, false, left, &left, &reason),
			      KFSW_BOOT_PRIMARY);
		kfsw_boot_entry_update(&entry, KFSW_BOOT_PRIMARY, reason);
	}
	zassert_equal(left, 0U);
	for (unsigned int i = 0U; i < 10U; i++) {
		zassert_equal(kfsw_boot_choose(true, false, left, &left, &reason),
			      KFSW_BOOT_GOLDEN);
		kfsw_boot_entry_update(&entry, KFSW_BOOT_GOLDEN, reason);
		zassert_equal(entry.entries, 1U);
	}
	left = 3U;
	zassert_equal(kfsw_boot_choose(true, false, left, &left, &reason), KFSW_BOOT_PRIMARY);
	kfsw_boot_entry_update(&entry, KFSW_BOOT_PRIMARY, reason);
	zassert_equal(entry.entries, 1U);
	entry.entries = UINT16_MAX - 1U;
	kfsw_boot_entry_update(&entry, KFSW_BOOT_GOLDEN, KFSW_BOOT_REASON_BUDGET);
	zassert_equal(entry.entries, UINT16_MAX);
	kfsw_boot_entry_update(&entry, KFSW_BOOT_PRIMARY, KFSW_BOOT_REASON_NONE);
	kfsw_boot_entry_update(&entry, KFSW_BOOT_GOLDEN, KFSW_BOOT_REASON_PRIMARY_INVALID);
	zassert_equal(entry.entries, UINT16_MAX);
}
ZTEST_SUITE(boot_choice, NULL, NULL, NULL, NULL, NULL);
