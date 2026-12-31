#include <errno.h>
#include <inttypes.h>
#include <string.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>

#include <zephyr/shell/shell.h>
#include <zephyr/shell/shell_string_conv.h>
#include <zephyr/sys/util.h>

#include <kfsw/services/parameter.h>
#if CONFIG_KFSW_PARAM_CSP
#include <kfsw/comms/csp.h>

#include "shell_pin.h"
#include "shell_remote.h"
#endif
#if CONFIG_KFSW_COMMAND
#include "shell_command.h"
#endif

/* Node 0 in this file is the local parameter table. */
#define THIS_NODE 0U

/* Column widths. Names longer than the name column are refused at registration. */
/* Wide enough for the longest table name in any composition. */
#define KFSW_PARAM_TABLE_COLUMN 10
/* Table names in the tables listing; module tables have longer names. */
#define TABLE_NAME_COLUMN 12
#define KFSW_PARAM_NAME_COLUMN ((int)KFSW_PARAM_NAME_MAX)
#define KFSW_PARAM_TYPE_COLUMN 6
#define KFSW_PARAM_MODE_COLUMN 4
/* Wide enough for a quoted string parameter at full capacity. */
#define KFSW_PARAM_VALUE_TEXT_SIZE (KFSW_PARAM_STRING_MAX + 3)
/* Largest table this shell will fetch whole. */
#define KFSW_PARAM_TABLE_NAMES_MAX 32U

/* Values are fetched a window at a time. */
#define KFSW_PARAM_REMOTE_WINDOW 8U

struct param_list_context {
	const struct shell *shell;
	/* When set, only this table is printed. */
	bool filter_table;
	uint8_t table;
	/* Tally for the table summary: how many parameters carry each table. */
	uint16_t counts[KFSW_PARAM_TABLE_MODULE_LAST + 1U];
	/* Names from a remote table walk. The values are fetched after the walk,
	 * because the walk holds the parameter lock.
	 */
	const char *names[KFSW_PARAM_TABLE_NAMES_MAX];
	uint8_t offsets[KFSW_PARAM_TABLE_NAMES_MAX];
	enum kfsw_param_type types[KFSW_PARAM_TABLE_NAMES_MAX];
	uint32_t param_flags[KFSW_PARAM_TABLE_NAMES_MAX];
	size_t name_count;
	/* The header is printed with the first row, so an empty listing prints nothing. */
	bool header_printed;
	/* False for a remote listing, where a local value by the same name would be wrong. */
	bool local;
};

static void format_param_value(char *text, size_t size, const struct kfsw_param_value *value);
static int parse_table_id(const struct shell *sh, const char *text, uint8_t *table);

static void print_list_header(const struct shell *sh)
{
	shell_print(sh, "%-*s  %-4s  %-*s  %-*s  %-*s  %s", KFSW_PARAM_TABLE_COLUMN, "table",
		    "addr", KFSW_PARAM_NAME_COLUMN, "name", KFSW_PARAM_TYPE_COLUMN, "type",
		    KFSW_PARAM_MODE_COLUMN, "mode", "value");
	shell_print(sh, "%.*s  %.*s  %.*s  %.*s  %.*s  %s", KFSW_PARAM_TABLE_COLUMN,
		    "--------------------------------", 4, "--------------------------------",
		    KFSW_PARAM_NAME_COLUMN, "--------------------------------",
		    KFSW_PARAM_TYPE_COLUMN, "--------------------------------",
		    KFSW_PARAM_MODE_COLUMN, "--------------------------------", "-----");
}

#if CONFIG_KFSW_PARAM_CSP
static bool collect_table_names(const struct kfsw_param_info *info, void *context)
{
	struct param_list_context *list_context = context;

	if (info->table != list_context->table) {
		return true;
	}
	if (list_context->name_count >= KFSW_PARAM_TABLE_NAMES_MAX) {
		return false;
	}
	list_context->names[list_context->name_count] = info->name;
	list_context->offsets[list_context->name_count] = info->offset;
	list_context->types[list_context->name_count] = info->type;
	list_context->param_flags[list_context->name_count] = info->flags;
	list_context->name_count++;
	return true;
}

static bool tally_table(const struct kfsw_param_info *info, void *context)
{
	struct param_list_context *list_context = context;

	if (info->table <= KFSW_PARAM_TABLE_MODULE_LAST) {
		list_context->counts[info->table]++;
	}
	return true;
}

#endif

/*
 * The listing an interface control document is generated from. It carries the
 * unit and the description, which the value listing leaves out, and it keeps
 * the description last so a reader with free-form text in it is still one row.
 */
