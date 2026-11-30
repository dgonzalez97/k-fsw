#include <errno.h>
#include <string.h>
#include <zephyr/ztest.h>
#include <kfsw/services/warm.h>

static struct kfsw_warm cores[2];
static struct kfsw_warm_inputs inputs[2];
static uint64_t now;
static enum kfsw_warm_core selected;

static void init(void)
{
	now = 0U;
	selected = KFSW_WARM_A;
	for (int id = 0; id < 2; id++) {
		zassert_ok(kfsw_warm_init(&cores[id], id, 100U + id, now, 1000U, 600U));
		inputs[id] = (struct kfsw_warm_inputs){
			.healthy = true, .released = true, .recovered = true};
	}
}

static void tick(bool deliver_a, bool deliver_b, bool switch_selection)
{
	struct kfsw_warm_message messages[2];
	now += 10U;
	for (int id = 0; id < 2; id++) {
		inputs[id].selected = selected;
		inputs[id].progress++;
		kfsw_warm_step(&cores[id], now, &inputs[id]);
		kfsw_warm_message(&cores[id], &messages[id]);
	}
	if (deliver_a) {
		zassert_ok(kfsw_warm_receive(&cores[1], &messages[0], now));
	}
	if (deliver_b) {
		zassert_ok(kfsw_warm_receive(&cores[0], &messages[1], now));
	}
	if (switch_selection && cores[1].select_requested) {
		selected = cores[1].local.target;
	}
	zassert_false(cores[0].local.role == KFSW_WARM_ACTIVE &&
		      cores[1].local.role == KFSW_WARM_ACTIVE);
}

static void boot_pair(void)
{
	init();
	for (int i = 0; i < 10; i++) {
		tick(true, true, true);
	}
	zassert_equal(cores[0].local.role, KFSW_WARM_ACTIVE);
	zassert_equal(cores[1].local.role, KFSW_WARM_STANDBY);
}

ZTEST(warm, test_boot_order_and_default_a_authority)
{
	for (int first = 0; first < 2; first++) {
		init();
		for (int i = 0; i < 20; i++) {
			tick(first == 0, first == 1, true);
		}
		zassert_not_equal(cores[0].local.role, KFSW_WARM_ACTIVE);
		zassert_not_equal(cores[1].local.role, KFSW_WARM_ACTIVE);
		for (int i = 0; i < 10; i++) {
			tick(true, true, true);
		}
		zassert_equal(cores[0].local.role, KFSW_WARM_ACTIVE);
		zassert_equal(cores[1].local.role, KFSW_WARM_STANDBY);
	}
	init();
	selected = KFSW_WARM_B;
	for (int i = 0; i < 10; i++) {
		tick(true, true, true);
	}
	zassert_not_equal(cores[0].local.role, KFSW_WARM_ACTIVE);
	zassert_not_equal(cores[1].local.role, KFSW_WARM_ACTIVE);
}

ZTEST(warm, test_cooperative_handoff_both_directions)
{
	boot_pair();
	zassert_equal(kfsw_warm_request(&cores[0]), -EPERM);
	for (int transfer = 1; transfer <= 4; transfer++) {
		zassert_ok(kfsw_warm_request(&cores[1]));
		zassert_equal(kfsw_warm_request(&cores[1]), -EACCES);
		for (int i = 0; i < 20; i++) {
			tick(true, true, true);
		}
		zassert_equal(selected, transfer % 2);
		zassert_equal(cores[selected].local.role, KFSW_WARM_ACTIVE);
		zassert_equal(cores[1 - selected].local.role, KFSW_WARM_STANDBY);
		zassert_equal(cores[0].local.generation, transfer);
		zassert_equal(cores[1].local.generation, transfer);
	}
}

