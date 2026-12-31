#include <string.h>
#include <zephyr/ztest.h>

#include <kfsw/comms/can.h>
#include <kfsw/comms/csp.h>
#include <kfsw/services/authority.h>
#include <kfsw/services/boot.h>
#include <kfsw/services/command.h>
#include <kfsw/services/log.h>
#include "parameters/tables.h"
#include "startup.h"

enum step { REVISION, AUTHORIZE, INIT, ROUTES, PARAM, ROUTER, COMMAND, COMPLETE };

static enum step next;
static enum step fail_at;

static int attempt(enum step step)
{
	zassert_equal(step, next, "startup step %d, expected %d", step, next);
	next++;
	return step == fail_at ? -EIO : 0;
}

const char *kfsw_boot_get_image_version(void)
{
	return "test";
}

void kfsw_csp_set_revision(const char *revision)
{
	zassert_equal(strcmp(revision, "test"), 0);
	(void)attempt(REVISION);
}

bool kfsw_authority_clock_write(uint16_t node, const char *interface, bool authenticated)
{
	ARG_UNUSED(node);
	ARG_UNUSED(interface);
	ARG_UNUSED(authenticated);
	return false;
}

int kfsw_csp_set_clock_authorizer(kfsw_csp_clock_authorizer_t authorizer)
{
	zassert_equal(authorizer, kfsw_authority_clock_write);
	return attempt(AUTHORIZE);
}

int kfsw_csp_init(void)
{
	return attempt(INIT);
}

static uint8_t failed_links;

int kfsw_csp_get_info(struct kfsw_csp_info *info)
{
	/* Read after the stored routes, which can leave out other entries. */
	zassert_true(next > ROUTES);
	*info = (struct kfsw_csp_info){.failed_links = failed_links, .skipped_routes = 2U};
	return 0;
}

int kfsw_csp_parameters_apply_routes(void)
{
	return attempt(ROUTES);
}

int kfsw_param_server_start(void)
{
	return attempt(PARAM);
}

int kfsw_csp_start(void)
{
	return attempt(ROUTER);
}

#if CONFIG_KFSW_CSP_CAN
static struct kfsw_can_info can = {.ready = true, .started = true};
static uint8_t can_severity;

int kfsw_can_get_info(struct kfsw_can_info *info)
{
	/* A rollback may still be in progress until router startup returns. */
	zassert_equal(next, COMMAND);
	*info = can;
	return 0;
}
#endif

int kfsw_command_server_start(void)
{
	return attempt(COMMAND);
}

void kfsw_log_write(uint8_t module, uint8_t severity, const char *format, ...)
{
	ARG_UNUSED(module);
#if CONFIG_KFSW_CSP_CAN
	if (strncmp(format, "CAN ", 4U) == 0) {
		can_severity = severity;
	}
#else
	ARG_UNUSED(severity);
	ARG_UNUSED(format);
#endif
}

static uint32_t start_network(enum step fault, enum step expected_next, bool running)
{
	struct startup startup = {0};

	next = REVISION;
	fail_at = fault;
	kfsw_app_start_csp(&startup);
	kfsw_app_start_remote(&startup);
	zassert_equal(next, expected_next);
	zassert_equal(startup.csp_started, running);
	return startup.failures;
}

static void check_start(enum step fault, enum step expected_next, bool running)
{
	zassert_equal(start_network(fault, expected_next, running), fault == COMPLETE ? 0U : 1U);
}

#if CONFIG_KFSW_CSP_CAN
ZTEST(startup_network, test_can_rollback_degrades_startup_but_preserves_remote_services)
{
	can.started = false;
	can_severity = 0U;
	zassert_equal(start_network(COMPLETE, COMPLETE, true), 0U);
	zassert_equal(can_severity, 2U);

	can.restart_required = true;
	zassert_equal(start_network(COMPLETE, COMPLETE, true), 1U);
	zassert_equal(can_severity, 3U);
	can = (struct kfsw_can_info){.ready = true, .started = true};
}
#endif

ZTEST(startup_network, test_router_before_command_server)
{
	check_start(COMPLETE, COMPLETE, true);
}

ZTEST(startup_network, test_failed_link_degrades_startup_but_keeps_the_node_reachable)
{
	failed_links = 1U;
	zassert_equal(start_network(COMPLETE, COMPLETE, true), 1U);
	failed_links = 0U;
}

ZTEST(startup_network, test_block_remote_without_router)
{
	check_start(AUTHORIZE, INIT, false);
	check_start(INIT, ROUTES, false);
	check_start(ROUTER, COMMAND, false);
}

ZTEST(startup_network, test_degraded_services_leave_router_available)
{
	check_start(ROUTES, COMPLETE, true);
	check_start(PARAM, COMPLETE, true);
	check_start(COMMAND, COMPLETE, true);
}

ZTEST_SUITE(startup_network, NULL, NULL, NULL, NULL, NULL);
