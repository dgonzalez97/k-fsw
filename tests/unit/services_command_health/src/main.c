#include <errno.h>
#include <string.h>

#include <zephyr/kernel.h>
#include <zephyr/ztest.h>

#include <csp/csp.h>

#include <kfsw/comms/csp.h>
#include <kfsw/services/command.h>
#include <kfsw/services/health.h>

#include "command_internal.h"

/* The command server runs on its own thread over a fake connection. Time is
 * simulated, so the long waits cost nothing.
 */

#define TABLE_IS_FULL (CONFIG_KFSW_HEALTH_MAX_COMPONENTS == 1)
#define DEADLINE_MS CONFIG_KFSW_COMMAND_HEALTH_DEADLINE_MS

static csp_packet_t request;
static csp_packet_t reply;
static int connection;
static uint32_t read_ms;
static uint32_t handler_ms;
static uint32_t send_ms;
static K_SEM_DEFINE(incoming, 0, 1);
static K_SEM_DEFINE(replied, 0, 1);
static K_SEM_DEFINE(stuck, 0, 1);

static uint32_t feeds;

int __wrap_kfsw_platform_watchdog_release(void)
{
	return 0;
}

int __wrap_kfsw_platform_watchdog_feed(void)
{
	feeds++;
	return 0;
}

int __wrap_kfsw_csp_get_info(struct kfsw_csp_info *info)
{
	*info = (struct kfsw_csp_info){.address = 1U, .initialized = true, .router_running = true};
	return 0;
}

const char *__wrap_kfsw_csp_packet_ingress(const csp_packet_t *packet)
{
	ARG_UNUSED(packet);
	return NULL;
}

int __wrap_csp_listen(csp_socket_t *socket, size_t backlog)
{
	ARG_UNUSED(socket);
	ARG_UNUSED(backlog);
	return CSP_ERR_NONE;
}

int __wrap_csp_bind(csp_socket_t *socket, uint8_t port)
{
	ARG_UNUSED(socket);
	ARG_UNUSED(port);
	return CSP_ERR_NONE;
}

csp_conn_t *__wrap_csp_accept(csp_socket_t *socket, uint32_t timeout)
{
	ARG_UNUSED(socket);
	return k_sem_take(&incoming, K_MSEC(timeout)) == 0 ? (csp_conn_t *)&connection : NULL;
}

int __wrap_csp_conn_src(const csp_conn_t *conn)
{
	ARG_UNUSED(conn);
	return 7;
}

csp_packet_t *__wrap_csp_read(csp_conn_t *conn, uint32_t timeout)
{
	ARG_UNUSED(conn);
	ARG_UNUSED(timeout);
	k_sleep(K_MSEC(read_ms));
	return &request;
}

csp_packet_t *__wrap_csp_buffer_get(size_t size)
{
	ARG_UNUSED(size);
	return &reply;
}

void __wrap_csp_buffer_free(void *packet)
{
	ARG_UNUSED(packet);
}

void __wrap_csp_send(csp_conn_t *conn, csp_packet_t *packet)
{
	ARG_UNUSED(conn);
	ARG_UNUSED(packet);
	k_sleep(K_MSEC(send_ms));
}

int __wrap_csp_close(csp_conn_t *conn)
{
	ARG_UNUSED(conn);
	k_sem_give(&replied);
	return CSP_ERR_NONE;
}

static int slow(const struct kfsw_command_arg *args, size_t count,
		const struct kfsw_command_source *source, struct kfsw_command_result *result)
{
	ARG_UNUSED(args);
	ARG_UNUSED(count);
	ARG_UNUSED(source);
	k_sleep(K_MSEC(handler_ms));
	result->status = KFSW_COMMAND_OK;
	return 0;
}

static int never_returns(const struct kfsw_command_arg *args, size_t count,
			 const struct kfsw_command_source *source,
			 struct kfsw_command_result *result)
{
	ARG_UNUSED(args);
	ARG_UNUSED(count);
	ARG_UNUSED(source);
	/* The test gives it back afterwards. */
	(void)k_sem_take(&stuck, K_FOREVER);
	result->status = KFSW_COMMAND_OK;
	return 0;
}