static void print_describe_header(const struct shell *sh)
{
	shell_print(sh, "%-*s  %-4s  %-*s  %-*s  %-*s  %-6s  %s", KFSW_PARAM_TABLE_COLUMN, "table",
		    "addr", KFSW_PARAM_NAME_COLUMN, "name", KFSW_PARAM_TYPE_COLUMN, "type",
		    KFSW_PARAM_MODE_COLUMN, "mode", "unit", "description");
	shell_print(sh, "%.*s  %.*s  %.*s  %.*s  %.*s  %.6s  %s", KFSW_PARAM_TABLE_COLUMN,
		    "--------------------------------", 4, "--------------------------------",
		    KFSW_PARAM_NAME_COLUMN, "--------------------------------",
		    KFSW_PARAM_TYPE_COLUMN, "--------------------------------",
		    KFSW_PARAM_MODE_COLUMN, "--------------------------------",
		    "--------------------------------", "-----------");
}

static bool print_param_description(const struct kfsw_param_info *info, void *context)
{
	struct param_list_context *list_context = context;
	char table_text[KFSW_PARAM_TABLE_COLUMN + 1];

	if (list_context->filter_table && (info->table != list_context->table)) {
		return true;
	}
	if (!list_context->header_printed) {
		print_describe_header(list_context->shell);
		list_context->header_printed = true;
	}
	if (info->table_name != NULL) {
		(void)snprintf(table_text, sizeof(table_text), "%s", info->table_name);
	} else {
		(void)snprintf(table_text, sizeof(table_text), "%" PRIu8, info->table);
	}
	shell_print(list_context->shell, "%-*s  0x%02" PRIx8 "  %-*s  %-*s  %-*s  %-6s  %s",
		    KFSW_PARAM_TABLE_COLUMN, table_text, info->offset, KFSW_PARAM_NAME_COLUMN,
		    info->name, KFSW_PARAM_TYPE_COLUMN, kfsw_param_type_name(info->type),
		    KFSW_PARAM_MODE_COLUMN, kfsw_param_mode_name(info->flags),
		    (info->unit != NULL) ? info->unit : "-",
		    (info->description != NULL) ? info->description : "-");
	return true;
}

static bool print_param_info(const struct kfsw_param_info *info, void *context)
{
	struct param_list_context *list_context = context;

	if (list_context->filter_table && (info->table != list_context->table)) {
		return true;
	}
	struct kfsw_param_value value;
	char value_text[KFSW_PARAM_VALUE_TEXT_SIZE];
	char table_text[KFSW_PARAM_TABLE_COLUMN + 1];

	if (!list_context->header_printed) {
		print_list_header(list_context->shell);
		list_context->header_printed = true;
	}

	/* Remote listings show the table number; the name isn't sent. */
	if (info->table_name != NULL) {
		(void)snprintf(table_text, sizeof(table_text), "%s", info->table_name);
	} else {
		(void)snprintf(table_text, sizeof(table_text), "%" PRIu8, info->table);
	}

	if (list_context->local && (kfsw_param_get(info->name, &value) == 0)) {
		format_param_value(value_text, sizeof(value_text), &value);
	} else {
		(void)snprintf(value_text, sizeof(value_text), "-");
	}

	shell_print(list_context->shell, "%-*s  0x%02" PRIx8 "  %-*s  %-*s  %-*s  %s",
		    KFSW_PARAM_TABLE_COLUMN, table_text, info->offset, KFSW_PARAM_NAME_COLUMN,
		    info->name, KFSW_PARAM_TYPE_COLUMN, kfsw_param_type_name(info->type),
		    KFSW_PARAM_MODE_COLUMN, kfsw_param_mode_name(info->flags), value_text);
	return true;
}

static const char *table_holds(const struct kfsw_param_table_info *info)
{
	return (info->description != NULL) ? info->description : "";
}

static bool print_table_info(const struct kfsw_param_table_info *info, void *context)
{
	const struct param_list_context *list_context = context;
#if CONFIG_KFSW_PARAM_PERSISTENCE
	uint16_t kept = 0U;

	/* Values saved in the shared snapshot. */
	(void)kfsw_param_persist_table_count(info->id, &kept);
	shell_print(list_context->shell, "%3" PRIu8 "  %-7s  %-*s  %6" PRIu16 "  %4" PRIu16 "  %s",
		    info->id, kfsw_param_band_name(info->id), TABLE_NAME_COLUMN, info->name,
		    info->count, kept, table_holds(info));
#else
	shell_print(list_context->shell, "%3" PRIu8 "  %-7s  %-*s  %6" PRIu16 "  %s", info->id,
		    kfsw_param_band_name(info->id), TABLE_NAME_COLUMN, info->name, info->count,
		    table_holds(info));
#endif
	return true;
}

