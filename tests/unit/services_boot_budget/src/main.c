#include <errno.h>
#include <cmdline.h>
#include <posix_native_task.h>
#include <posix_board_if.h>
#include <zephyr/sys/reboot.h>
#include <kfsw/platform/boot_store.h>
#include <kfsw/platform/storage.h>
#include <string.h>
#include <bootutil/image.h>
#include <zephyr/dfu/mcuboot.h>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/drivers/flash/flash_simulator.h>
#include <zephyr/kvss/nvs.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>
#include <zephyr/ztest.h>
#include <kfsw/platform/lastwords.h>
#include <kfsw/services/boot.h>
#include <kfsw/services/boot_budget.h>
#include <kfsw/services/fwu.h>
#include <kfsw/services/golden.h>
#include <kfsw/services/parameter.h>

#include "../../services_golden/src/golden_image.h"

static bool hosted;
static bool bad_note_crc;
static uint32_t guard_cut;
static bool cut_after_claim;
static bool cut_during_erase;
static uint32_t flash_events;
static unsigned int store_erases;

static void add_hosted_option(void)
{
	static struct args_struct_t options[] = {
		{.option = "boot_budget_hosted",
		 .type = 'b',
		 .is_switch = true,
		 .dest = &hosted,
		 .descript = "Inspect the budget across process restarts"},
		{.option = "guard_cut",
		 .type = 'u',
		 .dest = &guard_cut,
		 .descript = "Interrupt before this early-store byte write"},
		{.option = "guard_claim_committed",
		 .type = 'b',
		 .is_switch = true,
		 .dest = &cut_after_claim,
		 .descript = "Exit immediately after a committed claim"},
		{.option = "guard_erase_cut",
		 .type = 'b',
		 .is_switch = true,
		 .dest = &cut_during_erase,
		 .descript = "Exit during the first NVS sector erase"},
		ARG_TABLE_ENDMARKER,
	};
	native_add_command_line_opts(options);
}
NATIVE_TASK(add_hosted_option, PRE_BOOT_1, 10);

FUNC_NORETURN void __wrap_sys_reboot(int type)
{
	ARG_UNUSED(type);
	printk("BOOT BUDGET: reset into installed Golden\n");
	posix_exit(0);
	CODE_UNREACHABLE;
}

uint32_t __real_crc32_ieee(const uint8_t *data, size_t size);
uint32_t __wrap_crc32_ieee(const uint8_t *data, size_t size)
{
	return __real_crc32_ieee(data, size) ^ (bad_note_crc ? 1U : 0U);
}

static int swap_type;

int mcuboot_swap_type(void)
{
	return swap_type;
}

int boot_request_upgrade(int permanent)
{
	zassert_equal(permanent, BOOT_UPGRADE_TEST);
	swap_type = BOOT_SWAP_TYPE_TEST;
	return 0;
}

static bool fail_write;
static bool fail_read;
static unsigned int store_reads;
static bool malformed_guard;
static uint8_t image[DT_REG_SIZE(DT_CHOSEN(kfsw_golden_partition))];

ssize_t __real_nvs_write(struct nvs_fs *fs, uint16_t id, const void *data, size_t size);
ssize_t __wrap_nvs_write(struct nvs_fs *fs, uint16_t id, const void *data, size_t size)
{
	ssize_t result = fail_write ? -EIO : __real_nvs_write(fs, id, data, size);

	if (id == 2U && result >= 0 && cut_after_claim && ((const uint8_t *)data)[2] == 1U) {
		printk("GUARD CUT: committed claim\n");
		posix_exit(0);
	}
	return result;
}

ssize_t __real_nvs_read(struct nvs_fs *fs, uint16_t id, void *data, size_t size);
ssize_t __wrap_nvs_read(struct nvs_fs *fs, uint16_t id, void *data, size_t size)
{
	store_reads++;
	ssize_t result = fail_read ? -EIO : __real_nvs_read(fs, id, data, size);

	if (id == 2U && malformed_guard && result == 8) {
		((uint8_t *)data)[0] = 0U;
	}
	return result;
}

