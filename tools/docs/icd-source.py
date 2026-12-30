#!/usr/bin/env python3
"""Every shell command the sources define, read from the SHELL_* macros.

Reading the sources rather than a running image is deliberate: an image only
carries what its own configuration enabled, so it cannot describe a command
that exists but is switched off in that build.
"""

import argparse
import pathlib
import re
import sys

ROOTS = (
    "k-fsw/app",
    "kfsw-services/src",
    "kfsw-comms/src",
    "kfsw-platform/src",
    "kfsw-modules",
)

def strip_comments(text):
    """Remove comments without touching string literals."""
    out = []
    i = 0
    while i < len(text):
        ch = text[i]
        if ch == '"':
            j = i + 1
            while j < len(text):
                if text[j] == "\\":
                    j += 2
                    continue
                if text[j] == '"':
                    break
                j += 1
            out.append(text[i : j + 1])
            i = j + 1
        elif text.startswith("/*", i):
            end = text.find("*/", i + 2)
            i = len(text) if end < 0 else end + 2
            out.append(" ")
        elif text.startswith("//", i):
            end = text.find("\n", i)
            i = len(text) if end < 0 else end
            out.append(" ")
        else:
            out.append(ch)
            i += 1
    return "".join(out)


def select_branches(text):
    """Reduce each #if/#else to its first branch, blanking the rest.

    A macro call may be split across a conditional with each branch supplying
    its own closing parenthesis, so counting both leaves the text unbalanced and
    the enclosing set ends early. Lines are blanked rather than removed, so byte
    offsets stay valid and guard_at() still reports the condition a call sits
    under.
    """
    chars = list(text)

    def blank(start, end):
        for i in range(start, end):
            if chars[i] != "\n":
                chars[i] = " "

    stack, position = [], 0
    for line in text.splitlines(keepends=True):
        start, end = position, position + len(line)
        position = end
        dropping = any(stack)
        match = re.match(r"[ \t]*#[ \t]*(if|ifdef|ifndef|elif|else|endif)\b(.*)", line)
        if match:
            kind, rest = match.group(1), match.group(2)
            blank(start, end)
            if kind in ("if", "ifdef", "ifndef"):
                # `#if 0` guards code that is not built at all.
                stack.append(kind == "if" and rest.strip().startswith("0"))
            elif kind in ("elif", "else") and stack:
                stack[-1] = True
            elif kind == "endif" and stack:
                stack.pop()
        elif dropping:
            blank(start, end)
    return "".join(chars)


def macro_calls(text, macros, base=0):
    """Yield (macro, argument text, absolute offset) in source order.

    Longest name first, so SHELL_CMD_ARG is never read as SHELL_CMD.
    """
    pattern = "|".join(sorted(macros, key=len, reverse=True))
    for match in re.finditer(rf"\b({pattern})\s*\(", text):
        depth, i, in_string = 1, match.end(), False
        while i < len(text) and depth:
            ch = text[i]
            if in_string:
                if ch == "\\":
                    i += 2
                    continue
                if ch == '"':
                    in_string = False
            elif ch == '"':
                in_string = True
            elif ch == "(":
                depth += 1
            elif ch == ")":
                depth -= 1
            i += 1
        yield match.group(1), text[match.end() : i - 1], base + match.start()


def guard_at(text, offset):
    """The nearest #if still open at offset, as written."""
    stack = []
    for match in re.finditer(r"^[ \t]*#[ \t]*(if|ifdef|ifndef|elif|else|endif)\b[ \t]*(.*)$",
                             text[:offset], re.MULTILINE):
        kind, rest = match.group(1), match.group(2).strip()
        if kind in ("if", "ifdef", "ifndef"):
            prefix = {"if": "", "ifdef": "defined ", "ifndef": "!defined "}[kind]
            stack.append(prefix + rest)
        elif kind in ("elif", "else"):
            if stack:
                stack[-1] = ("elif " + rest) if kind == "elif" else "else"
        elif stack:
            stack.pop()
    for condition in reversed(stack):
        cleaned = re.sub(r"\s+", " ", condition).strip()
        if "CONFIG_" in cleaned:
            return cleaned
    return ""