ZTEST(warm, test_loss_duplicates_and_reordering_do_not_grant)
{
	struct kfsw_warm_message old;
	struct kfsw_warm_message fresh;
	boot_pair();
	kfsw_warm_message(&cores[0], &old);
	zassert_ok(kfsw_warm_receive(&cores[1], &old, now));
	zassert_equal(kfsw_warm_receive(&cores[1], &old, now), -ESTALE);
	kfsw_warm_message(&cores[0], &fresh);
	zassert_ok(kfsw_warm_receive(&cores[1], &fresh, now));
	zassert_equal(kfsw_warm_receive(&cores[1], &old, now), -ESTALE);
	for (int i = 0; i < 101; i++) {
		tick(false, false, false);
	}
	zassert_equal(cores[1].local.role, KFSW_WARM_SAFE);
	zassert_equal(cores[1].reason, KFSW_WARM_TIMEOUT);
	zassert_equal(cores[0].local.role, KFSW_WARM_SAFE);
	zassert_false(cores[1].select_requested);
	for (int i = 0; i < 10; i++) {
		tick(true, true, true);
	}
	zassert_equal(cores[1].local.role, KFSW_WARM_SAFE);
}

ZTEST(warm, test_session_change_invalidates_grants)
{
	struct kfsw_warm_message message;
	boot_pair();
	zassert_ok(kfsw_warm_request(&cores[1]));
	kfsw_warm_message(&cores[0], &message);
	message.session++;
	message.peer_session = 0U;
	zassert_equal(kfsw_warm_receive(&cores[1], &message, now), -ECONNRESET);
	zassert_equal(cores[1].local.role, KFSW_WARM_SAFE);
	zassert_equal(cores[1].reason, KFSW_WARM_SESSION_CHANGED);
	zassert_false(cores[1].select_requested);
}

ZTEST(warm, test_frozen_progress_and_wrong_session_echo)
{
	struct kfsw_warm_message message;
	boot_pair();
	kfsw_warm_message(&cores[0], &message);
	message.peer_session++;
	zassert_equal(kfsw_warm_receive(&cores[1], &message, now), -ESTALE);
	message.peer_session--;
	for (int i = 0; i < 101; i++) {
		now += 10U;
		message.sequence++;
		zassert_ok(kfsw_warm_receive(&cores[1], &message, now));
		kfsw_warm_step(&cores[1], now, &inputs[1]);
	}
	zassert_equal(cores[1].reason, KFSW_WARM_TIMEOUT);
}

ZTEST(warm, test_every_interrupted_handoff_stays_safe)
{
	for (int direction = 0; direction < 2; direction++) {
		for (int cut = 0; cut < 12; cut++) {
			boot_pair();
			if (direction != 0) {
				zassert_ok(kfsw_warm_request(&cores[1]));
				for (int i = 0; i < 20; i++) {
					tick(true, true, true);
				}
			}
			zassert_ok(kfsw_warm_request(&cores[1]));
			for (int i = 0; i < cut; i++) {
				tick(true, true, true);
			}
			for (int i = 0; i < 101; i++) {
				tick(false, false, false);
			}
			zassert_equal(cores[0].local.role, KFSW_WARM_SAFE, "cut %d", cut);
			zassert_equal(cores[1].local.role, KFSW_WARM_SAFE, "cut %d", cut);
			for (int i = 0; i < 10; i++) {
				tick(true, true, true);
			}
			zassert_equal(cores[0].local.role, KFSW_WARM_SAFE);
			zassert_equal(cores[1].local.role, KFSW_WARM_SAFE);
		}
	}
}

ZTEST(warm, test_release_recovery_and_selection_deadlines)
{
	boot_pair();
	inputs[0].released = false;
	zassert_ok(kfsw_warm_request(&cores[1]));
	for (int i = 0; i < 65; i++) {
		tick(true, true, true);
		zassert_equal(selected, KFSW_WARM_A);
	}
	zassert_equal(cores[1].local.role, KFSW_WARM_SAFE);
	zassert_equal(cores[1].reason, KFSW_WARM_HANDOFF_TIMEOUT);
	boot_pair();
	zassert_ok(kfsw_warm_request(&cores[1]));
	for (int i = 0; i < 65; i++) {
		tick(true, true, false);
		zassert_equal(selected, KFSW_WARM_A);
	}
	zassert_equal(cores[1].local.role, KFSW_WARM_SAFE);
	boot_pair();
	inputs[1].recovered = false;
	zassert_ok(kfsw_warm_request(&cores[1]));
	for (int i = 0; i < 65; i++) {
		tick(true, true, true);
		zassert_not_equal(cores[1].local.role, KFSW_WARM_ACTIVE);
	}
	zassert_equal(cores[1].local.role, KFSW_WARM_SAFE);
}

