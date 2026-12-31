#include <errno.h>

#include <zephyr/device.h>
#include <zephyr/drivers/watchdog.h>
#include <zephyr/irq_offload.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/ztest.h>

#include <kfsw/platform/watchdog.h>

K_SEM_DEFINE(feed_seen, 0, 1);
static atomic_t feeds;
static atomic_t wake_on_feed;
static int isr_result;
static int work_result;
K_SEM_DEFINE(work_done, 0, 1);

static uint8_t setup_options[2];
static unsigned int setups;
static bool feed_fails;
static bool setup_fails;
static bool install_fails;
static int64_t last_feed_ms;
static int64_t longest_gap_ms;

#define CHANNEL 3

/* The first call refuses the debugger-pause option, so the fallback is taken. */
static int fake_setup(const struct device *device, uint8_t options)
{
	ARG_UNUSED(device);
	if (setup_fails) {
		return -EIO;
	}
	if (setups < ARRAY_SIZE(setup_options)) {
		setup_options[setups] = options;
	}
	setups++;
	return (setups == 1U) ? -ENOTSUP : 0;
}

static int fake_install(const struct device *device, const struct wdt_timeout_cfg *timeout)
{
	ARG_UNUSED(device);
	zassert_equal(timeout->window.min, 0U);
	zassert_equal(timeout->window.max, 300U);
	/* A callback, or an interrupt instead of a reset, could be blocked. */
	zassert_is_null(timeout->callback);
	zassert_equal(timeout->flags, WDT_FLAG_RESET_SOC);
	return install_fails ? -EIO : CHANNEL;
}

static int fake_feed(const struct device *device, int channel)
{
	ARG_UNUSED(device);
	zassert_equal(channel, CHANNEL);
	if (feed_fails) {
		return -EIO;
	}
	if (atomic_inc(&feeds) > 0) {
		longest_gap_ms = MAX(longest_gap_ms, k_uptime_get() - last_feed_ms);
	}
	last_feed_ms = k_uptime_get();
	if (atomic_get(&wake_on_feed)) {
		k_sem_give(&feed_seen);
	}
	return 0;
}

static DEVICE_API(wdt, test_api) = {
	.setup = fake_setup,
	.install_timeout = fake_install,
	.feed = fake_feed,
};

DEVICE_DT_DEFINE(DT_NODELABEL(test_watchdog), NULL, NULL, NULL, NULL, PRE_KERNEL_1,
		 CONFIG_KERNEL_INIT_PRIORITY_DEVICE, &test_api);

static void release_in_isr(const void *argument)
{
	ARG_UNUSED(argument);
	isr_result = kfsw_platform_watchdog_release();
}

static void release_in_work(struct k_work *work)
{
	ARG_UNUSED(work);
	work_result = kfsw_platform_watchdog_release();
	k_sem_give(&work_done);
}

K_WORK_DEFINE(release_work, release_in_work);