def split_args(text):
    """Split on top-level commas, respecting strings, parens and braces."""
    parts, depth, in_string, current = [], 0, False, []
    i = 0
    while i < len(text):
        ch = text[i]
        if in_string:
            current.append(ch)
            if ch == "\\":
                current.append(text[i + 1])
                i += 2
                continue
            if ch == '"':
                in_string = False
        elif ch == '"':
            in_string = True
            current.append(ch)
        elif ch in "([{":
            depth += 1
            current.append(ch)
        elif ch in ")]}":
            depth -= 1
            current.append(ch)
        elif ch == "," and depth == 0:
            parts.append("".join(current).strip())
            current = []
        else:
            current.append(ch)
        i += 1
    if current:
        parts.append("".join(current).strip())
    return parts


def literal(text):
    """Join adjacent C string literals into one value."""
    pieces = re.findall(r'"((?:[^"\\]|\\.)*)"', text or "")
    joined = "".join(pieces)
    return joined.replace('\\"', '"').replace("\\n", " ").replace("\\t", " ").strip()


def cell(text):
    """Make text safe for a Markdown table that Doxygen also parses.

    A pipe would start a new column, and Doxygen reads `<name>` in a usage
    string as an HTML tag and refuses the page.
    """
    return (
        (text or "")
        .replace("&", "&amp;")
        .replace("<", "&lt;")
        .replace(">", "&gt;")
        .replace("|", "\\|")
        # Doxygen reads @word as one of its own commands.
        .replace("@", "&#64;")
    )


def set_name(text):
    text = (text or "").strip()
    if text in ("NULL", "", "0"):
        return None
    return text.lstrip("&").strip()


def arity(minimum, optional):
    try:
        low = int(re.sub(r"[^0-9]", "", minimum or "")) - 1
        if re.match(r"\s*[A-Za-z_]", optional or ""):
            # The build decides the upper end, as in CONFIG_KFSW_HK_ENTRIES + 3.
            return f"{low}+" if low else "any"
        extra = int(re.sub(r"[^0-9]", "", optional or ""))
    except ValueError:
        return ""
    if extra >= 255:
        return f"{low}+" if low else "any"
    high = low + extra
    if low == high:
        return str(low)
    return f"{low}-{high}"


def collect(workspace):
    sets, roots, attach = {}, [], {}
    files = []
    for root in ROOTS:
        base = workspace / root
        if base.is_dir():
            files.extend(sorted(base.rglob("*.c")))

    for path in files:
        try:
            text = select_branches(strip_comments(path.read_text(errors="replace")))
        except OSError:
            continue
        if "SHELL_" not in text:
            continue
        where = str(path.relative_to(workspace))

        for _macro, body, offset in macro_calls(
            text, ("SHELL_STATIC_SUBCMD_SET_CREATE", "SHELL_SUBCMD_SET_CREATE")
        ):
            args = split_args(body)
            if not args:
                continue
            name = args[0].strip()
            # Preprocessor lines live inside the argument list, so scan the
            # whole body for entries rather than trusting comma splitting.
            start = text.index(body, offset) if body else offset
            entries = []
            for kind, inner, at in macro_calls(
                body, ("SHELL_CMD_ARG", "SHELL_CMD"), base=start
            ):
                label = "arg" if kind == "SHELL_CMD_ARG" else "plain"
                entries.append((label, split_args(inner), where, guard_at(text, at)))
            for raw in args[1:]:
                if raw.strip().startswith("("):
                    attach.setdefault(raw.strip("() "), name)
            sets.setdefault(name, []).extend(entries)

        for kind, body, at in macro_calls(
            text, ("SHELL_CMD_ARG_REGISTER", "SHELL_CMD_REGISTER", "SHELL_SUBCMD_ADD")
        ):
            args = split_args(body)
            guard = guard_at(text, at)
            if kind == "SHELL_CMD_REGISTER" and len(args) >= 3:
                roots.append(
                    (args[0].strip(), set_name(args[1]), literal(args[2]), "", where, guard)
                )
            elif kind == "SHELL_CMD_ARG_REGISTER" and len(args) >= 6:
                roots.append(
                    (
                        args[0].strip(),
                        set_name(args[1]),
                        literal(args[2]),
                        arity(args[4], args[5]),
                        where,
                        guard,
                    )
                )
            elif kind == "SHELL_SUBCMD_ADD" and len(args) >= 7:
                key = args[0].strip("() ")
                sets.setdefault(f"@{key}", []).append(
                    (
                        "add",
                        [args[1].strip(), args[2], args[3], args[4], args[5], args[6]],
                        where,
                        guard,
                    )
                )
    return sets, roots, attach