ZTEST(warm, test_ownership_loss_local_failure_and_clock_reversal)
{
	boot_pair();
	selected = KFSW_WARM_B;
	tick(true, true, false);
	zassert_equal(cores[0].reason, KFSW_WARM_SELECTION_LOST);
	boot_pair();
	inputs[0].healthy = false;
	tick(true, true, false);
	zassert_equal(cores[0].reason, KFSW_WARM_LOCAL_UNHEALTHY);
	boot_pair();
	kfsw_warm_step(&cores[0], now - 1U, &inputs[0]);
	zassert_equal(cores[0].reason, KFSW_WARM_CLOCK_REVERSED);
}

ZTEST(warm, test_wire_format_and_rejections)
{
	struct kfsw_warm_message message;
	struct kfsw_warm_message decoded;
	uint8_t wire[KFSW_WARM_WIRE_SIZE];
	boot_pair();
	kfsw_warm_message(&cores[0], &message);
	kfsw_warm_encode(&message, wire);
	zassert_equal(wire[15], 100U);
	zassert_ok(kfsw_warm_decode(wire, sizeof(wire), &decoded));
	zassert_equal(decoded.session, message.session);
	zassert_equal(decoded.peer_session, message.peer_session);
	zassert_equal(decoded.sequence, message.sequence);
	for (int index = 0; index < 8; index++) {
		kfsw_warm_encode(&message, wire);
		wire[index] = 255U;
		zassert_equal(kfsw_warm_decode(wire, sizeof(wire), &decoded), -EINVAL);
	}
	kfsw_warm_encode(&message, wire);
	wire[39] = 1U;
	zassert_equal(kfsw_warm_decode(wire, sizeof(wire), &decoded), -EINVAL);
	zassert_equal(kfsw_warm_decode(wire, sizeof(wire) - 1, &decoded), -EINVAL);
}

ZTEST(warm, test_watchdog_boundaries_actual_edge_and_healthy_standby)
{
	struct kfsw_warm_window window;
	zassert_equal(kfsw_warm_window_init(&window, 0, 900, 1000, 800), -EINVAL);
	zassert_equal(kfsw_warm_window_init(&window, 0, 900, 1000, 1000), -EINVAL);
	const uint32_t minimum = 6387U;
	const uint32_t maximum = 10556U;
	const uint32_t period = 8500U;
	uint64_t edge = 100U;
	zassert_ok(kfsw_warm_window_init(&window, edge, minimum, maximum, period));
	zassert_equal(kfsw_warm_window_fed(&window, edge + minimum - 1U), -EAGAIN);
	edge += minimum;
	zassert_ok(kfsw_warm_window_fed(&window, edge));
	zassert_equal(kfsw_warm_window_check(&window, edge + period - 1U, true), KFSW_WARM_WAIT);
	zassert_equal(kfsw_warm_window_check(&window, edge + period, false), KFSW_WARM_UNHEALTHY);
	zassert_equal(kfsw_warm_window_check(&window, edge + period, true), KFSW_WARM_KICK);
	edge += period + 10U;
	zassert_ok(kfsw_warm_window_fed(&window, edge));
	zassert_equal(kfsw_warm_window_check(&window, edge + period - 1U, true), KFSW_WARM_WAIT);
	zassert_equal(kfsw_warm_window_check(&window, edge + period, true), KFSW_WARM_KICK);
	edge += maximum;
	zassert_ok(kfsw_warm_window_fed(&window, edge));
	zassert_equal(kfsw_warm_window_check(&window, edge + maximum + 1U, true),
		      KFSW_WARM_EXPIRED);
	zassert_equal(kfsw_warm_window_fed(&window, edge + maximum + 1U), -ETIME);
	zassert_equal(kfsw_warm_window_check(&window, edge, true), KFSW_WARM_EXPIRED);
	boot_pair();
	for (int i = 0; i < 101; i++) {
		tick(false, false, false);
	}
	zassert_equal(cores[1].local.role, KFSW_WARM_SAFE);
	zassert_ok(kfsw_warm_window_init(&window, 0, 0, 8000, 2666));
	zassert_equal(kfsw_warm_window_check(&window, 2666, inputs[1].healthy), KFSW_WARM_KICK);
	zassert_ok(kfsw_warm_window_fed(&window, 2666));
}

