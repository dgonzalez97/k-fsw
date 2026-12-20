#include <string.h>
#include <zephyr/ztest.h>
#include <csp/csp.h>
#include <csp/csp_cmp.h>
#include <csp/csp_hooks.h>
#include <kfsw/comms/csp.h>

#define LOCAL_NODE CONFIG_KFSW_CSP_ADDRESS
#define TIMEOUT_MS 200U

static void *setup(void)
{
	zassert_ok(kfsw_csp_init());
	zassert_ok(kfsw_csp_start());
	return NULL;
}

/* Address 0 is not readable or writable memory: a plain memcpy there would
 * fault, so reaching this test's end proves the hook was never called.
 */
ZTEST(comms_cmp_memory, test_peek_and_poke_are_refused_and_ident_answers)
{
	static uint8_t target[8] = {1, 2, 3, 4, 5, 6, 7, 8};
	static const uint8_t source[8] = {0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5};
	uint8_t original[sizeof(target)];
	uint8_t scratch[sizeof(target)];
	union {
		struct csp_cmp_peek_msg peek;
		struct csp_cmp_poke_msg poke;
		uint8_t raw[MAX(CMP_PEEK_SIZE(sizeof(target)), CMP_POKE_SIZE(sizeof(target)))];
	} message;
	struct kfsw_csp_identity identity;

	memcpy(original, target, sizeof(target));
	memcpy(scratch, source, sizeof(source));

	/* The hook itself, in both directions, on memory that really exists. */
	zassert_not_equal(csp_cmp_memcpy(target, (void *)source, sizeof(target)), CSP_ERR_NONE);
	zassert_mem_equal(target, original, sizeof(target));
	zassert_not_equal(csp_cmp_memcpy(scratch, target, sizeof(target)), CSP_ERR_NONE);
	zassert_mem_equal(scratch, source, sizeof(scratch));
	zassert_mem_equal(target, original, sizeof(target));

	/* Over the management port, to this node through the loopback. */
	memset(&message, 0, sizeof(message));
	message.peek.addr = 0U;
	message.peek.len = sizeof(target);
	zassert_not_equal(csp_cmp_peek(LOCAL_NODE, TIMEOUT_MS, &message), CSP_ERR_NONE);

	memset(&message, 0, sizeof(message));
	message.poke.addr = 0U;
	message.poke.len = sizeof(target);
	memcpy(message.poke.data, source, sizeof(source));
	zassert_not_equal(csp_cmp_poke(LOCAL_NODE, TIMEOUT_MS, &message), CSP_ERR_NONE);
	zassert_mem_equal(target, original, sizeof(target));

	zassert_ok(kfsw_csp_identify(LOCAL_NODE, TIMEOUT_MS, &identity));
	zassert_str_equal(identity.hostname, "kfsw-test");
}

ZTEST_SUITE(comms_cmp_memory, NULL, setup, NULL, NULL, NULL);