def entry_fields(kind, args, where, guard):
    name = args[0].strip()
    child = set_name(args[1]) if len(args) > 1 else None
    help_text = literal(args[2]) if len(args) > 2 else ""
    if kind == "plain":
        return name, child, help_text, "", where, guard
    if len(args) >= 6:
        return name, child, help_text, arity(args[4], args[5]), where, guard
    return name, child, help_text, "", where, guard


def walk(sets, attach, set_ref, path, rows, seen, inherited=""):
    entries = list(sets.get(set_ref, []))
    for key, holder in attach.items():
        if holder == set_ref:
            entries.extend(sets.get(f"@{key}", []))
    for kind, args, where, guard in entries:
        name, child, help_text, args_text, origin, cond = entry_fields(
            kind, args, where, guard
        )
        full = f"{path} {name}".strip()
        if full in seen:
            continue
        seen.add(full)
        rows.append((full, args_text, help_text, origin, cond or inherited or ""))
        if child:
            walk(sets, attach, child, full, rows, seen, cond or inherited)


def render(rows):
    out = ["## Shell commands", ""]
    out.append(
        "Read from the `SHELL_*` macros in the sources, so a command a particular "
        "image switches off is still listed."
    )
    out.append("")
    out.append("| Command | Args | What it does | Built when | Defined in |")
    out.append("| --- | --- | --- | --- | --- |")
    for full, args_text, help_text, origin, cond in rows:
        gate = f"`{cond}`" if cond else "always"
        out.append(
            f"| `{full}` | {args_text or '-'} | {cell(help_text) or '-'} "
            f"| {gate} | `{origin}` |"
        )
    out.append("")
    return "\n".join(out)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--workspace", default=None)
    parser.add_argument(
        "--write", action="store_true", help="write docs/icd.md instead of stdout"
    )
    parser.add_argument(
        "--check",
        action="store_true",
        help="compare with the committed page and fail on a difference",
    )
    arguments = parser.parse_args()

    repository = pathlib.Path(__file__).resolve().parents[2]
    workspace = pathlib.Path(arguments.workspace) if arguments.workspace else repository.parent

    sets, roots, attach = collect(workspace)
    rows, seen = [], set()
    for name, child, help_text, args_text, where, guard in sorted(roots):
        rows.append((name, args_text, help_text, where, guard))
        seen.add(name)
        if child:
            walk(sets, attach, child, name, rows, seen, guard)

    param_sets, param_arrays = collect_parameters(workspace)
    parameters_page, parameter_count = render_parameters(param_sets, param_arrays)

    registry = collect_commands(workspace)
    version = icd_version(workspace)
    page = "\n".join(
        [
            "# Interface control document {#icd}",
            "",
            f"ICD version {version or 'unknown'} (`KFSW_ICD_VERSION`, readable on a node as"
            " `param_icd_version`). A renamed parameter is listed with the name it"
            " had, which a node still accepts.",
            "",
            "Every shell command, remote command and parameter the sources define."
            " Read from the sources and not from a running image, so an interface"
            " a particular configuration switches off is still described. The"
            " `Built when` column names the condition that has to hold for it to"
            " be in an image.",
            "",
            "Mode letters: `r` read only, `w` writable, `p` kept across a reset,"
            " `b` write applied at next boot (without `b`, applied immediately),"
            " `c` operator configuration, `i` system identity, `d` diagnostic,"
            " `o` owner persists it, `l` applied live, `n` local writes only,"
            " `a` remote writes require activation authority.",
            "",
            render(rows),
            render_commands(registry),
            parameters_page,
        ]
    )

    counts = (
        f"{len(rows)} shell commands, {len(registry)} remote commands, "
        f"{len(param_sets)} tables, {parameter_count} parameters"
    )
    target = repository / "docs" / "icd.md"

    if arguments.check:
        committed = target.read_text() if target.is_file() else ""
        if committed.rstrip("\n") != page.rstrip("\n"):
            print(f"ERROR: {target} is stale; regenerate it with --write")
            return 1
        print(f"ICD: up to date ({counts})")
        return 0

    if arguments.write:
        target.write_text(page.rstrip("\n") + "\n")
        print(f"ICD: wrote {target} ({counts})")
        return 0

    print(page)
    print(f"<!-- {counts} -->", file=sys.stderr)
    return 0