#if CONFIG_KFSW_PARAM_CSP
static int parse_param_node(const struct shell *sh, const char *text, uint16_t *node)
{
	struct kfsw_csp_info info;
	unsigned long parsed;
	int parse_error = 0;

	parsed = shell_strtoul(text, 10, &parse_error);
	if ((parse_error != 0) || (parsed == 0U) || (parsed > KFSW_CSP_BROADCAST_ADDRESS)) {
		shell_error(sh, "CSP node must be in range 1..%u", KFSW_CSP_BROADCAST_ADDRESS);
		return -EINVAL;
	}

	/* This node's own address means the local table, as no node at all does. */
	(void)kfsw_csp_get_info(&info);
	*node = (parsed == info.address) ? THIS_NODE : (uint16_t)parsed;
	return 0;
}
#endif

static int print_param_error(const struct shell *sh, const char *operation, const char *name,
			     int result)
{
	if (result == -ENOENT) {
		shell_error(sh, "%s: parameter '%s' not found", operation, name);
	} else if (result == -EACCES) {
		shell_error(sh, "%s: parameter '%s' is read-only or service is not ready",
			    operation, name);
	} else if (result == -EMSGSIZE) {
		shell_error(sh, "%s: value type or size does not match '%s'", operation, name);
	} else {
		shell_error(sh, "%s: parameter '%s' failed (%d)", operation, name, result);
	}
	return result;
}

static void format_param_value(char *text, size_t size, const struct kfsw_param_value *value)
{
	switch (value->type) {
	case KFSW_PARAM_U8:
		(void)snprintf(text, size, "%" PRIu8, value->scalar.u8);
		break;
	case KFSW_PARAM_U16:
		(void)snprintf(text, size, "%" PRIu16, value->scalar.u16);
		break;
	case KFSW_PARAM_U32:
		(void)snprintf(text, size, "%" PRIu32, value->scalar.u32);
		break;
	case KFSW_PARAM_U64:
		(void)snprintf(text, size, "%" PRIu64, value->scalar.u64);
		break;
	case KFSW_PARAM_I8:
		(void)snprintf(text, size, "%" PRId8, value->scalar.i8);
		break;
	case KFSW_PARAM_I16:
		(void)snprintf(text, size, "%" PRId16, value->scalar.i16);
		break;
	case KFSW_PARAM_I32:
		(void)snprintf(text, size, "%" PRId32, value->scalar.i32);
		break;
	case KFSW_PARAM_I64:
		(void)snprintf(text, size, "%" PRId64, value->scalar.i64);
		break;
	case KFSW_PARAM_X8:
		(void)snprintf(text, size, "0x%02" PRIx8, value->scalar.u8);
		break;
	case KFSW_PARAM_X16:
		(void)snprintf(text, size, "0x%04" PRIx16, value->scalar.u16);
		break;
	case KFSW_PARAM_X32:
		(void)snprintf(text, size, "0x%08" PRIx32, value->scalar.u32);
		break;
	case KFSW_PARAM_X64:
		(void)snprintf(text, size, "0x%016" PRIx64, value->scalar.u64);
		break;
#if CONFIG_KFSW_PARAM_FLOAT
	case KFSW_PARAM_FLOAT:
		(void)snprintf(text, size, "%.6g", (double)value->scalar.f32);
		break;
	case KFSW_PARAM_DOUBLE:
		(void)snprintf(text, size, "%.12g", value->scalar.f64);
		break;
#endif
	case KFSW_PARAM_STRING:
		/* Quoted so trailing spaces and empty values are visible. */
		(void)snprintf(text, size, "\"%s\"", value->text);
		break;
	case KFSW_PARAM_DATA: {
		/* Arrays are printed as a list. */
		size_t used = 0U;

		for (size_t index = 0U; (index < value->size) && (used + 5U < size); index++) {
			used += (size_t)snprintf(&text[used], size - used, "%s%u",
						 (index == 0U) ? "[" : ",", value->bytes[index]);
		}
		(void)snprintf(&text[used], size - used, "]");
		break;
	}
	case KFSW_PARAM_INVALID:
	default:
		(void)snprintf(text, size, "<unsupported>");
		break;
	}
}

static void print_param_value(const struct shell *sh, uint16_t node, const char *name,
			      const struct kfsw_param_value *value)
{
	char text[KFSW_PARAM_VALUE_TEXT_SIZE];

	format_param_value(text, sizeof(text), value);
	if (node == THIS_NODE) {
		shell_print(sh, "%s = %s", name, text);
	} else {
		shell_print(sh, "%" PRIu16 ":%s = %s", node, name, text);
	}
}

