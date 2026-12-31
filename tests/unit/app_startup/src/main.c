#include <stdarg.h>
#include <zephyr/ztest.h>

#undef CONFIG_BOOTLOADER_MCUBOOT
#define CONFIG_BOOTLOADER_MCUBOOT 1
#undef CONFIG_MCUBOOT_IMG_MANAGER
#define CONFIG_MCUBOOT_IMG_MANAGER 1
#undef CONFIG_KFSW_BOOT_CONFIRM_AT_START
#define CONFIG_KFSW_BOOT_CONFIRM_AT_START (SCENARIO != 1)
#undef CONFIG_KFSW_BOOT_BUDGET
#define CONFIG_KFSW_BOOT_BUDGET 1
#if SCENARIO == 2 || SCENARIO == 11
#define CONFIG_KFSW_FWU 1
#define CONFIG_KFSW_FWU_FILES 1
#endif
#define main kfsw_app_main
#include "../../../../app/src/main.c"
#undef main

BUILD_ASSERT(!IS_ENABLED(CONFIG_KFSW_CSP_LIVENESS), "no router in this composition");

#if defined(CONFIG_KFSW_APP_STAGE_CSP_MS) || defined(CONFIG_KFSW_APP_STAGE_REMOTE_MS)
#error "network stage budgets require CSP"
#endif

static unsigned int order;
#if CONFIG_KFSW_FWU_FILES
static unsigned int mount_order;
static unsigned int mount_calls;
const struct kfsw_param_definition_set kfsw_fwu_param_definitions;

int kfsw_fwu_files_mount(void)
{
	mount_order = ++order;
	mount_calls++;
	return SCENARIO == 11 ? -EIO : 0;
}
#endif
static unsigned int delay_reads;
static uint32_t delay_budget;
static uint8_t stages[12];
static size_t stage_count;
static unsigned int parameters_order;
static unsigned int restore_order;
static unsigned int commands_order;
static unsigned int journal_order;
static unsigned int runtime_order;
static unsigned int confirm_order;
static unsigned int stable_order;
static unsigned int stable_calls;
static unsigned int reports;
static unsigned int failures;
static K_SEM_DEFINE(finished, 0, 1);
static struct k_thread app_thread;
static K_THREAD_STACK_DEFINE(app_stack, 4096);

const struct kfsw_param_definition_set kfsw_board_param_definitions;
const struct kfsw_param_definition_set kfsw_system_param_definitions;
const struct kfsw_param_definition_set kfsw_telemetry_param_definitions;
const struct kfsw_param_definition_set kfsw_storage_param_definitions;
const struct kfsw_param_definition_set kfsw_watchdog_param_definitions;
const struct kfsw_param_definition_set kfsw_log_param_definitions;
const struct kfsw_param_definition_set kfsw_param_param_definitions;
const struct kfsw_param_definition_set kfsw_boot_param_definitions;
const struct kfsw_param_definition_set kfsw_event_param_definitions;
const struct kfsw_param_definition_set kfsw_command_param_definitions;
const struct kfsw_param_definition_set kfsw_health_param_definitions;
int kfsw_param_init(const struct kfsw_param_definition_set *const *sets, size_t count)
{
	ARG_UNUSED(sets);
	ARG_UNUSED(count);
	parameters_order = ++order;
	return SCENARIO == 10 ? -EINVAL : 0;
}
int kfsw_param_persist_load(void)
{
	restore_order = ++order;
	return SCENARIO == 7 ? -EIO : 0;
}
int kfsw_param_persist_save_one(const char *name)
{
	zassert_str_equal(name, "boot_count");
	return 0;
}
void kfsw_boot_count_restart(void)
{
}
uint16_t kfsw_system_boot_delay_ms(void)
{
	delay_reads++;
	return 2U;
}
uint16_t kfsw_system_app_report_ms(void)
{
	return 100U;
}