# --------------------------------------------------------------------------
# Parameters: the definition sets and their entries, also read from source.
# --------------------------------------------------------------------------

HEADER_ROOTS = ROOTS + ("k-fsw/app/src/parameters", "kfsw-services/include")

TYPE_NAMES = {
    "KFSW_PARAM_U8": "u8", "KFSW_PARAM_U16": "u16", "KFSW_PARAM_U32": "u32",
    "KFSW_PARAM_U64": "u64", "KFSW_PARAM_I8": "i8", "KFSW_PARAM_I16": "i16",
    "KFSW_PARAM_I32": "i32", "KFSW_PARAM_I64": "i64",
    "KFSW_PARAM_FLOAT": "f32", "KFSW_PARAM_DOUBLE": "f64",
    "KFSW_PARAM_STRING": "str", "KFSW_PARAM_DATA": "data",
}


def balanced(text, start, opener="{", closer="}"):
    """Return (body, end) for the braced block beginning at or after start."""
    begin = text.index(opener, start)
    depth, i, in_string = 1, begin + 1, False
    while i < len(text) and depth:
        ch = text[i]
        if in_string:
            if ch == "\\":
                i += 2
                continue
            if ch == '"':
                in_string = False
        elif ch == '"':
            in_string = True
        elif ch == opener:
            depth += 1
        elif ch == closer:
            depth -= 1
        i += 1
    return text[begin + 1 : i - 1], i


def designators(body):
    """The top-level `.key = value` pairs of a struct initializer."""
    fields = {}
    for part in split_args(body):
        match = re.match(r"\.\s*(\w+)\s*=\s*(.*)$", part, re.DOTALL)
        if match:
            fields[match.group(1)] = match.group(2).strip()
    return fields


def collect_defines(workspace):
    values = {}
    for root in HEADER_ROOTS:
        base = workspace / root
        if not base.is_dir():
            continue
        for path in base.rglob("*.h"):
            try:
                text = path.read_text(errors="replace")
            except OSError:
                continue
            for name, raw in re.findall(
                r"^[ \t]*#[ \t]*define[ \t]+(KFSW_\w*TABLE\w*)[ \t]+(.+)$",
                text,
                re.MULTILINE,
            ):
                raw = raw.split("/*")[0].strip()
                if raw.startswith('"'):
                    values[name] = literal(raw)
                else:
                    digits = re.sub(r"[^0-9]", "", raw)
                    values[name] = digits or raw
    return values


def resolve(token, defines):
    token = (token or "").strip()
    if token.startswith('"'):
        return literal(token)
    return defines.get(token, token)


STRING_LITERAL = re.compile(r'"(?:[^"\\]|\\.)*"')
NUMBER = r"(?:0x[0-9a-fA-F]+|\d+)"


def function_macros(text):
    """The function-like #defines of a source, as {name: (parameters, body)}."""
    found = {}
    for match in re.finditer(
        r"^[ \t]*#[ \t]*define[ \t]+(\w+)\(([^)]*)\)[ \t]*(.*)$",
        text.replace("\\\n", " "),
        re.MULTILINE,
    ):
        parameters = [name.strip() for name in match.group(2).split(",") if name.strip()]
        found[match.group(1)] = (parameters, match.group(3))
    return found


def number_defines(text):
    """The object-like #defines of a source whose value is one number."""
    return dict(
        re.findall(
            rf"^[ \t]*#[ \t]*define[ \t]+(\w+)[ \t]+({NUMBER}[uU]?)[ \t]*$", text, re.MULTILINE
        )
    )