static int cmd_param_describe(const struct shell *sh, size_t argc, char **argv)
{
	struct param_list_context context = {.shell = sh, .local = true};
	int result;

	if (argc > 1U) {
		result = parse_table_id(sh, argv[1], &context.table);
		if (result != 0) {
			return result;
		}
		context.filter_table = true;
	}
	result = kfsw_param_visit(print_param_description, &context);
	if (result != 0) {
		shell_error(sh, "describe: %d", result);
		return result;
	}
	if (!context.header_printed) {
		shell_print(sh, "no parameters");
	}
	return 0;
}

/* One table at a time, each with its own budget: a whole node does not fit a
 * slow link, which is what the tables are for. The ids are collected before
 * any of them is asked for, because the walk that yields them is still
 * reading the reply that carries them.
 */
#if CONFIG_KFSW_PARAM_CSP
struct remote_tables {
	uint8_t id[KFSW_PARAM_TABLE_MODULE_LAST + 1U];
	size_t count;
};

static bool collect_remote_table_id(const struct kfsw_param_table_info *info, void *context)
{
	struct remote_tables *tables = context;

	if (tables->count < ARRAY_SIZE(tables->id)) {
		tables->id[tables->count++] = info->id;
	}
	return true;
}

static int list_remote_parameters(uint16_t node, struct param_list_context *context)
{
	struct remote_tables tables = {0};
	int result = kfsw_param_remote_tables(node, collect_remote_table_id, &tables);

	if (result == -ENOTSUP) {
		/* The node does not serve its table list. Ask for everything. */
		return kfsw_param_remote_visit(node, print_param_info, context);
	}
	if (result != 0) {
		return result;
	}
	for (size_t i = 0; i < tables.count; i++) {
		result = kfsw_param_remote_visit_table(node, tables.id[i], print_param_info,
						       context);
		if (result != 0) {
			return result;
		}
	}
	return 0;
}

#endif

static int cmd_param_listall(const struct shell *sh, size_t argc, char **argv)
{
	struct param_list_context context = {
		.shell = sh,
		.header_printed = false,
		.local = true,
	};
	int result;

#if CONFIG_KFSW_PARAM_CSP
	if (argc == 1U) {
		result = kfsw_param_visit(print_param_info, &context);
	} else {
		uint16_t node;

		result = parse_param_node(sh, argv[1], &node);
		if (result != 0) {
			return result;
		}
		if (node == THIS_NODE) {
			result = kfsw_param_visit(print_param_info, &context);
		} else {
			context.local = false;
			result = list_remote_parameters(node, &context);
			if (kfsw_shell_no_answer(result)) {
				return kfsw_shell_remote_failed(sh, "param listall", node, result);
			}
		}
	}
#else
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
	result = kfsw_param_visit(print_param_info, &context);
#endif

#if CONFIG_KFSW_PARAM_CSP
	if ((result == -ENOSPC) && !context.local) {
		/* The descriptor cache filled up during the download; name the option to raise. */
		shell_error(sh,
			    "parameter list failed: the remote cache holds %d descriptors; "
			    "raise CONFIG_KFSW_PARAM_REMOTE_POOL_SIZE",
			    CONFIG_KFSW_PARAM_REMOTE_POOL_SIZE);
		return result;
	}
#endif
	if (result != 0) {
		shell_error(sh, "parameter list failed (%d)", result);
	}
	return result;
}

static int cmd_param_get(const struct shell *sh, size_t argc, char **argv)
{
	struct kfsw_param_value value;
	const char *name;
	uint16_t node = 0U;
	int result;

#if CONFIG_KFSW_PARAM_CSP
	if (argc == 2U) {
		name = argv[1];
		result = kfsw_param_get(name, &value);
	} else {
		result = parse_param_node(sh, argv[1], &node);
		if (result != 0) {
			return result;
		}
		name = argv[2];
		result = (node == THIS_NODE) ? kfsw_param_get(name, &value)
					     : kfsw_param_remote_get(node, name, &value);
	}
#else
	ARG_UNUSED(argc);
	name = argv[1];
	result = kfsw_param_get(name, &value);
#endif

#if CONFIG_KFSW_PARAM_CSP
	if ((node != THIS_NODE) && kfsw_shell_no_answer(result)) {
		return kfsw_shell_remote_failed(sh, "param get", node, result);
	}
#endif
	if (result != 0) {
		return print_param_error(sh, "get", name, result);
	}
	print_param_value(sh, node, name, &value);
	return 0;
}

