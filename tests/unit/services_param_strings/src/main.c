#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/sys/util.h>
#include <zephyr/ztest.h>

#include <kfsw/services/parameter.h>

/* String parameters need their own configuration, since the service initializes once. */

static char string_storage[8];
static char refuse_storage[8];
static int refusals;

/* Accepts only the empty default. */
static int refuse_anything_written(const char *text)
{
	if (text[0] == '\0') {
		return 0;
	}
	refusals++;
	return -EINVAL;
}

static uint8_t array_storage[4];
static const uint8_t array_default[4] = {1U, 2U, 3U, 4U};
static int array_refusals;

static int refuse_large_elements(const uint8_t *data, size_t size)
{
	for (size_t index = 0U; index < size; index++) {
		if (data[index] > 10U) {
			array_refusals++;
			return -ERANGE;
		}
	}
	return 0;
}

static const struct kfsw_param_definition string_definitions[] = {
	{
		.offset = 0x10U,
		.type = KFSW_PARAM_DATA,
		.capacity = ARRAY_SIZE(array_storage),
		.flags = KFSW_PARAM_FLAG_CONFIGURATION,
		.name = "levels",
		.value = array_storage,
		.default_data = array_default,
		.validate_data = refuse_large_elements,
	},
	{
		.offset = 0x00U,
		.type = KFSW_PARAM_STRING,
		.capacity = sizeof(string_storage),
		.flags = KFSW_PARAM_FLAG_CONFIGURATION,
		.name = "text",
		.value = string_storage,
		.default_text = "abc",
	},
	{
		.offset = 0x08U,
		.type = KFSW_PARAM_STRING,
		.capacity = sizeof(refuse_storage),
		.flags = KFSW_PARAM_FLAG_CONFIGURATION,
		.name = "guarded",
		.value = refuse_storage,
		.default_text = "",
		.validate_text = refuse_anything_written,
	},
};

static const struct kfsw_param_definition_set string_set = {
	.table = KFSW_PARAM_TABLE_CORE_FIRST,
	.name = "strings",
	.definitions = string_definitions,
	.count = ARRAY_SIZE(string_definitions),
};

static void *strings_setup(void)
{
	const struct kfsw_param_definition_set *const sets[] = {&string_set};

	/* The service initializes once, so the cases share this table. */
	zassert_ok(kfsw_param_init(sets, ARRAY_SIZE(sets)));
	return NULL;
}

ZTEST(services_param_strings, test_a_string_round_trips_and_is_bounded)
{
	struct kfsw_param_value value = {0};

	zassert_ok(kfsw_param_get("text", &value));
	zassert_equal(value.type, KFSW_PARAM_STRING);
	zassert_str_equal(value.text, "abc");
	zassert_equal(value.size, 4U, "size carries the terminator");

	/* Seven characters and a terminator fill the eight bytes. */
	(void)strcpy(value.text, "1234567");
	value.size = 8U;
	zassert_ok(kfsw_param_set("text", &value));
	zassert_ok(kfsw_param_get("text", &value));
	zassert_str_equal(value.text, "1234567");

	/* One more is refused, not truncated. */
	(void)strcpy(value.text, "12345678");
	value.size = 9U;
	zassert_equal(kfsw_param_set("text", &value), -EMSGSIZE);
	zassert_ok(kfsw_param_get("text", &value));
	zassert_str_equal(value.text, "1234567", "a refused write must change nothing");

	/* An empty string is a value, not an absence. */
	value.text[0] = '\0';
	value.size = 1U;
	zassert_ok(kfsw_param_set("text", &value));
	zassert_ok(kfsw_param_get("text", &value));
	zassert_equal(strlen(value.text), 0U);

	/* A size of zero cannot describe even an empty string. */
	value.size = 0U;
	zassert_equal(kfsw_param_set("text", &value), -EMSGSIZE);
}