/* The budget record is read through its NVS history (B204). */
ssize_t __real_nvs_read_hist(struct nvs_fs *fs, uint16_t id, void *data, size_t size, uint16_t cnt);
ssize_t __wrap_nvs_read_hist(struct nvs_fs *fs, uint16_t id, void *data, size_t size, uint16_t cnt)
{
	store_reads++;
	return fail_read ? -EIO : __real_nvs_read_hist(fs, id, data, size, cnt);
}

#define BUDGET_NODE DT_CHOSEN(kfsw_boot_budget_partition)

static bool in_store(off_t offset)
{
	return offset >= DT_REG_ADDR(BUDGET_NODE) &&
	       offset < DT_REG_ADDR(BUDGET_NODE) + DT_REG_SIZE(BUDGET_NODE);
}

static int guard_write_byte(const struct device *device, off_t offset, uint8_t value)
{
	ARG_UNUSED(device);
	if (in_store(offset) && ++flash_events == guard_cut) {
		printk("GUARD CUT: byte %u\n", flash_events);
		posix_exit(0);
	}
	return value;
}

static int guard_erase_unit(const struct device *device, off_t offset)
{
	size_t size;
	uint8_t *memory = flash_simulator_get_memory(device, &size);
	const struct flash_simulator_params *params = flash_simulator_get_params(device);

	zassert_true(offset >= 0 && offset + params->erase_unit <= size);
	if (in_store(offset)) {
		store_erases++;
		if (cut_during_erase) {
			memset(memory + offset, params->erase_value, params->erase_unit / 2U);
			printk("GUARD CUT: partial sector erase\n");
			posix_exit(0);
		}
	}
	memset(memory + offset, params->erase_value, params->erase_unit);
	return 0;
}

static const struct flash_simulator_cb guard_callbacks = {
	.write_byte = guard_write_byte,
	.erase_unit = guard_erase_unit,
};

static void watch_store(void)
{
	flash_simulator_set_callbacks(DEVICE_DT_GET(DT_MTD_FROM_FIXED_PARTITION(BUDGET_NODE)),
				      &guard_callbacks);
}

static uint8_t remaining(void)
{
	uint8_t left;
	uint8_t maximum;
	kfsw_boot_budget_get(&left, &maximum);
	return left;
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	if (hosted) {
		return;
	}
	fail_write = false;
	fail_read = false;
	malformed_guard = false;
	zassert_ok(kfsw_boot_budget_golden_acknowledge());
	swap_type = BOOT_SWAP_TYPE_NONE;
	zassert_ok(kfsw_boot_budget_set_max(3U));
	zassert_ok(kfsw_boot_budget_refill());
}

ZTEST(boot_budget, test_guard_failures_and_budget_operations)
{
	zassert_ok(kfsw_boot_budget_golden_check());
	fail_write = true;
	zassert_equal(kfsw_boot_budget_golden_claim(), -EIO);
	zassert_equal(kfsw_boot_budget_golden_blocked(), UINT8_MAX);
	fail_write = false;
	zassert_ok(kfsw_boot_budget_golden_claim());
	zassert_equal(kfsw_boot_budget_golden_claim(), -EALREADY);
	zassert_ok(kfsw_boot_budget_start(false));
	zassert_ok(kfsw_boot_budget_mark_stable());
	zassert_ok(kfsw_boot_budget_refill());
	zassert_ok(kfsw_boot_budget_set_left(0U));
	zassert_ok(kfsw_boot_budget_set_max(10U));
	zassert_equal(kfsw_boot_budget_golden_check(), -EALREADY);
	fail_read = true;
	zassert_equal(kfsw_boot_budget_golden_check(), -EIO);
	zassert_equal(kfsw_boot_budget_golden_blocked(), UINT8_MAX);
	fail_read = false;
	malformed_guard = true;
	zassert_equal(kfsw_boot_budget_golden_check(), -EBADMSG);
	zassert_equal(kfsw_boot_budget_golden_blocked(), UINT8_MAX);
	zassert_ok(kfsw_boot_budget_golden_acknowledge());
	malformed_guard = false;
	zassert_ok(kfsw_boot_budget_golden_check());
	zassert_ok(kfsw_boot_budget_golden_claim());
	fail_write = true;
	zassert_equal(kfsw_boot_budget_golden_acknowledge(), -EIO);
	zassert_equal(kfsw_boot_budget_golden_blocked(), UINT8_MAX);
	fail_write = false;
	zassert_equal(kfsw_boot_budget_golden_check(), -EALREADY);
}