static int cmd_param_set(const struct shell *sh, size_t argc, char **argv)
{
	struct kfsw_param_value value;
	const char *name;
	const char *text;
	uint16_t node = 0U;
	int result;

#if CONFIG_KFSW_PARAM_CSP
	const char *pin = (argc > 4U) ? argv[4] : NULL;

	if (pin != NULL) {
		result = kfsw_shell_take_pin(sh, KFSW_AUTHORITY_ACTIVATION, pin);
		if (result != 0) {
			return result;
		}
	}
	if (argc == 3U) {
		name = argv[1];
		text = argv[2];
		result = kfsw_param_get(name, &value);
	} else {
		result = parse_param_node(sh, argv[1], &node);
		if (result != 0) {
			return result;
		}
		name = argv[2];
		text = argv[3];
		result = (node == THIS_NODE) ? kfsw_param_get(name, &value)
					     : kfsw_param_remote_get(node, name, &value);
	}
#else
	ARG_UNUSED(argc);
	name = argv[1];
	text = argv[2];
	result = kfsw_param_get(name, &value);
#endif
#if CONFIG_KFSW_PARAM_CSP
	if ((node != THIS_NODE) && kfsw_shell_no_answer(result)) {
		return kfsw_shell_remote_failed(sh, "param set", node, result);
	}
#endif
	if (result != 0) {
		return print_param_error(sh, "set", name, result);
	}

	result = kfsw_param_parse_text(text, &value);
	if (result != 0) {
		shell_error(sh, "set: invalid %s value '%s'", kfsw_param_type_name(value.type),
			    text);
		return result;
	}

	if (node == THIS_NODE) {
		result = kfsw_param_set(name, &value);
		if (result == 0) {
			/* Print the stored value. Write-only inputs may already be cleared. */
			result = kfsw_param_get(name, &value);
		}
	}
#if CONFIG_KFSW_PARAM_CSP
	else {
		result = kfsw_param_remote_set_pin(node, name, &value, pin);
		if (result == -EPERM) {
			if (pin == NULL) {
				shell_error(sh,
					    "param set: %s is protected; end the line with the "
					    "pin of node %u",
					    name, node);
			} else {
				shell_error(sh, "param set: node %u refused write (wrong pin)",
					    node);
			}
			return result;
		}
		if (result == -ERANGE) {
			shell_error(sh, "param set: node %u refused the value '%s'", node, text);
			return result;
		}
		if (kfsw_shell_no_answer(result)) {
			return kfsw_shell_remote_failed(sh, "param set", node, result);
		}
	}
#endif
	if (result != 0) {
		return print_param_error(sh, "set", name, result);
	}
	print_param_value(sh, node, name, &value);

	/* Say whether the value applies now or at the next boot. */
	if (node == THIS_NODE) {
		struct kfsw_param_info info;

		/* Writable and not live: "wb" and "wpb" both apply at the next boot. */
		if ((kfsw_param_get_info(name, &info) == 0) &&
		    ((info.flags & KFSW_PARAM_FLAG_READ_ONLY) == 0U) &&
		    ((info.flags & KFSW_PARAM_FLAG_LIVE) == 0U)) {
			shell_print(sh, "Takes effect after reboot if saved.");
		}
	}
	return 0;
}

static int parse_table_id(const struct shell *sh, const char *text, uint8_t *table)
{
	unsigned long parsed;
	int parse_error = 0;

	parsed = shell_strtoul(text, 10, &parse_error);
	if ((parse_error != 0) || (parsed < KFSW_PARAM_TABLE_CORE_FIRST) ||
	    (parsed > KFSW_PARAM_TABLE_MODULE_LAST)) {
		shell_error(sh, "table must be in range %u..%u", KFSW_PARAM_TABLE_CORE_FIRST,
			    KFSW_PARAM_TABLE_MODULE_LAST);
		return -EINVAL;
	}
	*table = (uint8_t)parsed;
	return 0;
}

static int print_local_table(const struct shell *sh, struct param_list_context *context)
{
	int result = kfsw_param_visit(print_param_info, context);

	if (result != 0) {
		shell_error(sh, "parameter table failed (%d)", result);
		return result;
	}
	if (!context->header_printed) {
		shell_print(sh, "table %u holds no parameters here", context->table);
	}
	return 0;
}

/*
 * One table, local or remote. A node's descriptors are fetched once.
 */
