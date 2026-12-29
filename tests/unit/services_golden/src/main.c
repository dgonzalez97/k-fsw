#include <errno.h>
#include <zephyr/ztest.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/kvss/nvs.h>
#include <zephyr/sys/byteorder.h>
#include <bootutil/image.h>
#include <kfsw/services/golden.h>
#include <kfsw/services/boot_budget.h>

static bool fail_schedule;
static unsigned int reboot_calls;
static void reboot_handler(struct k_work *work)
{
	ARG_UNUSED(work);
	reboot_calls++;
}
static K_WORK_DELAYABLE_DEFINE(reboot_work, reboot_handler);
int __real_k_work_schedule(struct k_work_delayable *work, k_timeout_t delay);
int __wrap_k_work_schedule(struct k_work_delayable *work, k_timeout_t delay)
{
	return fail_schedule ? -EIO : __real_k_work_schedule(work, delay);
}

static struct k_thread refill_thread;
static struct k_thread recovery_thread;
static K_THREAD_STACK_DEFINE(refill_stack, 2048);
static K_THREAD_STACK_DEFINE(recovery_stack, 2048);
static K_SEM_DEFINE(store_entered, 0, 1);
static K_SEM_DEFINE(store_release, 0, 1);
static K_SEM_DEFINE(recovery_entered, 0, 1);
static K_SEM_DEFINE(recovery_done, 0, 1);
static bool pause_refill;
static int refill_result;
static int recovery_result;

static void refill(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	refill_result = kfsw_boot_budget_mark_stable();
}
static void recover(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	k_sem_give(&recovery_entered);
	recovery_result = kfsw_golden_enter(&reboot_work, 1000U);
	k_sem_give(&recovery_done);
}

static bool fail_write;
ssize_t __real_nvs_write(struct nvs_fs *fs, uint16_t id, const void *data, size_t size);
ssize_t __wrap_nvs_write(struct nvs_fs *fs, uint16_t id, const void *data, size_t size)
{
	if (pause_refill && k_current_get() == &refill_thread) {
		pause_refill = false;
		k_sem_give(&store_entered);
		(void)k_sem_take(&store_release, K_FOREVER);
	}
	return fail_write ? -EIO : __real_nvs_write(fs, id, data, size);
}

static bool fail_open;
static bool fail_read;
int __real_flash_area_open(uint8_t id, const struct flash_area **area);
int __wrap_flash_area_open(uint8_t id, const struct flash_area **area)
{
	return fail_open && id == DT_FIXED_PARTITION_ID(DT_CHOSEN(kfsw_golden_partition))
		       ? -ENODEV
		       : __real_flash_area_open(id, area);
}

int __real_flash_area_read(const struct flash_area *area, off_t offset, void *data, size_t size);
int __wrap_flash_area_read(const struct flash_area *area, off_t offset, void *data, size_t size)
{
	return fail_read && area->fa_id == DT_FIXED_PARTITION_ID(DT_CHOSEN(kfsw_golden_partition))
		       ? -EIO
		       : __real_flash_area_read(area, offset, data, size);
}

ZTEST(golden, test_an_unreadable_partition_is_not_present)
{
	const struct flash_area *area;
	uint8_t header[8] = {0};

	zassert_ok(flash_area_open(DT_FIXED_PARTITION_ID(DT_CHOSEN(kfsw_golden_partition)), &area));
	zassert_ok(flash_area_flatten(area, 0U, area->fa_size));
	sys_put_le32(IMAGE_MAGIC, header);
	zassert_ok(flash_area_write(area, 0U, header, sizeof(header)));
	flash_area_close(area);

	fail_open = true;
	zassert_false(kfsw_golden_present());
	fail_open = false;
	fail_read = true;
	zassert_false(kfsw_golden_present());
	fail_read = false;
	zassert_true(kfsw_golden_present());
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
	zassert_equal(kfsw_golden_enter(&reboot_work, 1000U), -EIO);
	kfsw_boot_budget_get(&left, &maximum);
	zassert_equal(left, maximum);
	fail_write = false;
	zassert_equal(kfsw_golden_enter(NULL, 1000U), -EINVAL);
	zassert_equal(kfsw_golden_enter(&reboot_work, 0U), -EINVAL);
	zassert_ok(kfsw_boot_budget_set_left(1U));
	pause_refill = true;
	fail_schedule = true;
	k_thread_create(&refill_thread, refill_stack, K_THREAD_STACK_SIZEOF(refill_stack), refill,
			NULL, NULL, NULL, 5, 0, K_NO_WAIT);
	zassert_ok(k_sem_take(&store_entered, K_SECONDS(1)));
	k_thread_create(&recovery_thread, recovery_stack, K_THREAD_STACK_SIZEOF(recovery_stack),
			recover, NULL, NULL, NULL, 5, 0, K_NO_WAIT);
	zassert_ok(k_sem_take(&recovery_entered, K_SECONDS(1)));
	int pending = k_sem_take(&recovery_done, K_MSEC(20));

	k_sem_give(&store_release);
	zassert_ok(k_thread_join(&refill_thread, K_SECONDS(1)));
	zassert_ok(k_thread_join(&recovery_thread, K_SECONDS(1)));
	zassert_equal(pending, -EAGAIN, "recovery bypassed an in-flight refill");
	zassert_ok(refill_result);
	zassert_equal(recovery_result, -EIO);
	fail_schedule = true;
	zassert_equal(kfsw_golden_enter(&reboot_work, 1000U), -EIO);
	zassert_equal(kfsw_boot_budget_refill(), -EBUSY);
	zassert_equal(kfsw_boot_budget_mark_stable(), -EBUSY);
	k_thread_create(&refill_thread, refill_stack, K_THREAD_STACK_SIZEOF(refill_stack), refill,
			NULL, NULL, NULL, 5, 0, K_NO_WAIT);
	zassert_ok(k_thread_join(&refill_thread, K_SECONDS(1)));
	zassert_equal(refill_result, -EBUSY);
	zassert_equal(kfsw_boot_budget_set_left(1U), -EBUSY);
	zassert_ok(kfsw_boot_budget_set_max(5U));
	fail_schedule = false;
	zassert_ok(kfsw_golden_enter(&reboot_work, 1000U));
	k_ticks_t deadline = k_work_delayable_expires_get(&reboot_work);
	kfsw_boot_budget_get(&left, &maximum);
	zassert_equal(left, 0U);
	zassert_ok(kfsw_golden_enter(&reboot_work, 2000U));
	zassert_equal(k_work_delayable_expires_get(&reboot_work), deadline);
	zassert_equal(reboot_calls, 0U);
	(void)k_work_cancel_delayable(&reboot_work);
	kfsw_boot_budget_get(&left, &maximum);
	zassert_equal(left, 0U);
}
static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	fail_write = false;
	fail_open = false;
	fail_read = false;
}

ZTEST_SUITE(golden, NULL, NULL, before, NULL, NULL);