ZTEST(boot_budget, test_guard_parameter_samples_cache_only)
{
	const struct kfsw_param_definition_set *sets[] = {&kfsw_boot_param_definitions};
	struct kfsw_param_value value;

	zassert_ok(kfsw_param_init(sets, ARRAY_SIZE(sets)));
	zassert_equal(kfsw_boot_param_definitions.table, 32U);
	bool found = false;

	for (size_t i = 0; i < kfsw_boot_param_definitions.count; i++) {
		const struct kfsw_param_definition *definition =
			&kfsw_boot_param_definitions.definitions[i];

		if (strcmp(definition->name, "boot_golden_blocked") == 0) {
			zassert_equal(definition->offset, 0x3eU);
			zassert_equal(definition->flags, KFSW_PARAM_FLAG_READ_ONLY);
			found = true;
		}
	}
	zassert_true(found);
	zassert_ok(kfsw_param_get("boot_golden_blocked", &value));
	zassert_equal(value.type, KFSW_PARAM_U8);
	zassert_equal(value.scalar.u8, 0U);
	zassert_equal(kfsw_param_set("boot_golden_blocked", &value), -EACCES);
	zassert_ok(kfsw_boot_budget_golden_claim());
	unsigned int reads = store_reads;

	fail_read = true;
	zassert_ok(kfsw_param_get("boot_golden_blocked", &value));
	zassert_equal(value.scalar.u8, 1U);
	zassert_equal(store_reads, reads);
	zassert_equal(kfsw_boot_budget_golden_check(), -EIO);
	reads = store_reads;
	zassert_ok(kfsw_param_get("boot_golden_blocked", &value));
	zassert_equal(value.scalar.u8, UINT8_MAX);
	zassert_equal(store_reads, reads);
	fail_read = false;
}

ZTEST(boot_budget, test_restart_sequence_and_healthy_boot_never_refills)
{
	zassert_equal(remaining(), 3U);
	zassert_ok(kfsw_boot_budget_start(false));
	zassert_equal(remaining(), 2U);
	zassert_ok(kfsw_boot_budget_start(false));
	zassert_equal(remaining(), 1U);
	zassert_ok(kfsw_boot_budget_start(false));
	zassert_equal(remaining(), 0U);
	zassert_ok(kfsw_boot_budget_start(false));
	zassert_equal(remaining(), 0U);
}

ZTEST(boot_budget, test_last_attempt_still_runs_the_application)
{
	zassert_ok(kfsw_boot_budget_set_left(1U));
	zassert_ok(kfsw_boot_budget_start(false));
	zassert_equal(remaining(), 0U);
	zassert_false(kfsw_boot_budget_spent());
	zassert_ok(kfsw_boot_budget_start(false));
	zassert_equal(remaining(), 0U);
	zassert_true(kfsw_boot_budget_spent());
}