static int cmd_param_table(const struct shell *sh, size_t argc, char **argv)
{
	struct param_list_context context = {
		.shell = sh,
		.header_printed = false,
		.local = true,
		.filter_table = true,
	};
	int result;

#if CONFIG_KFSW_PARAM_CSP
	if (argc == 2U) {
		result = parse_table_id(sh, argv[1], &context.table);
		if (result != 0) {
			return result;
		}
		return print_local_table(sh, &context);
	} else {
		uint16_t node;

		result = parse_param_node(sh, argv[1], &node);
		if (result != 0) {
			return result;
		}
		result = parse_table_id(sh, argv[2], &context.table);
		if (result != 0) {
			return result;
		}
		if (node == THIS_NODE) {
			return print_local_table(sh, &context);
		}
		/* Names first, then one request for the values. Asking for the
		 * table alone keeps the exchange inside the refresh budget.
		 */
		result = kfsw_param_remote_visit_table(node, context.table, collect_table_names,
						       &context);
		if (result == -ENOTSUP) {
			result = kfsw_param_remote_visit(node, collect_table_names, &context);
		}
		if (result != 0) {
			return kfsw_shell_remote_failed(sh, "param table", node, result);
		}
		if (context.name_count == 0U) {
			shell_print(sh, "node %u carries no table %u", node, context.table);
			return 0;
		}

		/* One exchange per window. The window is static because each value is
		 * about 120 bytes and the shell stack is small.
		 */
		static struct kfsw_param_value window[KFSW_PARAM_REMOTE_WINDOW];

		print_list_header(sh);
		for (size_t base = 0U; base < context.name_count;
		     base += KFSW_PARAM_REMOTE_WINDOW) {
			size_t span = MIN(context.name_count - base, KFSW_PARAM_REMOTE_WINDOW);
			int read_result = kfsw_param_remote_get_many(node, &context.names[base],
								     span, window);
			bool read_ok = (read_result == 0);

			/* The names are listed anyway, with "-" for missing values. */
			if (!read_ok) {
				(void)kfsw_shell_remote_failed(sh, "param table", node,
							       read_result);
			}

			for (size_t offset = 0U; offset < span; offset++) {
				size_t index = base + offset;
				char value_text[KFSW_PARAM_VALUE_TEXT_SIZE];
				char table_text[KFSW_PARAM_TABLE_COLUMN + 1];

				if (read_ok) {
					format_param_value(value_text, sizeof(value_text),
							   &window[offset]);
				} else {
					(void)snprintf(value_text, sizeof(value_text), "-");
				}
				(void)snprintf(table_text, sizeof(table_text), "%u", context.table);
				shell_print(sh, "%-*s  0x%02x  %-*s  %-*s  %-*s  %s",
					    KFSW_PARAM_TABLE_COLUMN, table_text,
					    context.offsets[index], KFSW_PARAM_NAME_COLUMN,
					    context.names[index], KFSW_PARAM_TYPE_COLUMN,
					    kfsw_param_type_name(context.types[index]),
					    KFSW_PARAM_MODE_COLUMN,
					    kfsw_param_mode_name(context.param_flags[index]),
					    value_text);
			}
		}
		return 0;
	}
#else
	ARG_UNUSED(argc);
	result = parse_table_id(sh, argv[1], &context.table);
	if (result != 0) {
		return result;
	}
#endif
	return print_local_table(sh, &context);
}

#if CONFIG_KFSW_PARAM_CSP
struct table_search {
	uint8_t id;
	struct kfsw_param_table_info found;
	bool known;
};

static bool find_table(const struct kfsw_param_table_info *info, void *context)
{
	struct table_search *search = context;

	if (info->id != search->id) {
		return true;
	}
	search->found = *info;
	search->known = true;
	return false;
}

/* The remote table protocol does not carry a persistent-value count. */
static void print_table_heading(const struct shell *sh)
{
	shell_print(sh, "%3s  %-7s  %-*s  %6s  %s", " id", "layer", TABLE_NAME_COLUMN, "name",
		    "params", "holds");
	shell_print(sh, "%.3s  %.7s  %.*s  %.6s  %.5s", "---------", "---------", TABLE_NAME_COLUMN,
		    "--------------------------------", "---------", "---------");
}

/* The node names its own tables, so one this build does not carry is still
 * named.
 */
static bool print_remote_table(const struct kfsw_param_table_info *info, void *context)
{
	const struct shell *sh = context;

	shell_print(sh, "%3u  %-7s  %-*s  %6u  %s", info->id, kfsw_param_band_name(info->id),
		    TABLE_NAME_COLUMN, info->name, info->count,
		    info->description != NULL ? info->description : "");
	return true;
}

static int print_remote_tables(const struct shell *sh, uint16_t node)
{
	struct param_list_context context = {.shell = sh, .local = false};
	int result;

	print_table_heading(sh);
	result = kfsw_param_remote_tables(node, print_remote_table, (void *)sh);
	if (result == 0) {
		return 0;
	}
	if (result != -ENOTSUP) {
		return kfsw_shell_remote_failed(sh, "param whichtables", node, result);
	}

	/* The node does not serve the table list. Count its descriptors instead. */
	result = kfsw_param_remote_visit(node, tally_table, &context);
	if (result != 0) {
		return kfsw_shell_remote_failed(sh, "param whichtables", node, result);
	}

	for (unsigned int table = KFSW_PARAM_TABLE_CORE_FIRST;
	     table <= KFSW_PARAM_TABLE_MODULE_LAST; table++) {
		struct table_search search = {.id = (uint8_t)table};

		if (context.counts[table] == 0U) {
			continue;
		}
		(void)kfsw_param_visit_tables(find_table, &search);
		shell_print(sh, "%3u  %-7s  %-*s  %6u  %s", table,
			    kfsw_param_band_name((uint8_t)table), TABLE_NAME_COLUMN,
			    search.known ? search.found.name : "-", context.counts[table],
			    search.known ? table_holds(&search.found) : "");
	}
	return 0;
}
#endif