def collect_lists(workspace):
    """Lists a composition header names, `#define LIST(ITEM) ITEM(a, 0) ITEM(b, 1)`."""
    lists = {}
    for root in HEADER_ROOTS:
        base = workspace / root
        if not base.is_dir():
            continue
        for path in base.rglob("*.h"):
            try:
                text = select_branches(strip_comments(path.read_text(errors="replace")))
            except OSError:
                continue
            for name, (parameters, body) in function_macros(text).items():
                if len(parameters) != 1:
                    continue
                items = re.findall(rf"\b{parameters[0]}\s*\(([^()]*)\)", body)
                if items:
                    lists[name] = [split_args(item) for item in items]
    return lists


def substitute(body, parameters, arguments):
    """One macro expansion: `#p` becomes a string, `p` its argument, `##` joins.

    String literals already in the body are left as written.
    """
    literals = STRING_LITERAL.findall(body)
    out = []
    for index, piece in enumerate(STRING_LITERAL.split(body)):
        for parameter, argument in zip(parameters, arguments, strict=True):
            piece = re.sub(rf"(?<!#)#\s*{parameter}\b", f'"{argument}"', piece)
            piece = re.sub(rf"\b{parameter}\b", argument, piece)
        out.append(re.sub(r"\s*##\s*", "", piece))
        if index < len(literals):
            out.append(literals[index])
    return "".join(out)


def expand(text, macros, depth=0):
    """Expand calls to the file's own function-like macros, nested ones included."""
    if not macros or depth > 8:
        return text
    out, last = [], 0
    for name, arguments, start in macro_calls(text, macros):
        if start < last:
            continue
        parameters, body = macros[name]
        end = text.index("(", start) + 1 + len(arguments) + 1
        out.append(text[last:start])
        out.append(substitute(body, parameters, split_args(arguments)))
        last = end
    out.append(text[last:])
    expanded = "".join(out)
    return expanded if expanded == text else expand(expanded, macros, depth + 1)


def expand_lists(body, macros, lists):
    """Replace `LIST(TEMPLATE)` in a definitions array by one TEMPLATE per item."""
    if not lists:
        return body
    out, last = [], 0
    for name, argument, start in macro_calls(body, lists):
        template = argument.strip()
        if template not in macros:
            continue
        parameters, template_body = macros[template]
        out.append(body[last:start])
        for arguments in lists[name]:
            out.append(expand(substitute(template_body, parameters, arguments), macros))
        last = body.index("(", start) + 1 + len(argument) + 1
    out.append(body[last:])
    return "".join(out)


def offset_text(raw, numbers):
    """An offset as the table prints it, computed when the source writes an expression."""
    raw = (raw or "").strip()
    if re.fullmatch(rf"{NUMBER}[uU]?", raw):
        return raw
    expression = re.sub(r"\b\w+\b", lambda word: numbers.get(word.group(0), word.group(0)), raw)
    expression = re.sub(rf"\b({NUMBER})[uU]\b", r"\1", expression)
    if not re.fullmatch(r"[0-9a-fA-Fx+*() \t]+", expression):
        return raw
    try:
        return f"0x{eval(expression, {'__builtins__': {}}):02x}"
    except (NameError, SyntaxError, TypeError, ValueError):
        return raw