ZTEST(boot_budget, test_ground_parameter_refills_and_limits)
{
	const struct kfsw_param_definition_set *sets[] = {&kfsw_boot_param_definitions};
	struct kfsw_param_value value = {.type = KFSW_PARAM_U8, .size = 1U, .scalar.u8 = 3U};
	zassert_ok(kfsw_boot_budget_start(false));
	zassert_ok(kfsw_boot_budget_golden_claim());
	zassert_ok(kfsw_param_init(sets, ARRAY_SIZE(sets)));
	zassert_equal(remaining(), 2U);
	zassert_ok(kfsw_param_set("boot_attempts_left", &value));
	zassert_equal(remaining(), 3U);
	value.scalar.u8 = 5U;
	zassert_ok(kfsw_param_set("boot_attempts_max", &value));
	zassert_equal(remaining(), 3U);
	value.scalar.u8 = 4U;
	zassert_equal(kfsw_param_set("boot_attempts_max", &value), -EINVAL);
	value.scalar.u8 = 6U;
	zassert_equal(kfsw_param_set("boot_attempts_left", &value), -ERANGE);
	zassert_ok(kfsw_boot_budget_start(false));
	zassert_equal(remaining(), 2U);
	zassert_ok(kfsw_storage_init());
	zassert_ok(kfsw_storage_mount());
	zassert_ok(kfsw_param_persist_save());
	zassert_ok(kfsw_boot_budget_start(false));
	zassert_equal(remaining(), 1U);
	zassert_ok(kfsw_param_persist_load());
	zassert_equal(remaining(), 1U, "snapshot must not refill early consumption");
	zassert_ok(kfsw_param_restore_defaults());
	zassert_equal(remaining(), 1U, "RAM defaults must not refill the flash record");
	zassert_equal(kfsw_boot_budget_golden_check(), -EALREADY);
}

ZTEST(boot_budget, test_nucleo_commanded_evidence_and_watchdog)
{
	struct kfsw_lastwords note;
	kfsw_lastwords_write(KFSW_LASTWORDS_COMMANDED, 0U, 1U, 1U);
	zassert_true(kfsw_lastwords_take(&note));
	/* STM32's software reset can also latch PIN; neither alone is evidence. */
	zassert_true(kfsw_boot_budget_commanded(RESET_SOFTWARE | RESET_PIN,
						note.reason == KFSW_LASTWORDS_COMMANDED));
	zassert_ok(kfsw_boot_budget_start(true));
	zassert_equal(remaining(), 3U);
	zassert_false(kfsw_lastwords_take(&note));
	zassert_false(kfsw_boot_budget_commanded(RESET_SOFTWARE, false));
	zassert_false(kfsw_boot_budget_commanded(RESET_WATCHDOG | RESET_SOFTWARE, true));
	zassert_false(kfsw_boot_budget_commanded(RESET_BROWNOUT | RESET_SOFTWARE, true));
	zassert_false(kfsw_boot_budget_commanded(RESET_POR, true));
	zassert_false(kfsw_boot_budget_commanded(0U, true));
	zassert_ok(kfsw_boot_budget_start(false));
	zassert_equal(remaining(), 2U);
}

ZTEST(boot_budget, test_write_failure_does_not_cancel_consumption)
{
	fail_write = true;
	zassert_equal(kfsw_boot_budget_start(false), -EIO);
	zassert_equal(remaining(), 2U);
	zassert_equal(kfsw_boot_budget_set_left(3U), -EIO);
	zassert_equal(remaining(), 2U);
}

ZTEST(boot_budget, test_fwu_install_refills)
{
	struct kfsw_fwu_status status;
	memset(image, 0x55, sizeof(image));
	zassert_ok(kfsw_boot_budget_set_left(1U));
	zassert_ok(kfsw_fwu_begin(sizeof(image), crc32_ieee(image, sizeof(image))));
	zassert_ok(kfsw_fwu_write(0U, image, sizeof(image)));
	zassert_ok(kfsw_fwu_get_status(&status));
	zassert_equal(remaining(), 1U);
	zassert_ok(kfsw_fwu_session_verify(&status.handle, &status));
	zassert_ok(kfsw_fwu_session_activate(&status.handle, &status));
	zassert_equal(remaining(), 3U);
	zassert_ok(kfsw_fwu_session_abort(&status.handle, &status));
}

