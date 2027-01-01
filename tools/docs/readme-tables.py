#!/usr/bin/env python3
"""Build the large-print views from the two-column tables in README.md."""

from html import escape
from pathlib import Path
import re
from textwrap import wrap

ROOT = Path(__file__).resolve().parents[2]


def plain(cell):
    """Keep the text of links, bold labels and inline code."""
    text = re.sub(r"\[([^\]]+)\]\([^)]+\)", r"\1", cell)
    return text.replace("**", "").replace("`", "").replace(r"\|", "|").strip()


def balanced_lines(text, width):
    """Avoid a single short word on the last line without adding rows."""
    lines = wrap(text, width, break_on_hyphens=False)
    while len(lines) > 1 and len(lines[-1]) < width // 2:
        width -= 1
        shorter = wrap(text, width, break_on_hyphens=False)
        if len(shorter) > len(lines):
            break
        lines = shorter
    return lines


def render(rows):
    elements = []
    top = 0
    for i, row in enumerate(rows):
        label, detail = (plain(c) for c in re.split(r"(?<!\\)\|", row[1:-1]))
        left = wrap(label, 18, break_on_hyphens=False)
        right = balanced_lines(detail, 50)
        height = 36 * max(len(left), len(right)) + 40
        fill = "#294c69" if not i else ("#ffffff" if i % 2 else "#f0f6f8")
        elements.append(
            f'<rect y="{top}" width="1120" height="{height}" fill="{fill}"/>'
        )
        for x, lines in [(28, left), (356, right)]:
            y = top + (height - 36 * len(lines)) // 2 + 27
            weight = "bold" if x == 28 or not i else "normal"
            color = "#ffffff" if not i else ("#165d70" if x == 28 else "#243746")
            for line in lines:
                elements.append(
                    f'<text x="{x}" y="{y}" font-weight="{weight}" fill="{color}">'
                    f"{escape(line)}</text>"
                )
                y += 36
        top += height
    return "\n".join(
        [
            f'<svg xmlns="http://www.w3.org/2000/svg" width="1120" height="{top}" '
            f'viewBox="0 0 1120 {top}" font-family="Arial, Helvetica, sans-serif" font-size="27">',
            f"<title>K-FSW {escape(rows[0].split('|')[1].strip())} overview</title>",
            *elements,
            "</svg>",
            "",
        ]
    )


def tables():
    for block in (ROOT / "README.md").read_text(encoding="utf-8").split("\n\n"):
        if not block.startswith("|"):
            continue
        header, _, *rows = block.splitlines()
        match = re.search(r" · \[Large print\]\((docs/media/[a-z-]+\.svg)\)", header)
        if match:
            yield ROOT / match[1], render([header.replace(match[0], ""), *rows])


if __name__ == "__main__":
    for path, svg in tables():
        path.write_text(svg, encoding="utf-8")
        print(path.relative_to(ROOT))