static int cmd_param_whichtables(const struct shell *sh, size_t argc, char **argv)
{
	struct param_list_context context = {
		.shell = sh,
		.header_printed = false,
		.local = true,
	};
	int result;

#if CONFIG_KFSW_PARAM_CSP
	if (argc == 2U) {
		uint16_t node;

		result = parse_param_node(sh, argv[1], &node);
		if (result != 0) {
			return result;
		}
		if (node != THIS_NODE) {
			return print_remote_tables(sh, node);
		}
	}
#else
	ARG_UNUSED(argc);
#endif
	ARG_UNUSED(argv);

#if CONFIG_KFSW_PARAM_PERSISTENCE
	shell_print(sh, "%3s  %-7s  %-*s  %6s  %4s  %s", " id", "layer", TABLE_NAME_COLUMN, "name",
		    "params", "kept", "holds");
	shell_print(sh, "%.3s  %.7s  %.*s  %.6s  %.4s  %.5s", "---------", "---------",
		    TABLE_NAME_COLUMN, "--------------------------------", "---------", "---------",
		    "---------");
#else
	shell_print(sh, "%3s  %-7s  %-*s  %6s  %s", " id", "layer", TABLE_NAME_COLUMN, "name",
		    "params", "holds");
	shell_print(sh, "%.3s  %.7s  %.*s  %.6s  %.5s", "---------", "---------", TABLE_NAME_COLUMN,
		    "--------------------------------", "---------", "---------");
#endif

	result = kfsw_param_visit_tables(print_table_info, &context);
	if (result != 0) {
		shell_error(sh, "parameter tables failed (%d)", result);
	}
	return result;
}

#if CONFIG_KFSW_PARAM_PERSISTENCE
static int cmd_param_save(const struct shell *sh, size_t argc, char **argv)
{
	int result;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	result = kfsw_param_persist_save();
	if (result != 0) {
		shell_error(sh, "Parameter snapshot save: FAIL (%d)", result);
		return result;
	}
	shell_print(sh, "Parameter snapshot save: PASS");
	return 0;
}

/*
 * Write the snapshot and report how much of it one table uses. Use it with
 * param_autosave off to save only when asked.
 */
static int cmd_param_persist(const struct shell *sh, size_t argc, char **argv)
{
	uint16_t kept = 0U;
	uint8_t table;
	int result;

	ARG_UNUSED(argc);

	result = parse_table_id(sh, argv[1], &table);
	if (result != 0) {
		return result;
	}

	result = kfsw_param_persist_table_count(table, &kept);
	if (result == -ENOENT) {
		shell_error(sh, "No table %u on this node", table);
		return result;
	}
	if (result != 0) {
		shell_error(sh, "table %u: %d", table, result);
		return result;
	}
	if (kept == 0U) {
		shell_warn(sh, "Table %u contributes no snapshot values", table);
	}

	result = kfsw_param_persist_save();
	if (result != 0) {
		shell_error(sh, "Parameter snapshot save: FAIL (%d)", result);
		return result;
	}

	uint32_t bytes = kfsw_param_persist_bytes();

	shell_print(sh, "Snapshot written, %u byte%s; table %u contributes %u value%s", bytes,
		    (bytes == 1U) ? "" : "s", table, kept, (kept == 1U) ? "" : "s");
	return 0;
}

static int cmd_param_load(const struct shell *sh, size_t argc, char **argv)
{
	int result;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	result = kfsw_param_persist_load();
	if (result == -ENOENT) {
		shell_error(sh, "Parameter snapshot load: no saved snapshot");
		return result;
	}
	if (result != 0) {
		shell_error(sh, "Parameter snapshot load: FAIL (%d)", result);
		return result;
	}
	shell_print(sh, "Parameter snapshot load: PASS");
	return 0;
}

static int cmd_param_defaults(const struct shell *sh, size_t argc, char **argv)
{
	int result;

	ARG_UNUSED(argc);
	ARG_UNUSED(argv);

	result = kfsw_param_restore_defaults();
	if (result != 0) {
		shell_error(sh, "Parameter defaults: FAIL (%d)", result);
		return result;
	}
	shell_print(sh, "Parameter defaults: PASS (saved snapshot unchanged)");
	return 0;
}