ZTEST(boot_budget, test_mcuboot_revert_precedes_golden_and_does_not_refill)
{
	const struct flash_area *area;
	enum kfsw_golden_outcome outcome;
	struct kfsw_fwu_status status;
	uint8_t actual[32];

	golden_image_build(image, sizeof(image), 0x77U);
	zassert_ok(flash_area_open(DT_FIXED_PARTITION_ID(DT_CHOSEN(kfsw_golden_partition)), &area));
	zassert_ok(flash_area_flatten(area, 0U, area->fa_size));
	zassert_ok(flash_area_write(area, 0U, image, sizeof(image)));
	flash_area_close(area);
	zassert_ok(kfsw_boot_budget_set_left(1U));
	zassert_ok(kfsw_boot_budget_start(false));
	swap_type = BOOT_SWAP_TYPE_REVERT;
	zassert_equal(kfsw_golden_check(&outcome), -EBUSY);
	zassert_equal(outcome, KFSW_GOLDEN_NOT_NEEDED);
	zassert_equal(remaining(), 0U);
	zassert_ok(kfsw_boot_budget_golden_check());
	/* MCUboot has reverted before the old application next executes. */
	swap_type = BOOT_SWAP_TYPE_NONE;
	zassert_ok(kfsw_boot_budget_start(false));
	zassert_equal(remaining(), 0U);
	zassert_ok(kfsw_golden_check(&outcome));
	zassert_equal(outcome, KFSW_GOLDEN_INSTALLED);
	zassert_ok(flash_area_open(DT_FIXED_PARTITION_ID(DT_CHOSEN(kfsw_fwu_partition)), &area));
	zassert_ok(flash_area_read(area, kfsw_fwu_slot_write_offset(), actual, sizeof(actual)));
	zassert_mem_equal(actual, image, sizeof(actual));
	flash_area_close(area);
	zassert_ok(kfsw_fwu_get_status(&status));
	zassert_ok(kfsw_fwu_session_abort(&status.handle, &status));
}

ZTEST(boot_budget, test_invalid_note_spends_attempt)
{
	struct kfsw_lastwords note;
	kfsw_lastwords_write(KFSW_LASTWORDS_COMMANDED, 0U, 1U, 1U);
	bad_note_crc = true;
	zassert_false(kfsw_lastwords_take(&note));
	bad_note_crc = false;
	zassert_false(kfsw_boot_budget_commanded(RESET_SOFTWARE,
						 note.reason == KFSW_LASTWORDS_COMMANDED));
	zassert_ok(kfsw_boot_budget_start(false));
	zassert_equal(remaining(), 2U);
}

ZTEST(boot_budget, test_hosted_prepare)
{
	const struct flash_area *area;
	if (!hosted) {
		ztest_test_skip();
	}
	golden_image_build(image, sizeof(image), 0x77U);
	zassert_ok(flash_area_open(DT_FIXED_PARTITION_ID(DT_CHOSEN(kfsw_golden_partition)), &area));
	zassert_ok(flash_area_flatten(area, 0U, area->fa_size));
	zassert_ok(flash_area_write(area, 0U, image, sizeof(image)));
	flash_area_close(area);
	zassert_ok(kfsw_boot_budget_refill());
	zassert_ok(kfsw_boot_budget_golden_acknowledge());
	printk("BOOT BUDGET: prepared left=%u\n", remaining());
}

ZTEST(boot_budget, test_hosted_inspect)
{
	if (!hosted) {
		ztest_test_skip();
	}
	printk("BOOT BUDGET: application left=%u guard=%u\n", remaining(),
	       kfsw_boot_budget_golden_blocked());
}

