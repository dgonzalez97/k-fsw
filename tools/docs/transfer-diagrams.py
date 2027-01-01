#!/usr/bin/env python3
"""Draw two-party transfers as SVG for Markdown, Doxygen and the PDF."""

from html import escape
from pathlib import Path

MEDIA = Path(__file__).resolve().parents[2] / "docs" / "media"

# Each row starts with the direction on the wire. A cross marks a lost packet.
TRANSFERS = {
    "rdp": [
        "> Connect",
        "< Confirm",
        "> PUT metadata · seq N",
        "< ACK N",
        "x DATA · seq N+1",
        "> Retry DATA · seq N+1",
        "< ACK N+1",
        "< Result and file CRC",
        "> Close",
    ],
    "ftp-put": [
        "> PUT · path, size, CRC32, resume",
        "< PUT_READY · starting offset",
        "> DATA · starting offset",
        "> DATA · next offset",
        "< PUT_RESULT · after sync, verification and rename",
    ],
    "ftp-get": [
        "> GET · path, bytes held, resume",
        "< GET_INFO · size, CRC32, starting offset",
        "< DATA · starting offset",
        "< DATA · next offset",
        "< GET_RESULT",
    ],
}


def sequence(name, messages):
    bottom = 60 + 56 * len(messages)
    out = [
        f'<svg xmlns="http://www.w3.org/2000/svg" width="720" height="{bottom + 12}" '
        f'viewBox="0 0 720 {bottom + 12}" font-family="Arial, Helvetica, sans-serif" '
        'font-size="19" text-anchor="middle">',
        f"<title>{name.upper()} transfer between FTP client and server</title>",
        '<rect width="100%" height="100%" rx="12" fill="#f3f7f9"/>',
    ]
    for x, label, color in [
        (95, "FTP client", "#294c69"),
        (625, "FTP server", "#126778"),
    ]:
        out.extend(
            [
                f'<path d="M{x} 54 V{bottom}" stroke="#819bad" stroke-width="2" stroke-dasharray="5 5"/>',
                f'<rect x="{x - 79}" y="12" width="158" height="42" rx="8" fill="{color}"/>',
                f'<text x="{x}" y="40" font-weight="bold" fill="#fff">{label}</text>',
            ]
        )
    for index, row in enumerate(messages):
        direction, label = row.split(" ", 1)
        y = 99 + 56 * index
        if direction == "x":
            out.extend(
                [
                    f'<text x="310" y="{y - 10}" fill="#9b341c">{escape(label)}</text>',
                    f'<path d="M95 {y} H515 m0 -8 l16 16 m-16 0 l16 -16" stroke="#ad381d" stroke-width="3"/>',
                    f'<text x="564" y="{y + 6}" fill="#9b341c" font-weight="bold">Lost</text>',
                ]
            )
            continue
        start, end, back, color = (
            (95, 625, -15, "#294c69") if direction == ">" else (625, 95, 15, "#126778")
        )
        out.extend(
            [
                f'<text x="360" y="{y - 10}" fill="#243746">{escape(label)}</text>',
                f'<path d="M{start} {y} H{end + back}" stroke="{color}" stroke-width="2.5"/>',
                f'<path d="M{end} {y} l{back} -7 v14 Z" fill="{color}"/>',
            ]
        )
    return "\n".join([*out, "</svg>", ""])


if __name__ == "__main__":
    for key, rows in TRANSFERS.items():
        (MEDIA / f"{key}.svg").write_text(sequence(key, rows), encoding="utf-8")
