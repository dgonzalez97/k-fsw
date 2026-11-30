#include <errno.h>
#include <stdlib.h>
#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>
#include <zephyr/sys/util.h>
#include <kfsw/comms/csp.h>
#include <kfsw/services/warm_csp.h>
#if CONFIG_KFSW_WATCHDOG
#include <kfsw/platform/watchdog.h>
#endif

static const enum kfsw_warm_core identity =
	IS_ENABLED(CONFIG_WARM_CORE_B) ? KFSW_WARM_B : KFSW_WARM_A;
static const char *const roles[] = {"boot", "active", "standby", "quiescing", "suspect-safe"};
static struct kfsw_warm_peer_info snapshot;
static struct kfsw_warm_window window;
static uint32_t kicks;
static uint32_t checks;
static K_MUTEX_DEFINE(window_lock);

static int cmd_start(const struct shell *shell, size_t argc, char **argv)
{
	char *end;
	uint64_t session;
	int result;
	ARG_UNUSED(argc);
	errno = 0;
	session = strtoull(argv[1], &end, 10);
	if (errno != 0 || *end != '\0' || argv[1][0] == '-' || session == 0U) {
		return -EINVAL;
	}
	result = kfsw_warm_peer_start(identity, session, identity == KFSW_WARM_A ? 3U : 2U, "PEER",
				      (uint64_t)k_uptime_get());
	shell_print(shell, "WARM start result=%d", result);
	return result;
}

static int cmd_status(const struct shell *shell, size_t argc, char **argv)
{
	struct kfsw_warm_peer_info info;
	int result = kfsw_warm_peer_get_info(&info);
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	if (result != 0) {
		return result;
	}
	k_mutex_lock(&window_lock, K_FOREVER);
	shell_print(shell,
		    "WARM core=%c role=%s peer_role=%s phase=%u generation=%u selected=%c "
		    "reason=%u tx=%u rx=%u "
		    "rejected=%u no_buffer=%u route_errors=%u kicks=%u checks=%u ports=0x%x",
		    'A' + identity, roles[info.policy.local.role], roles[info.policy.peer.role],
		    info.policy.local.phase, info.policy.local.generation,
		    'A' + info.policy.local.selected, info.policy.reason, info.tx, info.rx,
		    info.rejected, info.no_buffer, info.route_errors, kicks, checks,
		    CONFIG_KFSW_WARM_PORT_FOLLOW_MASK);
	k_mutex_unlock(&window_lock);
	return 0;
}

static int cmd_handoff(const struct shell *shell, size_t argc, char **argv)
{
	int result = kfsw_warm_peer_request();
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	shell_print(shell, "WARM handoff result=%d", result);
	return result;
}

SHELL_STATIC_SUBCMD_SET_CREATE(warm_commands,
 SHELL_CMD_ARG(start, NULL, "Start with a unique nonzero boot session", cmd_start, 2, 0),
 SHELL_CMD_ARG(status, NULL, "Show simulated role and peer counters", cmd_status, 1, 0),
 SHELL_CMD_ARG(handoff, NULL, "B requests cooperative handoff", cmd_handoff, 1, 0),
 SHELL_SUBCMD_SET_END);
SHELL_CMD_REGISTER(warm, &warm_commands, "Warm role software fixture", NULL);

int main(void)
{
	struct kfsw_warm_inputs inputs = {.healthy = true, .released = true, .recovered = true};
	enum kfsw_warm_role previous = KFSW_WARM_BOOT;
	uint64_t now = (uint64_t)k_uptime_get();
#if CONFIG_KFSW_WATCHDOG
	if (kfsw_platform_watchdog_init() != 0 || kfsw_platform_watchdog_start() != 0 ||
	    kfsw_platform_watchdog_release() != 0 || kfsw_platform_watchdog_feed() != 0) {
		return -EIO;
	}
	now = (uint64_t)k_uptime_get();
#endif
	if (kfsw_warm_window_init(&window, now, CONFIG_KFSW_WARM_WINDOW_MIN_MS,
				  CONFIG_KFSW_WARM_WINDOW_MAX_MS,
				  CONFIG_KFSW_WARM_KICK_PERIOD_MS) != 0 ||
	    kfsw_csp_init() != 0 || kfsw_csp_start() != 0) {
		return -EIO;
	}
	printk("@WARM_READY core=%c simulation=1\n", 'A' + identity);
	while (true) {
		now = (uint64_t)k_uptime_get();
		if (kfsw_warm_peer_get_info(&snapshot) == 0) {
			struct kfsw_warm *policy = &snapshot.policy;
			if (identity == KFSW_WARM_B && policy->select_requested) {
				inputs.selected = policy->local.target;
			} else if (identity == KFSW_WARM_A && policy->paired &&
				   policy->peer.generation == policy->local.generation &&
				   policy->peer.phase >= KFSW_WARM_GRANT) {
				inputs.selected = policy->peer.selected;
			}
			inputs.released = policy->local.role != KFSW_WARM_ACTIVE;
			inputs.recovered =
				(policy->local.role == KFSW_WARM_BOOT && identity == KFSW_WARM_A) ||
				(policy->local.phase == KFSW_WARM_GRANT &&
				 inputs.selected == identity);
			inputs.progress++;
			kfsw_warm_peer_poll(now, &inputs);
			if (previous != policy->local.role) {
				printk("WARM transition core=%c role=%s\n", 'A' + identity,
				       roles[policy->local.role]);
				previous = policy->local.role;
			}
		}
		k_mutex_lock(&window_lock, K_FOREVER);
		checks++;
		if (kfsw_warm_window_check(&window, now, inputs.healthy) == KFSW_WARM_KICK) {
			int result = 0;
#if CONFIG_KFSW_WATCHDOG
			result = kfsw_platform_watchdog_feed();
#endif
			if (result == 0) {
				(void)kfsw_warm_window_fed(&window, (uint64_t)k_uptime_get());
				kicks++;
			}
		}
		k_mutex_unlock(&window_lock);
		k_msleep(20);
	}
	return 0;
}