ZTEST(boot_budget, test_hosted_golden)
{
	uint8_t left;
	uint8_t maximum;
	if (!hosted) {
		ztest_test_skip();
	}
	zassert_true(IS_ENABLED(CONFIG_KFSW_GOLDEN_IMAGE));
	zassert_false(IS_ENABLED(CONFIG_KFSW_BOOT_BUDGET));
	zassert_equal(kfsw_boot_budget_golden_check(), -EALREADY);
	zassert_equal(kfsw_golden_install(), -ENODEV);
	zassert_ok(kfsw_boot_store_open());
	zassert_ok(kfsw_boot_store_read(&left, &maximum));
	zassert_equal(left, maximum);
	/* Recovery runs the lite front end and no shell, so the only way to see
	   the budget of the image it is about to replace is over CSP. */
	const struct kfsw_param_definition_set *sets[] = {&kfsw_boot_param_definitions};
	struct kfsw_param_value value = {.type = KFSW_PARAM_U8, .size = 1U};
	zassert_ok(kfsw_param_init(sets, ARRAY_SIZE(sets)));
	zassert_ok(kfsw_param_get("boot_attempts_left", &value));
	zassert_equal(value.scalar.u8, left);
	value.scalar.u8 = 1U;
	zassert_ok(kfsw_param_set("boot_attempts_left", &value));
	zassert_ok(kfsw_boot_store_read(&left, &maximum));
	zassert_equal(left, 1U);
	zassert_ok(kfsw_boot_budget_refill());
	printk("BOOT BUDGET: Golden up; no budget consumed; self-install refused\n");
}

ZTEST(boot_budget, test_hosted_claim)
{
	if (!hosted) {
		ztest_test_skip();
	}
	watch_store();
	zassert_ok(kfsw_golden_install());
	printk("GUARD: installation completed\n");
}

ZTEST(boot_budget, test_hosted_guard_check)
{
	if (!hosted) {
		ztest_test_skip();
	}
	int result = kfsw_boot_budget_golden_check();

	zassert_true(result == 0 || result == -EALREADY);
	printk("GUARD: recovered state=%u\n", kfsw_boot_budget_golden_blocked());
}

ZTEST(boot_budget, test_hosted_compact)
{
	if (!hosted) {
		ztest_test_skip();
	}
	zassert_equal(kfsw_boot_budget_golden_check(), -EALREADY);
	watch_store();
	for (unsigned int i = 0; i < 600U; i++) {
		zassert_ok(kfsw_boot_budget_set_left((uint8_t)(i % 3U)));
	}
	zassert_true(store_erases > 0U);
	zassert_equal(kfsw_boot_budget_golden_check(), -EALREADY);
	printk("GUARD: compaction writes=%u erases=%u\n", flash_events, store_erases);
}

ZTEST(boot_budget, test_hosted_unavailable)
{
	if (!hosted) {
		ztest_test_skip();
	}
	zassert_true(kfsw_boot_budget_golden_check() < 0);
	zassert_equal(kfsw_boot_budget_golden_blocked(), UINT8_MAX);
	zassert_true(kfsw_golden_install() < 0);
	printk("GUARD: damaged store refused\n");
}

ZTEST(boot_budget, test_hosted_blocked)
{
	if (!hosted) {
		ztest_test_skip();
	}
	zassert_equal(kfsw_boot_budget_golden_check(), -EALREADY);
	zassert_equal(kfsw_golden_install(), -EALREADY);
	zassert_ok(kfsw_boot_budget_set_left(0U));
	printk("BOOT BUDGET: persistent guard blocks recovery\n");
}

/* Leave the record empty for the next run of this image. The install that
 * brings recovery in refills it, but that write is allowed to fail, and this
 * is the state recovery would then start from.
 */
ZTEST(boot_budget, test_hosted_drain)
{
	uint8_t left;
	uint8_t maximum;
	if (!hosted) {
		ztest_test_skip();
	}
	zassert_ok(kfsw_boot_store_open());
	zassert_ok(kfsw_boot_store_read(&left, &maximum));
	zassert_ok(kfsw_boot_store_write(0U, maximum));
	zassert_ok(kfsw_boot_store_read(&left, &maximum));
	zassert_equal(left, 0U);
	printk("BOOT BUDGET: drained left=%u\n", left);
}

