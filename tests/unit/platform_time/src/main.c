#include <errno.h>
#include <stdint.h>
#include <time.h>

#include <zephyr/drivers/rtc.h>
#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <kfsw/platform/time.h>
#include <kfsw/platform/wallclock.h>

ZTEST(platform_time, test_monotonic_reads_do_not_go_backwards)
{
	uint64_t previous_ms = kfsw_time_monotonic_ms();
	uint64_t previous_us = kfsw_time_monotonic_us();

	for (size_t i = 0; i < 64U; i++) {
		const uint64_t current_ms = kfsw_time_monotonic_ms();
		const uint64_t current_us = kfsw_time_monotonic_us();

		zassert_true(current_ms >= previous_ms, "millisecond clock moved backwards");
		zassert_true(current_us >= previous_us, "microsecond clock moved backwards");
		previous_ms = current_ms;
		previous_us = current_us;
	}
}

ZTEST(platform_time, test_sleep_advances_both_time_units_consistently)
{
	const uint64_t start_ms = kfsw_time_monotonic_ms();
	const uint64_t start_us = kfsw_time_monotonic_us();

	k_sleep(K_MSEC(5));

	const uint64_t end_us = kfsw_time_monotonic_us();
	const uint64_t end_ms = kfsw_time_monotonic_ms();
	const uint64_t elapsed_ms = end_ms - start_ms;
	const uint64_t elapsed_us = end_us - start_us;

	zassert_true(elapsed_ms >= 5U, "millisecond clock did not advance");
	zassert_true(elapsed_us >= 5000U, "microsecond clock did not advance");
	zassert_within(elapsed_us, elapsed_ms * 1000U, 1000U,
		       "time units disagree after the same sleep");
}

#if CONFIG_RTC
ZTEST(platform_time, test_wallclock_round_trip)
{
	/* Epoch, leap days in 2000 and 2024, and the last signed 32-bit second. */
	static const int64_t timestamps[] = {0, 951868799, 1709251199, INT32_MAX};
	int64_t seconds = -1;

	zassert_true(kfsw_wallclock_is_present());
	zassert_equal(kfsw_wallclock_get(NULL), -EINVAL);
	for (size_t i = 0; i < ARRAY_SIZE(timestamps); i++) {
		zassert_ok(kfsw_wallclock_set(timestamps[i]));
		zassert_ok(kfsw_wallclock_get(&seconds));
		zassert_equal(seconds, timestamps[i]);
	}
	zassert_equal(kfsw_wallclock_set(-1), -EINVAL);
	zassert_true(kfsw_wallclock_set(INT64_MAX) < 0);
	zassert_ok(kfsw_wallclock_get(&seconds));
	zassert_equal(seconds, INT32_MAX);
}

ZTEST(platform_time, test_wallclock_handles_dates_beyond_2038)
{
	const struct device *rtc = DEVICE_DT_GET(DT_CHOSEN(kfsw_rtc));
	const struct rtc_time march_2100 = {.tm_year = 200, .tm_mon = 2, .tm_mday = 1};
	const int64_t timestamp = 4107542400LL;
	int64_t seconds = -1;

	/* A narrow time_t limits gmtime_r, but never the 64-bit read path. */
	zassert_ok(rtc_set_time(rtc, &march_2100));
	if (sizeof(time_t) == sizeof(int32_t)) {
		zassert_equal(kfsw_wallclock_set(timestamp), -ERANGE);
	} else {
		zassert_ok(kfsw_wallclock_set(timestamp));
	}
	zassert_ok(kfsw_wallclock_get(&seconds));
	zassert_equal(seconds, timestamp);
}

ZTEST(platform_time, test_invalid_calendar_does_not_become_a_timestamp)
{
	const struct device *rtc = DEVICE_DT_GET(DT_CHOSEN(kfsw_rtc));
	static const struct rtc_time invalid[] = {
		{.tm_year = 69, .tm_mon = 11, .tm_mday = 31},
		{.tm_year = 123, .tm_mon = 1, .tm_mday = 29},
		{.tm_year = 200, .tm_mon = 1, .tm_mday = 29},
		{.tm_year = 124, .tm_mon = 3, .tm_mday = 31},
		{.tm_year = 124, .tm_mon = 12, .tm_mday = 1},
		{.tm_year = 124, .tm_mday = 0},
		{.tm_year = 124, .tm_mday = 1, .tm_hour = 24},
		{.tm_year = 124, .tm_mday = 1, .tm_min = -1},
		{.tm_year = 124, .tm_mday = 1, .tm_sec = 60},
	};
	int64_t seconds = -1;

	/* The native RTC emulator accepts raw fields, including impossible dates. */
	for (size_t i = 0; i < ARRAY_SIZE(invalid); i++) {
		zassert_ok(rtc_set_time(rtc, &invalid[i]));
		zassert_equal(kfsw_wallclock_get(&seconds), -ERANGE, "calendar %zu", i);
		zassert_equal(seconds, -1);
	}
}
#else
ZTEST(platform_time, test_wallclock_absent)
{
	int64_t seconds = -1;

	zassert_false(kfsw_wallclock_is_present());
	zassert_equal(kfsw_wallclock_get(&seconds), -ENOTSUP);
	zassert_equal(kfsw_wallclock_set(0), -ENOTSUP);
	zassert_equal(seconds, -1);
}
#endif

ZTEST_SUITE(platform_time, NULL, NULL, NULL, NULL, NULL);