ZTEST(services_param_strings, test_an_owner_can_refuse_a_string)
{
	struct kfsw_param_value value = {0};
	const int before = refusals;

	zassert_ok(kfsw_param_get("guarded", &value));
	(void)strcpy(value.text, "no");
	value.size = 3U;

	zassert_equal(kfsw_param_set("guarded", &value), -EINVAL);
	zassert_equal(refusals, before + 1, "the validator must decide");
	zassert_ok(kfsw_param_get("guarded", &value));
	zassert_equal(strlen(value.text), 0U);
}

ZTEST(services_param_strings, test_a_string_of_the_wrong_type_is_refused)
{
	struct kfsw_param_value value = {0};

	zassert_ok(kfsw_param_get("text", &value));
	value.type = KFSW_PARAM_U32;
	zassert_equal(kfsw_param_set("text", &value), -EMSGSIZE);
}

ZTEST(services_param_strings, test_string_length_is_checked_before_the_owner)
{
	struct kfsw_param_value value = {.type = KFSW_PARAM_STRING, .size = 2U, .text = "no"};
	const int before = refusals;

	zassert_equal(kfsw_param_set("guarded", &value), -EMSGSIZE);
	value.size = 4U;
	zassert_equal(kfsw_param_set("guarded", &value), -EMSGSIZE);
	zassert_equal(refusals, before);
	zassert_str_equal(refuse_storage, "");
}

ZTEST(services_param_strings, test_unsigned_text_rejects_a_minus_after_whitespace)
{
	struct kfsw_param_value value = {.type = KFSW_PARAM_U64};

	zassert_ok(kfsw_param_parse_text(" +42", &value));
	zassert_equal(kfsw_param_parse_text(" \t-1", &value), -ERANGE);
	zassert_equal(kfsw_param_parse_text("-0", &value), -ERANGE);
	zassert_equal(value.scalar.u64, 42U);

	value.type = KFSW_PARAM_X8;
	zassert_equal(kfsw_param_parse_text(" -0xffffffffffffffff", &value), -ERANGE);
	value.type = KFSW_PARAM_I8;
	zassert_ok(kfsw_param_parse_text(" -1", &value));
	zassert_equal(value.scalar.i8, -1);
}

ZTEST(services_param_strings, test_integer_range_errors_leave_the_scalar_unchanged)
{
	struct kfsw_param_value value = {.type = KFSW_PARAM_U64};

	zassert_ok(kfsw_param_parse_text("18446744073709551615", &value));
	zassert_equal(value.scalar.u64, UINT64_MAX);
	zassert_equal(kfsw_param_parse_text("18446744073709551616", &value), -ERANGE);
	zassert_equal(kfsw_param_parse_text("18446744073709551616x", &value), -EINVAL);
	zassert_equal(value.scalar.u64, UINT64_MAX);

	value.type = KFSW_PARAM_I64;
	zassert_ok(kfsw_param_parse_text("-9223372036854775808", &value));
	zassert_equal(value.scalar.i64, INT64_MIN);
	zassert_equal(kfsw_param_parse_text("-9223372036854775809", &value), -ERANGE);
	zassert_equal(kfsw_param_parse_text("9223372036854775808", &value), -ERANGE);
	zassert_equal(value.scalar.i64, INT64_MIN);
}

#if CONFIG_KFSW_PARAM_FLOAT
ZTEST(services_param_strings, test_floating_range_errors_leave_the_scalar_unchanged)
{
	struct kfsw_param_value value = {.type = KFSW_PARAM_FLOAT};

	zassert_ok(kfsw_param_parse_text("1.5", &value));
	zassert_equal(kfsw_param_parse_text("1e500", &value), -ERANGE);
	zassert_equal(kfsw_param_parse_text("1e500x", &value), -EINVAL);
	zassert_equal(value.scalar.f32, 1.5f);

	value.type = KFSW_PARAM_DOUBLE;
	zassert_ok(kfsw_param_parse_text("-3.5", &value));
	zassert_equal(kfsw_param_parse_text("-1e500", &value), -ERANGE);
	zassert_equal(value.scalar.f64, -3.5);
}
#endif