ZTEST(boot_budget, test_hosted_golden_refills_at_startup)
{
	uint8_t left;
	uint8_t maximum;
	if (!hosted) {
		ztest_test_skip();
	}
	zassert_true(IS_ENABLED(CONFIG_KFSW_GOLDEN_IMAGE));
	zassert_ok(kfsw_boot_store_open());
	zassert_ok(kfsw_boot_store_read(&left, &maximum));
	zassert_equal(left, maximum, "recovery must start the count again");
	printk("BOOT BUDGET: Golden refilled at startup left=%u\n", left);
}

ZTEST(boot_budget, test_read_failure_leaves_budget_unavailable)
{
	fail_read = true;
	zassert_equal(kfsw_boot_budget_start(false), -EIO);
	zassert_equal(remaining(), UINT8_MAX);
	fail_read = false;
	zassert_ok(kfsw_boot_budget_start(false));
	zassert_equal(remaining(), 2U);
}

ZTEST(boot_budget, test_empty_golden_keeps_application_behavior)
{
	const struct flash_area *area;
	enum kfsw_golden_outcome outcome;
	zassert_ok(flash_area_open(DT_FIXED_PARTITION_ID(DT_CHOSEN(kfsw_golden_partition)), &area));
	zassert_ok(flash_area_flatten(area, 0U, area->fa_size));
	flash_area_close(area);
	zassert_ok(kfsw_boot_budget_set_left(0U));
	zassert_equal(kfsw_golden_check(&outcome), -ENOENT);
	zassert_equal(outcome, KFSW_GOLDEN_NOT_NEEDED);
}

/* B204 (owner 2026-11-22): an invalid record continues from the last good
 * count in NVS history, so it cannot grant a failing image a fresh budget. */
ZTEST(boot_budget, test_invalid_record_continues_from_the_last_good_count)
{
	zassert_ok(kfsw_boot_store_write(3U, 3U));
	zassert_ok(kfsw_boot_budget_start(false));
	zassert_equal(remaining(), 2U);
	/* Out of range for its maximum, then an unsupported maximum. */
	zassert_ok(kfsw_boot_store_write(7U, 3U));
	zassert_ok(kfsw_boot_budget_start(false));
	zassert_equal(remaining(), 1U, "an invalid record granted a fresh budget");
	zassert_ok(kfsw_boot_store_write(2U, 4U));
	zassert_ok(kfsw_boot_budget_start(true));
	zassert_equal(remaining(), 1U);
	zassert_ok(kfsw_boot_budget_set_left(3U), "the ground must be able to repair it");
	zassert_ok(kfsw_boot_budget_start(false));
	zassert_equal(remaining(), 2U);
}

ZTEST(boot_budget, test_maximum_changes_never_refill)
{
	zassert_ok(kfsw_boot_budget_set_max(10U));
	zassert_equal(remaining(), 3U);
	zassert_ok(kfsw_boot_budget_set_left(10U));
	zassert_ok(kfsw_boot_budget_set_max(5U));
	zassert_equal(remaining(), 5U);
	zassert_ok(kfsw_boot_budget_set_max(3U));
	zassert_equal(remaining(), 3U);
	zassert_equal(kfsw_boot_budget_set_max(0U), -EINVAL);
	zassert_equal(kfsw_boot_budget_set_max(7U), -EINVAL);
}

ZTEST(boot_budget, test_stable_run_refills_a_spent_budget)
{
	zassert_ok(kfsw_boot_budget_start(false));
	zassert_ok(kfsw_boot_budget_start(false));
	zassert_equal(remaining(), 1U);
	zassert_ok(kfsw_boot_budget_mark_stable());
	zassert_equal(remaining(), 3U);
	fail_write = true;
	zassert_ok(kfsw_boot_budget_mark_stable(), "a full budget is not written again");
	fail_write = false;
	zassert_ok(kfsw_boot_budget_set_max(10U));
	fail_write = true;
	zassert_equal(kfsw_boot_budget_mark_stable(), -EIO);
	zassert_equal(remaining(), 3U);
	fail_write = false;
	zassert_ok(kfsw_boot_budget_mark_stable());
	zassert_equal(remaining(), 10U);
}

ZTEST_SUITE(boot_budget, NULL, NULL, before, NULL, NULL);