def collect_parameters(workspace):
    defines = collect_defines(workspace)
    lists = collect_lists(workspace)
    arrays, sets = {}, []
    for root in ROOTS:
        base = workspace / root
        if not base.is_dir():
            continue
        for path in sorted(base.rglob("*.c")):
            try:
                text = select_branches(strip_comments(path.read_text(errors="replace")))
            except OSError:
                continue
            if "kfsw_param_definition" not in text:
                continue
            where = str(path.relative_to(workspace))
            macros = function_macros(text)
            numbers = number_defines(text)

            for match in re.finditer(
                r"struct\s+kfsw_param_definition\s+(\w+)\s*\[\s*\]\s*=", text
            ):
                body, _ = balanced(text, match.end())
                body = expand_lists(body, macros, lists)
                entries = []
                position = 0
                while True:
                    try:
                        inner, position = balanced(body, position)
                    except ValueError:
                        break
                    fields = designators(inner)
                    if "name" in fields:
                        if any(fields.get(callback, "NULL") not in ("NULL", "0")
                               for callback in ("apply", "changed", "changed_text", "changed_data")):
                            fields["flags"] = (fields.get("flags", "0")
                                               + " | KFSW_PARAM_FLAG_LIVE")
                        fields["offset"] = offset_text(fields.get("offset"), numbers)
                        entries.append(fields)
                arrays[(where, match.group(1))] = entries

            for match in re.finditer(
                r"struct\s+kfsw_param_definition_set\s+(\w+)\s*=", text
            ):
                body, _ = balanced(text, match.end())
                fields = designators(body)
                sets.append(
                    {
                        "table": resolve(fields.get("table"), defines),
                        "name": resolve(fields.get("name"), defines),
                        "holds": literal(fields.get("description", "")),
                        "description": fields.get("description", ""),
                        "array": (fields.get("definitions") or "").strip(),
                        "file": where,
                        "guard": guard_at(text, match.start()),
                    }
                )
    return sets, arrays


FLAG_LETTERS = {
    "READ_ONLY": "r",
    "PERSISTENT": "p",
    "CONFIGURATION": "c",
    "SYSTEM_INFO": "i",
    "DEBUG": "d",
    "OWNER_STORE": "o",
    "LIVE": "l",
    "LOCAL_ONLY": "n",
    "ACTIVATION": "a",
}


def flags_text(raw):
    """Shell write semantics followed by the additional metadata letters."""
    found = set(re.findall(r"KFSW_PARAM_FLAG_(\w+)", raw or ""))
    text = "r" if "READ_ONLY" in found else "w"
    if "PERSISTENT" in found:
        text += "p"
    if "READ_ONLY" not in found and "LIVE" not in found:
        text += "b"
    text += "".join(letter for name, letter in FLAG_LETTERS.items()
                    if name in found and name not in ("READ_ONLY", "PERSISTENT"))
    unknown = sorted(found - set(FLAG_LETTERS))
    return text + ("+" + ",".join(unknown) if unknown else "")


def icd_version(workspace):
    """KFSW_ICD_VERSION from parameter.h, or None when it cannot be read."""
    header = workspace / "kfsw-services/include/kfsw/services/parameter.h"
    try:
        text = header.read_text(errors="replace")
    except OSError:
        return None
    match = re.search(r"^[ \t]*#[ \t]*define[ \t]+KFSW_ICD_VERSION[ \t]+(\d+)U?\b", text,
                      re.MULTILINE)
    return match.group(1) if match else None


def render_parameters(sets, arrays):
    out = ["## Parameter tables", ""]
    out.append("| Table | Name | Params | Holds | Built when | Defined in |")
    out.append("| --- | --- | --- | --- | --- | --- |")
    for item in sorted(sets, key=lambda s: (str(s["table"]).zfill(3), s["name"])):
        count = len(arrays.get((item["file"], item["array"]), []))
        gate = f"`{item['guard']}`" if item["guard"] else "always"
        out.append(
            f"| {item['table']} | `{item['name']}` | {count} | {cell(item['holds']) or '-'} "
            f"| {gate} | `{item['file']}` |"
        )
    out.append("")
    out.append("## Parameters")
    out.append("")
    out.append("| Table | Offset | Name | Type | Mode | Unit | Holds |")
    out.append("| --- | --- | --- | --- | --- | --- | --- | --- |")
    total = 0
    for item in sorted(sets, key=lambda s: (str(s["table"]).zfill(3), s["name"])):
        for entry in arrays.get((item["file"], item["array"]), []):
            total += 1
            offset = entry.get("offset", "").rstrip("U")
            kind = TYPE_NAMES.get(entry.get("type", "").strip(), entry.get("type", ""))
            name = f"`{literal(entry.get('name', ''))}`"
            former = literal(entry.get("former_name", "NULL"))
            if former and former != "NULL":
                name += f" (was `{former}`)"
            out.append(
                f"| `{item['name']}` | {offset} | {name} "
                f"| {kind} | {flags_text(entry.get('flags'))} "
                f"| {cell(literal(entry.get('unit',''))) or '-'} "
                f"| {cell(literal(entry.get('description',''))) or '-'} |"
            )
    out.append("")
    return "\n".join(out), total




