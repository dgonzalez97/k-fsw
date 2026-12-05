#include <errno.h>
#include <string.h>
#include <zephyr/ztest.h>
#include <zephyr/dfu/mcuboot.h>
#include <zephyr/kvss/nvs.h>
#include <zephyr/sys/crc.h>
#include <kfsw/platform/storage.h>
#include <kfsw/services/boot.h>
#include <kfsw/services/boot_budget.h>
#include <kfsw/services/fwu.h>
#include <kfsw/services/parameter.h>

#include <cmdline.h>
#include <posix_native_task.h>
#include <posix_board_if.h>
#include <zephyr/drivers/flash/flash_simulator.h>
#include <kfsw/platform/boot_store.h>

static bool hosted;
static uint32_t entry_cut;
static uint32_t written_bytes;

static void add_model_options(void)
{
	static struct args_struct_t options[] = {
		{.option = "boot_budget_hosted",
		 .type = 'b',
		 .is_switch = true,
		 .dest = &hosted,
		 .descript = "Run the persistent MCUboot decision model"},
		{.option = "entry_cut",
		 .type = 'u',
		 .dest = &entry_cut,
		 .descript = "Cut an entry append before this byte"},
		ARG_TABLE_ENDMARKER,
	};
	native_add_command_line_opts(options);
}
NATIVE_TASK(add_model_options, PRE_BOOT_1, 10);

static int cut_write(const struct device *device, off_t offset, uint8_t value)
{
	ARG_UNUSED(device);
	ARG_UNUSED(offset);
	if (++written_bytes == entry_cut) {
		printk("ENTRY CUT: %u\n", written_bytes);
		posix_exit(0);
	}
	return value;
}
static const struct flash_simulator_cb cut_callbacks = {.write_byte = cut_write};

static bool fail_write;
static uint8_t image[1024];
static const struct kfsw_param_definition_set *const param_sets[] = {
	&kfsw_boot_param_definitions,
	&kfsw_fwu_param_definitions,
};
int mcuboot_swap_type(void)
{
	return BOOT_SWAP_TYPE_NONE;
}
int boot_request_upgrade(int permanent)
{
	ARG_UNUSED(permanent);
	return 0;
}

ssize_t __real_nvs_write(struct nvs_fs *fs, uint16_t id, const void *data, size_t size);
ssize_t __wrap_nvs_write(struct nvs_fs *fs, uint16_t id, const void *data, size_t size)
{
	return fail_write ? -EIO : __real_nvs_write(fs, id, data, size);
}

static uint8_t remaining(void)
{
	uint8_t left, maximum;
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
	zassert_ok(kfsw_boot_budget_set_max(3U));
	zassert_ok(kfsw_boot_budget_refill());
}

ZTEST(boot_budget, test_ground_parameter_refills_and_limits)
{
	struct kfsw_param_value value = {.type = KFSW_PARAM_U8, .size = 1U, .scalar.u8 = 3U};
	zassert_ok(kfsw_boot_budget_set_left(remaining() - 1U));
	zassert_ok(kfsw_param_init(param_sets, ARRAY_SIZE(param_sets)));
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
	zassert_ok(kfsw_boot_budget_set_left(remaining() - 1U));
	zassert_equal(remaining(), 2U);
	zassert_ok(kfsw_storage_init());
	zassert_ok(kfsw_storage_mount());
	zassert_ok(kfsw_param_persist_save());
	zassert_ok(kfsw_boot_budget_set_left(remaining() - 1U));
	zassert_equal(remaining(), 1U);
	zassert_ok(kfsw_param_persist_load());
	zassert_equal(remaining(), 1U, "snapshot must not refill early consumption");
	zassert_ok(kfsw_param_restore_defaults());
	zassert_equal(remaining(), 1U, "RAM defaults must not refill the flash record");
}

ZTEST(boot_budget, test_fwu_install_refills)
{
	struct kfsw_fwu_status status;
	uint32_t refills_failed;
	memset(image, 0x55, sizeof(image));
	zassert_ok(kfsw_boot_budget_set_left(1U));
	zassert_ok(kfsw_fwu_begin(sizeof(image), crc32_ieee(image, sizeof(image))));
	zassert_ok(kfsw_fwu_write(0U, image, sizeof(image)));
	zassert_ok(kfsw_fwu_get_status(&status));
	refills_failed = status.budget_refill_failed;
	zassert_equal(remaining(), 1U);
	zassert_ok(kfsw_fwu_session_verify(&status.handle, &status));
	zassert_ok(kfsw_fwu_session_activate(&status.handle, &status));
	zassert_equal(status.state, KFSW_FWU_READY);
	zassert_equal(status.budget_refill_failed, refills_failed);
	zassert_equal(remaining(), 3U);
	zassert_ok(kfsw_fwu_session_abort(&status.handle, &status));
}