/* ----------------------------------------------------------------- arrays */

ZTEST(services_param_strings, test_byte_text_rejects_negative_elements)
{
	struct kfsw_param_value value = {.type = KFSW_PARAM_DATA};

	zassert_ok(kfsw_param_parse_text("0, +0xff", &value));
	zassert_equal(value.size, 2U);
	zassert_equal(value.bytes[1], UINT8_MAX);
	zassert_equal(kfsw_param_parse_text("-0,1", &value), -EINVAL);
	zassert_equal(kfsw_param_parse_text("1, \t-0", &value), -EINVAL);
	/* Negating ULONG_MAX yields 1 on each native word size. */
	zassert_equal(kfsw_param_parse_text("1,-4294967295", &value), -EINVAL);
	zassert_equal(kfsw_param_parse_text("1,-18446744073709551615", &value), -EINVAL);
}

ZTEST(services_param_strings, test_array_text_must_fit_in_full)
{
	struct kfsw_param_value value = {.type = KFSW_PARAM_DATA};
	char list[2U * (KFSW_PARAM_STRING_MAX + 1U)];

	for (size_t i = 0U; i < sizeof(value.bytes); i++) {
		list[2U * i] = '1';
		list[2U * i + 1U] = ',';
	}
	list[sizeof(list) - 3U] = '\0';
	zassert_ok(kfsw_param_parse_text(list, &value));
	zassert_equal(value.size, sizeof(value.bytes));
	strcpy(&list[sizeof(list) - 3U], ",2");
	zassert_equal(kfsw_param_parse_text(list, &value), -EMSGSIZE);
	zassert_equal(kfsw_param_parse_text("1,2,", &value), -EINVAL);
	zassert_equal(kfsw_param_parse_text("1,,2", &value), -EINVAL);
}

ZTEST(services_param_strings, test_an_array_is_written_whole_or_not_at_all)
{
	struct kfsw_param_value value = {0};

	zassert_ok(kfsw_param_get("levels", &value));
	zassert_equal(value.type, KFSW_PARAM_DATA);
	zassert_equal(value.size, ARRAY_SIZE(array_storage), "a read returns every element");
	zassert_equal(value.bytes[0], 1U, "the compiled default reached the store");

	value.bytes[2] = 7U;
	zassert_ok(kfsw_param_set("levels", &value));
	zassert_ok(kfsw_param_get("levels", &value));
	zassert_equal(value.bytes[2], 7U);

	/* A short array write is refused. */
	value.size = ARRAY_SIZE(array_storage) - 1U;
	zassert_equal(kfsw_param_set("levels", &value), -EMSGSIZE);

	value.size = ARRAY_SIZE(array_storage) + 1U;
	zassert_equal(kfsw_param_set("levels", &value), -EMSGSIZE);

	value.size = ARRAY_SIZE(array_storage);
	zassert_ok(kfsw_param_get("levels", &value));
	zassert_equal(value.bytes[2], 7U, "a refused write must change nothing");
}

ZTEST(services_param_strings, test_an_owner_judges_the_array_as_a_whole)
{
	struct kfsw_param_value value = {0};
	const int before = array_refusals;

	/* The whole array is validated at once. */
	zassert_ok(kfsw_param_get("levels", &value));
	value.bytes[1] = 99U;
	zassert_equal(kfsw_param_set("levels", &value), -ERANGE);
	zassert_equal(array_refusals, before + 1);

	zassert_ok(kfsw_param_get("levels", &value));
	zassert_not_equal(value.bytes[1], 99U);
}

ZTEST_SUITE(services_param_strings, NULL, strings_setup, NULL, NULL, NULL);