ZTEST(warm, test_release_cannot_be_withdrawn_after_grant)
{
	boot_pair();
	zassert_ok(kfsw_warm_request(&cores[1]));
	for (int i = 0; i < 10 && cores[1].local.phase != KFSW_WARM_RELEASE; i++) {
		tick(true, true, false);
	}
	zassert_equal(cores[1].local.phase, KFSW_WARM_RELEASE);
	inputs[0].released = false;
	tick(true, true, false);
	zassert_equal(cores[0].local.role, KFSW_WARM_SAFE);
	tick(true, true, false);
	zassert_equal(cores[1].local.role, KFSW_WARM_SAFE);
	zassert_false(cores[1].select_requested);
}

ZTEST(warm, test_early_wakes_at_each_watchdog_cycle)
{
	struct kfsw_warm_window window;
	zassert_ok(kfsw_warm_window_init(&window, 0, 6387, 10556, 8500));
	for (uint64_t time = 0; time <= 25500; time += 250) {
		enum kfsw_warm_kick kick = kfsw_warm_window_check(&window, time, true);
		if (time == 8500 || time == 17000 || time == 25500) {
			zassert_equal(kick, KFSW_WARM_KICK);
			zassert_ok(kfsw_warm_window_fed(&window, time));
		} else {
			zassert_equal(kick, KFSW_WARM_WAIT);
		}
	}
}

ZTEST(warm, test_reboot_invalidates_every_handoff_stage)
{
	for (int direction = 0; direction < 2; direction++) {
		for (int cut = 0; cut < 12; cut++) {
			for (int rebooted = 0; rebooted < 2; rebooted++) {
				struct kfsw_warm_message message;
				boot_pair();
				if (direction != 0) {
					zassert_ok(kfsw_warm_request(&cores[1]));
					for (int i = 0; i < 20; i++) {
						tick(true, true, true);
					}
				}
				zassert_ok(kfsw_warm_request(&cores[1]));
				for (int i = 0; i < cut; i++) {
					tick(true, true, true);
				}
				message = (struct kfsw_warm_message){.core = rebooted,
								     .session = 10000U + rebooted,
								     .healthy = true};
				zassert_equal(
					kfsw_warm_receive(&cores[1 - rebooted], &message, now),
					-ECONNRESET);
				zassert_equal(cores[1 - rebooted].reason,
					      KFSW_WARM_SESSION_CHANGED);
				zassert_equal(cores[1 - rebooted].local.role, KFSW_WARM_SAFE);
				zassert_false(cores[1 - rebooted].select_requested);
			}
		}
	}
}

ZTEST(warm, test_one_way_partition_during_handoff)
{
	for (int dropped = 0; dropped < 2; dropped++) {
		for (int cut = 0; cut < 12; cut++) {
			boot_pair();
			zassert_ok(kfsw_warm_request(&cores[1]));
			for (int i = 0; i < cut; i++) {
				tick(true, true, true);
			}
			for (int i = 0; i < 110; i++) {
				tick(dropped != 0, dropped != 1, true);
			}
			zassert_equal(cores[0].local.role, KFSW_WARM_SAFE);
			zassert_equal(cores[1].local.role, KFSW_WARM_SAFE);
		}
	}
}

ZTEST_SUITE(warm, NULL, NULL, NULL, NULL, NULL);