/* One test: the module state is a single global and never walks back. */
ZTEST(platform_watchdog_device, test_handover_drains_the_preempted_keepalive)
{
	const bool starve = IS_ENABLED(KFSW_TEST_DIRECT_STARVATION);
	struct kfsw_platform_watchdog_info info;
	atomic_val_t feeds_after;
	uint32_t counted;

	zassert_equal(kfsw_platform_watchdog_configured_timeout_ms(), 300U);

	/* Nothing works before the device is claimed. */
	zassert_equal(kfsw_platform_watchdog_start(), -EINVAL);
	zassert_equal(kfsw_platform_watchdog_feed(), -EINVAL);
	zassert_equal(kfsw_platform_watchdog_release(), -EINVAL);
	zassert_equal(kfsw_platform_watchdog_stop_feeding(), -EINVAL);
	zassert_ok(kfsw_platform_watchdog_get_info(&info));
	zassert_equal(info.state, KFSW_PLATFORM_WATCHDOG_UNCONFIGURED);
	zassert_equal(info.feeds, 0U);
	zassert_equal(info.since_feed_ms, 0U);
	zassert_false(info.device_bound);

	/* A driver that refuses leaves nothing armed, and a retry can succeed. */
	install_fails = true;
	zassert_equal(kfsw_platform_watchdog_init(), -EIO);
	zassert_equal(kfsw_platform_watchdog_start(), -EINVAL);
	install_fails = false;
	zassert_ok(kfsw_platform_watchdog_init());
	zassert_equal(kfsw_platform_watchdog_init(), -EALREADY);
	setup_fails = true;
	zassert_equal(kfsw_platform_watchdog_start(), -EIO);
	zassert_ok(kfsw_platform_watchdog_get_info(&info));
	zassert_equal(info.state, KFSW_PLATFORM_WATCHDOG_CONFIGURED);
	zassert_false(info.keepalive_owned);
	zassert_equal(atomic_get(&feeds), 0);
	setup_fails = false;
	zassert_ok(kfsw_platform_watchdog_start());
	zassert_equal(atomic_get(&feeds), 1, "arming feeds at once");
	zassert_equal(setups, 2U);
	zassert_equal(setup_options[0], WDT_OPT_PAUSE_HALTED_BY_DBG);
	zassert_equal(setup_options[1], 0U);

	/* The keepalive alone holds the watchdog, with room for two misses. */
	k_sleep(K_MSEC(1000));
	zassert_true(atomic_get(&feeds) >= 9, "%d feeds", (int)atomic_get(&feeds));
	zassert_true(longest_gap_ms <= 120, "%d ms without a feed", (int)longest_gap_ms);
	zassert_ok(kfsw_platform_watchdog_get_info(&info));
	zassert_true(info.since_feed_ms <= 120U);

	irq_offload(release_in_isr, NULL);
	zassert_equal(isr_result, -EWOULDBLOCK);
	zassert_true(k_work_submit(&release_work) >= 0);
	zassert_ok(k_sem_take(&work_done, K_SECONDS(1)));
	zassert_equal(work_result, -EWOULDBLOCK);
	zassert_ok(kfsw_platform_watchdog_get_info(&info));
	zassert_true(info.keepalive_owned);

	/* The workqueue wakes this higher-priority thread from the driver's
	 * feed call. Stopping the keep-alive races the handler's reschedule.
	 */
	atomic_set(&wake_on_feed, 1);
	zassert_ok(k_sem_take(&feed_seen, K_SECONDS(1)));
	if (starve) {
		/* A startup failure can stop feeding before health takes over. */
		zassert_ok(kfsw_platform_watchdog_stop_feeding());
	} else {
		zassert_ok(kfsw_platform_watchdog_release());
	}
	zassert_ok(kfsw_platform_watchdog_get_info(&info));
	zassert_false(info.keepalive_owned);
	feeds_after = atomic_get(&feeds);
	k_sleep(K_MSEC(350));
	zassert_equal(atomic_get(&feeds), feeds_after);
	if (starve) {
		zassert_equal(info.state, KFSW_PLATFORM_WATCHDOG_STARVED);
		zassert_equal(kfsw_platform_watchdog_feed(), -EPERM);
		return;
	}
	zassert_equal(info.state, KFSW_PLATFORM_WATCHDOG_RUNNING);
	zassert_ok(kfsw_platform_watchdog_feed());
	zassert_equal(atomic_get(&feeds), feeds_after + 1);

	/* A driver refusal reaches the caller and does not count as a feed. */
	zassert_ok(kfsw_platform_watchdog_get_info(&info));
	counted = info.feeds;
	feed_fails = true;
	zassert_equal(kfsw_platform_watchdog_feed(), -EIO);
	feed_fails = false;
	zassert_ok(kfsw_platform_watchdog_get_info(&info));
	zassert_equal(info.feeds, counted);

	zassert_ok(kfsw_platform_watchdog_stop_feeding());
	zassert_equal(kfsw_platform_watchdog_feed(), -EPERM);
	/* Starved is terminal: the hardware is counting down to the reset. */
	zassert_equal(kfsw_platform_watchdog_stop_feeding(), -EINVAL);
	zassert_equal(kfsw_platform_watchdog_release(), -EINVAL);
	zassert_equal(kfsw_platform_watchdog_start(), -EINVAL);
	zassert_ok(kfsw_platform_watchdog_get_info(&info));
	zassert_equal(info.state, KFSW_PLATFORM_WATCHDOG_STARVED);
}

ZTEST_SUITE(platform_watchdog_device, NULL, NULL, NULL, NULL, NULL);