const struct kfsw_command_definition_set kfsw_app_command_definitions;
const struct kfsw_command_definition_set kfsw_storage_command_definitions;
int kfsw_command_init(const struct kfsw_command_definition_set *const *sets, size_t count)
{
	ARG_UNUSED(sets);
	ARG_UNUSED(count);
	commands_order = ++order;
	return SCENARIO == 3 ? -EIO : 0;
}
int kfsw_storage_init(void)
{
	return 0;
}
int kfsw_storage_mount(void)
{
	return 0;
}
int kfsw_platform_watchdog_init(void)
{
	return 0;
}
int kfsw_platform_watchdog_start(void)
{
	return 0;
}
int kfsw_boot_diagnostics_start(void)
{
	++order;
	return 0;
}
int kfsw_journal_start(void)
{
	journal_order = ++order;
	return SCENARIO == 8 ? -EIO : 0;
}
int kfsw_health_register(const char *name, uint32_t deadline, uint8_t *handle)
{
	ARG_UNUSED(name);
	ARG_UNUSED(deadline);
	*handle = 0U;
	return 0;
}
int kfsw_health_startup_begin(uint8_t id, const char *name, uint32_t budget)
{
	return kfsw_health_startup_next(id, name, budget);
}
int kfsw_health_startup_next(uint8_t id, const char *name, uint32_t budget)
{
	ARG_UNUSED(name);
	if (stage_count >= ARRAY_SIZE(stages)) {
		return -EOVERFLOW;
	}
	stages[stage_count++] = id;
	if (id == 7U) {
		delay_budget = budget;
	}
	return 0;
}
int kfsw_health_start(void)
{
	runtime_order = ++order;
	return SCENARIO == 4 ? -EIO : 0;
}
int kfsw_health_get_startup_status(struct kfsw_health_startup_status *status)
{
	status->phase = (SCENARIO == 4 || SCENARIO == 6) ? KFSW_HEALTH_PHASE_STARTUP
							 : KFSW_HEALTH_PHASE_RUNTIME;
	return 0;
}
int kfsw_boot_confirm_image(void)
{
	confirm_order = ++order;
	return SCENARIO == 5 ? -EIO : 0;
}
int kfsw_boot_budget_runtime_start(void)
{
	stable_order = ++order;
	stable_calls++;
	return SCENARIO == 9 && stable_calls < 3U ? -EIO : 0;
}
void kfsw_log_write(uint8_t module, uint8_t severity, const char *format, ...)
{
	ARG_UNUSED(module);
	ARG_UNUSED(severity);
	ARG_UNUSED(format);
}
void kfsw_log_write_marker(uint8_t module, const char *format, ...)
{
	va_list args;

	ARG_UNUSED(module);
	ARG_UNUSED(format);
	va_start(args, format);
	(void)va_arg(args, const char *);
	failures = va_arg(args, unsigned int);
	va_end(args);
}
void kfsw_boot_service_start(void)
{
}
int kfsw_health_report(uint8_t handle)
{
	ARG_UNUSED(handle);
	if (SCENARIO == 9 && ++reports < 4U) {
		return 0;
	}
	k_sem_give(&finished);
	k_sleep(K_FOREVER);
	return 0;
}
static void execute(void *a, void *b, void *c)
{
	ARG_UNUSED(a);
	ARG_UNUSED(b);
	ARG_UNUSED(c);
	(void)kfsw_app_main();
}
ZTEST(app_startup, test_readiness_controls_confirmation_and_stability)
{
	k_thread_create(&app_thread, app_stack, K_THREAD_STACK_SIZEOF(app_stack), execute, NULL,
			NULL, NULL, 5, 0, K_NO_WAIT);
	zassert_ok(k_sem_take(&finished, K_SECONDS(2)));
	k_thread_abort(&app_thread);
#if CONFIG_KFSW_FWU_FILES
	zassert_equal(mount_calls, 1U);
	zassert_true(mount_order < parameters_order);
#endif
	zassert_true(parameters_order > 0U);
	zassert_true(commands_order > parameters_order);
#if SCENARIO == 10
	zassert_equal(restore_order, 0U);
	zassert_equal(delay_reads, 0U);
#else
	zassert_true(restore_order > parameters_order);
	zassert_true(commands_order > restore_order);
	zassert_equal(delay_reads, 1U);
#endif
#if CONFIG_KFSW_APP_STARTUP_SUPERVISION
	/* IDs are part of the startup diagnostics. This node has no CSP. */
	static const uint8_t expected[] = {
		1, 2,  3,  4, 5,
#if SCENARIO != 10
		6, 7,
#endif
		8, 11, 12,
	};
	zassert_equal(stage_count, ARRAY_SIZE(expected));
	zassert_mem_equal(stages, expected, sizeof(expected));
	zassert_equal(delay_budget,
		      SCENARIO == 10 ? 0U : 2U + CONFIG_KFSW_APP_STAGE_BOOT_DELAY_ALLOWANCE_MS);
#else
	zassert_equal(stage_count, 0U);
#endif
	zassert_true(journal_order > commands_order);
	zassert_true(runtime_order > journal_order);
#if SCENARIO == 1
	zassert_equal(confirm_order, 0U);
	zassert_true(stable_order > runtime_order);
#elif SCENARIO == 2
	zassert_equal(failures, 0U);
	zassert_true(confirm_order > runtime_order);
	zassert_true(stable_order > confirm_order);
#elif SCENARIO == 5
	zassert_true(confirm_order > runtime_order);
	zassert_true(stable_order > confirm_order);
	zassert_equal(failures, 1U);
#elif SCENARIO == 4 || SCENARIO == 6
	zassert_equal(confirm_order, 0U);
	zassert_equal(stable_order, 0U);
	zassert_equal(failures, SCENARIO == 6 ? 0U : 1U);
#elif SCENARIO == 9
	zassert_true(confirm_order > runtime_order);
	zassert_true(stable_order > confirm_order);
	zassert_equal(stable_calls, 3U, "start failures must be retried until success");
	zassert_equal(failures, 1U, "repeated failures must be counted only once");
#else
	zassert_equal(confirm_order, 0U);
	zassert_true(stable_order > runtime_order);
	zassert_equal(stable_calls, 1U);
	zassert_equal(failures, 1U);
#endif
}
ZTEST_SUITE(app_startup, NULL, NULL, NULL, NULL, NULL);