static void *setup(void)
{
	static const struct kfsw_command_definition commands[] = {
		{.id = 1U, .name = "slow", .handler = slow},
		{.id = 2U, .name = "stuck", .handler = never_returns},
	};
	static const struct kfsw_command_definition_set set = {
		.commands = commands,
		.count = ARRAY_SIZE(commands),
	};
	const struct kfsw_command_definition_set *const sets[] = {&set};
	uint8_t handle;

	zassert_ok(kfsw_command_init(sets, ARRAY_SIZE(sets)));
	if (TABLE_IS_FULL) {
		zassert_ok(kfsw_health_register("other", UINT32_MAX, &handle));
	}
	zassert_ok(kfsw_command_server_start(), "no free slot must not stop the server");
	zassert_ok(kfsw_health_start());
	return NULL;
}

static void before(void *fixture)
{
	ARG_UNUSED(fixture);
	read_ms = 0U;
	handler_ms = 0U;
	send_ms = 0U;
	k_sem_reset(&replied);
}

static void send(uint16_t id)
{
	const struct kfsw_command_message message = {
		.opcode = KFSW_COMMAND_OP_REQUEST,
		.command_id = id,
	};
	size_t size;

	zassert_ok(
		kfsw_command_protocol_encode(request.data, sizeof(request.data), &message, &size));
	request.length = (uint16_t)size;
	memset(reply.data, 0xff, KFSW_COMMAND_HEADER_SIZE);
	k_sem_give(&incoming);
}

/* The supervisor checks every second and feeds the watchdog while all is well. */
static bool faulted(void)
{
	struct kfsw_health_status status;

	zassert_ok(kfsw_health_get_status(&status));
	return status.state == KFSW_HEALTH_FAULTED;
}

static bool server_is_watched(void)
{
	struct kfsw_health_component component;

	for (uint8_t index = 0U; index < KFSW_HEALTH_MAX_COMPONENTS; index++) {
		if (kfsw_health_get_component(index, &component) == 0 &&
		    strcmp(component.name, "command") == 0) {
			return true;
		}
	}
	return false;
}

ZTEST(services_command_health, test_the_server_takes_a_slot_only_when_one_is_free)
{
	zassert_equal(server_is_watched(), !TABLE_IS_FULL);
}

ZTEST(services_command_health, test_an_idle_server_stays_healthy)
{
	for (unsigned int second = 0U; second < 600U; second++) {
		zassert_false(faulted(), "after %u s", second);
		k_sleep(K_SECONDS(1));
	}
}

/* The longest waits the code allows, one after the other. */
ZTEST(services_command_health, test_the_slowest_legal_request_stays_healthy)
{
	read_ms = KFSW_COMMAND_TIMEOUT_MAX_MS;
	handler_ms = 100000U;
	send_ms = 60000U;
	send(1U);
	for (unsigned int second = 0U; second < 281U; second++) {
		zassert_false(faulted(), "overdue after %u s", second);
		k_sleep(K_SECONDS(1));
	}
	zassert_ok(k_sem_take(&replied, K_SECONDS(1)));
	zassert_equal(reply.data[2], KFSW_COMMAND_OK);
}

ZTEST(services_command_health, test_busy_traffic_stays_healthy)
{
	handler_ms = 900U;
	for (unsigned int index = 0U; index < 400U; index++) {
		send(1U);
		zassert_ok(k_sem_take(&replied, K_SECONDS(2)));
		zassert_equal(reply.data[2], KFSW_COMMAND_OK);
		zassert_false(faulted());
	}
}

ZTEST(services_command_health, test_a_stuck_handler_is_a_fault_after_the_deadline)
{
	bool early;
	bool late;
	uint32_t fed;

	send(2U);
	k_sleep(K_MSEC(DEADLINE_MS - 1000U));
	early = faulted();
	k_sleep(K_MSEC(3000U));
	late = faulted();
	fed = feeds;
	k_sleep(K_SECONDS(30));
	fed = feeds - fed;
	k_sem_give(&stuck);
	zassert_ok(k_sem_take(&replied, K_SECONDS(1)));
	k_sleep(K_SECONDS(2));

	zassert_false(early, "a fault before the deadline");
	zassert_equal(late, !TABLE_IS_FULL, "a stuck handler was not a fault");
	zassert_equal(fed == 0U, !TABLE_IS_FULL, "the watchdog was fed %u times", fed);
}

ZTEST_SUITE(services_command_health, NULL, setup, before, NULL, NULL);