static int cmd_param_clear(const struct shell *sh, size_t argc, char **argv)
{
	int result;

#if CONFIG_KFSW_COMMAND
	if (argc > 1U) {
		return kfsw_shell_run_pin_command(sh, "param_clear", argv[1],
						  argc == 3U ? argv[2] : NULL);
	}
#else
	ARG_UNUSED(argc);
	ARG_UNUSED(argv);
#endif

	result = kfsw_param_persist_clear();
	if (result != 0) {
		shell_error(sh, "Parameter snapshot clear: FAIL (%d)", result);
		return result;
	}
	shell_print(sh, "Parameter snapshot clear: PASS (RAM unchanged)");
	return 0;
}

static int cmd_param_verify(const struct shell *sh, size_t argc, char **argv)
{
	int result;

#if CONFIG_KFSW_COMMAND
	if (argc == 3U) {
		uint16_t node;

		result = kfsw_shell_parse_node(sh, argv[1], &node);
		if (result != 0) {
			return result;
		}
		return kfsw_shell_run_command(sh, node, "param_verify", 1U, &argv[2]);
	}
#else
	ARG_UNUSED(argc);
#endif
	result = kfsw_param_persist_verify(argv[1]);
	if (result != 0) {
		shell_error(sh, "Parameter snapshot verify: FAIL (%d)", result);
		return result;
	}
	shell_print(sh, "snapshot: matches");
	return 0;
}
#endif

SHELL_STATIC_SUBCMD_SET_CREATE(
	param_commands,
#if CONFIG_KFSW_PARAM_PERSISTENCE
#if CONFIG_KFSW_COMMAND
	SHELL_CMD_ARG(clear, NULL,
		      "Delete the saved snapshot; RAM is unchanged: clear or clear <node> <pin>",
		      cmd_param_clear, 1, 2),
	SHELL_CMD_ARG(verify, NULL, "Compare RAM with the saved snapshot: verify [node] <name>",
		      cmd_param_verify, 2, 1),
#else
	SHELL_CMD_ARG(clear, NULL, "Delete the saved snapshot and leave RAM unchanged",
		      cmd_param_clear, 1, 0),
	SHELL_CMD_ARG(verify, NULL, "Compare RAM with the saved snapshot: verify <name>",
		      cmd_param_verify, 2, 0),
#endif
	SHELL_CMD_ARG(defaults, NULL, "Restore compiled defaults in RAM only", cmd_param_defaults,
		      1, 0),
#endif
	SHELL_CMD_ARG(get, NULL,
#if CONFIG_KFSW_PARAM_CSP
		      "Get local or remote value: get [node] <name>", cmd_param_get, 2, 1),
#else
		      "Get a local value: get <name>", cmd_param_get, 2, 0),
#endif
#if CONFIG_KFSW_PARAM_PERSISTENCE
	SHELL_CMD_ARG(load, NULL, "Reload the saved snapshot into RAM", cmd_param_load, 1, 0),
#endif
	SHELL_CMD_ARG(listall, NULL,
#if CONFIG_KFSW_PARAM_CSP
		      "Every parameter of a node, with its value: listall [node]", cmd_param_listall,
		      1, 1),
#else
		      "Every parameter, with its value: listall", cmd_param_listall, 1, 0),
#endif
	SHELL_CMD_ARG(describe, NULL,
		      "What each parameter is, with its unit: describe [table]",
		      cmd_param_describe, 1, 1),
#if CONFIG_KFSW_PARAM_PERSISTENCE
	SHELL_CMD_ARG(persist, NULL,
		      "Write the snapshot and report one table's share: persist <table>",
		      cmd_param_persist, 2, 0),
	SHELL_CMD_ARG(save, NULL, "Save persistent parameters to storage", cmd_param_save, 1, 0),
#endif
	SHELL_CMD_ARG(set, NULL,
#if CONFIG_KFSW_PARAM_CSP
		      "Set local or remote value: set [node] <name> <value> [pin]",
		      cmd_param_set, 3, 2),
#else
		      "Set a local value: set <name> <value>", cmd_param_set, 3, 0),
#endif
	SHELL_CMD_ARG(table, NULL,
#if CONFIG_KFSW_PARAM_CSP
		      "The parameters of one table, with values: table [node] <id>",
		      cmd_param_table, 2, 1),
#else
		      "The parameters of one table, with values: table <id>", cmd_param_table,
		      2, 0),
#endif
	SHELL_CMD_ARG(whichtables, NULL,
#if CONFIG_KFSW_PARAM_CSP
		      "The tables a node carries, without values: whichtables [node]",
		      cmd_param_whichtables, 1, 1),
#else
		      "The tables, without values: whichtables", cmd_param_whichtables, 1, 0),
#endif
	SHELL_SUBCMD_SET_END);

SHELL_CMD_REGISTER(param, &param_commands, "Parameter commands.", NULL);