ZTEST(boot_budget, test_fwu_install_keeps_ready_when_the_refill_fails)
{
	struct kfsw_fwu_status before;
	struct kfsw_fwu_status status;
	struct kfsw_param_value value;
	struct kfsw_param_info info;

	memset(image, 0x55, sizeof(image));
	zassert_ok(kfsw_boot_budget_set_left(1U));
	zassert_ok(kfsw_fwu_begin(sizeof(image), crc32_ieee(image, sizeof(image))));
	zassert_ok(kfsw_fwu_write(0U, image, sizeof(image)));
	zassert_ok(kfsw_fwu_get_status(&before));
	zassert_ok(kfsw_fwu_session_verify(&before.handle, &status));
	fail_write = true;
	zassert_ok(kfsw_fwu_session_activate(&status.handle, &status));
	fail_write = false;
	zassert_equal(status.state, KFSW_FWU_READY);
	zassert_equal(status.completed, before.completed + 1U);
	zassert_equal(status.failed, before.failed);
	zassert_equal(status.budget_refill_failed, before.budget_refill_failed + 1U);
	zassert_equal(remaining(), 1U);
	fail_write = true;
	zassert_ok(kfsw_fwu_session_activate(&status.handle, &status));
	fail_write = false;
	zassert_equal(status.state, KFSW_FWU_READY);
	zassert_equal(status.completed, before.completed + 1U);
	zassert_equal(status.budget_refill_failed, before.budget_refill_failed + 1U);
	zassert_ok(kfsw_param_init(param_sets, ARRAY_SIZE(param_sets)));
	zassert_ok(kfsw_param_get("fwu_budget_refill_failed", &value));
	zassert_equal(value.scalar.u32, status.budget_refill_failed);
	zassert_equal(kfsw_param_set("fwu_budget_refill_failed", &value), -EACCES);
	zassert_ok(kfsw_param_get_info("fwu_budget_refill_failed", &info));
	zassert_true(info.read_only);
	zassert_equal(info.offset, 0x3cU);
	zassert_ok(kfsw_fwu_session_abort(&status.handle, &status));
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
	zassert_ok(kfsw_boot_budget_set_left(remaining() - 1U));
	zassert_ok(kfsw_boot_budget_set_left(remaining() - 1U));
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

ZTEST(boot_budget, test_failed_write_preserves_cached_budget)
{
	zassert_ok(kfsw_boot_budget_set_left(1U));
	fail_write = true;
	zassert_equal(kfsw_boot_budget_set_left(3U), -EIO);
	zassert_equal(kfsw_boot_budget_refill(), -EIO);
	zassert_equal(remaining(), 1U);
}

ZTEST(boot_budget, test_evidence_parameters_and_reserved_offset)
{
	struct kfsw_param_value value;
	zassert_ok(kfsw_param_init(param_sets, ARRAY_SIZE(param_sets)));
	zassert_equal(kfsw_param_get("boot_golden_blocked", &value), -ENOENT);
	zassert_ok(kfsw_param_get("boot_golden_reason", &value));
	zassert_equal(value.scalar.u8, UINT8_MAX);
	zassert_equal(kfsw_param_set("boot_golden_reason", &value), -EACCES);
	zassert_ok(kfsw_param_get("boot_golden_entries", &value));
	zassert_equal(value.scalar.u16, UINT16_MAX);
	zassert_equal(kfsw_param_set("boot_golden_entries", &value), -EACCES);
	for (size_t i = 0; i < kfsw_boot_param_definitions.count; i++) {
		zassert_not_equal(kfsw_boot_param_definitions.definitions[i].offset, 0x3eU);
	}
}

ZTEST(boot_budget, test_scheduled_stable_refill)
{
#if CONFIG_KFSW_BOOT_BUDGET_STABLE_S > 0
	zassert_ok(kfsw_boot_budget_set_left(0U));
	k_sleep(K_MSEC(CONFIG_KFSW_BOOT_BUDGET_STABLE_S * 1000 + 10));
	zassert_equal(remaining(), 3U);
#else
	ztest_test_skip();
#endif
}

ZTEST(boot_budget, test_hosted_prepare)
{
	if (!hosted) {
		ztest_test_skip();
	}
	struct kfsw_boot_entry entry = {.last_image = KFSW_BOOT_PRIMARY};
	zassert_ok(kfsw_boot_store_open());
	zassert_ok(kfsw_boot_store_write(3U, 3U));
	zassert_ok(kfsw_boot_store_write_entry(&entry));
	printk("MODEL: prepared\n");
}

ZTEST(boot_budget, test_hosted_boot)
{
	if (!hosted) {
		ztest_test_skip();
	}
	uint8_t left, maximum, next;
	struct kfsw_boot_entry entry;
	enum kfsw_boot_reason reason;
	zassert_ok(kfsw_boot_store_open());
	zassert_ok(kfsw_boot_store_read(&left, &maximum));
	zassert_ok(kfsw_boot_store_read_entry(&entry));
	enum kfsw_boot_image image = kfsw_boot_choose(true, false, left, &next, &reason);
	if (image == KFSW_BOOT_PRIMARY) {
		zassert_ok(kfsw_boot_store_write(next, maximum));
	}
	kfsw_boot_entry_update(&entry, image, reason);
	zassert_ok(kfsw_boot_store_write_entry(&entry));
	printk("MODEL: image=%u left=%u reason=%u entries=%u\n", image, next, reason,
	       entry.entries);
}

ZTEST(boot_budget, test_hosted_refill)
{
	if (!hosted) {
		ztest_test_skip();
	}
	zassert_ok(kfsw_boot_budget_refill());
	printk("MODEL: refilled\n");
}

ZTEST(boot_budget, test_hosted_entry_cut)
{
	if (!hosted) {
		ztest_test_skip();
	}
	struct kfsw_boot_entry entry;
	zassert_ok(kfsw_boot_store_open());
	zassert_ok(kfsw_boot_store_read_entry(&entry));
	kfsw_boot_entry_update(&entry, KFSW_BOOT_GOLDEN, KFSW_BOOT_REASON_BUDGET);
	flash_simulator_set_callbacks(
		DEVICE_DT_GET(DT_MTD_FROM_FIXED_PARTITION(DT_CHOSEN(kfsw_boot_budget_partition))),
		&cut_callbacks);
	zassert_ok(kfsw_boot_store_write_entry(&entry));
	printk("MODEL: entry committed\n");
}

ZTEST_SUITE(boot_budget, NULL, NULL, before, NULL, NULL);