# --------------------------------------------------------------------------
# The command registry: what another node can be asked to run over CSP.
# --------------------------------------------------------------------------


def collect_commands(workspace):
    ids = {}
    for root in sorted(set(HEADER_ROOTS + ROOTS)):
        base = workspace / root
        if not base.is_dir():
            continue
        # The ids are defined beside the table as often as in a header.
        candidates = list(base.rglob("*.h")) + list(base.rglob("*.c"))
        for path in candidates:
            if "/tests/" in str(path):
                continue
            try:
                text = path.read_text(errors="replace")
            except OSError:
                continue
            for name, raw in re.findall(
                r"^[ \t]*#[ \t]*define[ \t]+(KFSW_COMMAND_ID_\w+)[ \t]+(.+)$",
                text,
                re.MULTILINE,
            ):
                digits = re.sub(r"[^0-9]", "", raw.split("/*")[0])
                ids[name] = digits or raw.strip()

    rows = []
    for root in ROOTS:
        base = workspace / root
        if not base.is_dir():
            continue
        for path in sorted(base.rglob("*.c")):
            # A fixture is not an interface.
            if "/tests/" in str(path) or path.name == "main.c":
                continue
            try:
                text = select_branches(strip_comments(path.read_text(errors="replace")))
            except OSError:
                continue
            if "kfsw_command_definition" not in text:
                continue
            where = str(path.relative_to(workspace))
            for match in re.finditer(
                r"struct\s+kfsw_command_definition\s+(\w+)\s*\[\s*\]\s*=", text
            ):
                body, _ = balanced(text, match.end())
                offset_in_file = text.index(body, match.end())
                position = 0
                while True:
                    try:
                        inner, position = balanced(body, position)
                    except ValueError:
                        break
                    fields = designators(inner)
                    if "name" not in fields:
                        continue
                    identifier = (fields.get("id") or "").strip()
                    rows.append(
                        {
                            "id": ids.get(identifier, identifier),
                            "name": literal(fields.get("name", "")),
                            "help": literal(fields.get("help", "")),
                            "args": (fields.get("arg_count") or "0").rstrip("U"),
                            "mutating": "MUTATING" in (fields.get("flags") or ""),
                            "authority": (
                                "pin" if "FLAG_PIN" in (fields.get("flags") or "") else
                                fields.get("authority", "KFSW_AUTHORITY_IRREVERSIBLE")
                                .strip().removeprefix("KFSW_AUTHORITY_").lower()
                                if "IRREVERSIBLE" in (fields.get("flags") or "") else "-"
                            ),
                            "file": where,
                            "guard": guard_at(text, offset_in_file + position),
                        }
                    )
    return rows


def render_commands(rows):
    out = ["## Command registry", ""]
    out.append(
        "What a ground station or another node can ask this one to run over CSP. "
        "`Claim` marks a command that changes something and may only be sent by a "
        "caller that already holds the right to. "
        "`Authority` is `pin` when the first argument is the PIN of the node, and otherwise names the configured ingress policy for an irreversible effect. "
        "See [command authority](services/index.md#authority-for-irreversible-commands) "
        "for defaults, refusal telemetry and outcome reconciliation."
    )
    out.append("")
    out.append("| ID | Command | Args | Claim | Authority | What it does | Built when | Defined in |")
    out.append("| --- | --- | --- | --- | --- | --- | --- | --- |")

    def sort_key(row):
        try:
            return (0, int(row["id"]), row["name"])
        except (TypeError, ValueError):
            return (1, 0, row["name"])

    for row in sorted(rows, key=sort_key):
        gate = f"`{row['guard']}`" if row["guard"] else "always"
        out.append(
            f"| {row['id']} | `{row['name']}` | {row['args']} "
            f"| {'yes' if row['mutating'] else '-'} | {row['authority']} | {cell(row['help']) or '-'} "
            f"| {gate} | `{row['file']}` |"
        )
    out.append("")
    return "\n".join(out)


if __name__ == "__main__":
    raise SystemExit(main())
