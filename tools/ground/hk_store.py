#!/usr/bin/env python3
"""A durable home for housekeeping that came down, so a pass outlives the console.

Two things decide the shape of this store, and both come from how housekeeping
works on the node.

A frame carries values and no names: the ground decodes it with the report
definition. So the definition is the schema, and it is stored here beside the
samples. Every sample of that report points at the definition that was in force
when it arrived, and a definition that changes gets a new row, so a sample
recorded under the old one is never decoded with the new one. A sample of
another report, or with another number of values, points at none.

Every sample carries a sequence number so that a missing one is visible. This
store never fills a gap in and never interpolates: it keeps what was heard, and
the `gap` view reports what was not. A row is one reception, not one unique
sample, because a duplicate is evidence too.
"""

import hashlib
import sqlite3
import struct
import sys

SAMPLE_HEADER = struct.Struct(">BBHIBB")
SEQUENCE_MODULUS = 1 << 16

SCHEMA = """
CREATE TABLE IF NOT EXISTS definition (
    id            INTEGER PRIMARY KEY,
    digest        TEXT    NOT NULL UNIQUE,
    document      TEXT    NOT NULL,
    first_seen_ms INTEGER NOT NULL
);

CREATE TABLE IF NOT EXISTS sample (
    id           INTEGER PRIMARY KEY,
    node         INTEGER NOT NULL,
    report       INTEGER NOT NULL,
    sequence     INTEGER NOT NULL,
    node_seconds INTEGER NOT NULL,
    clock_set    INTEGER NOT NULL,
    incomplete   INTEGER NOT NULL,
    value_count  INTEGER NOT NULL,
    received_ms  INTEGER NOT NULL,
    definition   INTEGER REFERENCES definition(id),
    frame        BLOB    NOT NULL
);

CREATE INDEX IF NOT EXISTS sample_series ON sample (node, report, id);

/*
 * What was not heard. A node answers a poll with its newest sample first and a
 * later poll can repeat samples, so the order of the rows is not the order of
 * collection. Each row is one signed step from the row before it, and the sum of
 * the steps puts it back in place. The sequence is sixteen bits, so the wrap
 * from 65535 to 0 is one step.
 *
 * A sequence that goes back while time goes on is a node that restarted. That
 * starts a new series: what was lost across a restart cannot be counted. From
 * above 32768 the way back to 0 is shorter forwards, so it looks like the wrap.
 * It is one only if that many samples fit in the time between the two, at the
 * shortest period of one second (KFSW_HK_PERIOD_FLOOR_MS). Without node time the
 * reception time stands in, and 256 more may have waited in the report's ring.
 */
DROP VIEW IF EXISTS gap;
CREATE VIEW gap AS
WITH step AS (
    SELECT id, node, report, sequence,
           COALESCE((sequence - LAG(sequence) OVER series + 98304) % 65536 - 32768, 0) AS size,
           CASE WHEN clock_set AND LAG(clock_set) OVER series
                THEN node_seconds > LAG(node_seconds) OVER series
                ELSE received_ms - LAG(received_ms) OVER series >= 2000 END AS later,
           COALESCE(sequence < LAG(sequence) OVER series, 0) AS lower,
           CASE WHEN clock_set AND LAG(clock_set) OVER series
                THEN node_seconds - LAG(node_seconds) OVER series + 1
                ELSE (received_ms - LAG(received_ms) OVER series) / 1000 + 256 END AS room
    FROM sample
    WINDOW series AS (PARTITION BY node, report ORDER BY id)
), placed AS (
    SELECT id, node, report, sequence,
           SUM((size < 0 AND later) OR (lower AND size > room)) OVER running AS restarts,
           SUM(size) OVER running AS position
    FROM step
    WINDOW running AS (PARTITION BY node, report ORDER BY id)
), heard AS (
    SELECT node, report, restarts, position, MIN(id) AS id, MIN(sequence) AS sequence
    FROM placed
    GROUP BY node, report, restarts, position
), pair AS (
    SELECT id, node, report, sequence, position,
           LEAD(sequence) OVER following AS next_sequence,
           LEAD(position) OVER following AS next_position
    FROM heard
    WINDOW following AS (PARTITION BY node, report, restarts ORDER BY position)
)
SELECT node,
       report,
       sequence AS after_sequence,
       next_sequence AS before_sequence,
       next_position - position - 1 AS missing
FROM pair
WHERE next_position - position > 1
ORDER BY id;
"""


class Store:
    """Writes what came down. Reading it back is sqlite3's job, not ours."""

    def __init__(self, path, document=None, now_ms=0):
        self.connection = sqlite3.connect(path)
        self.connection.executescript(SCHEMA)
        self.definition = None
        self.mismatched = set()
        if document:
            import yaml

            fields = yaml.safe_load(document)
            if not isinstance(fields, dict) or not isinstance(fields.get("report"), int):
                raise ValueError("the definition does not name its report")
            self.report = fields["report"]
            self.values = len(fields["entries"]) if "entries" in fields else None
            self.definition = self._definition(document, now_ms)

    def _definition_of(self, report, count):
        """The definition that decodes this sample, or None."""
        if self.definition is None or report != self.report:
            return None
        if self.values is not None and count != self.values:
            if count not in self.mismatched:
                self.mismatched.add(count)
                print(f"report {report} came with {count} values and its definition has "
                      f"{self.values}; stored without a definition", file=sys.stderr)
            return None
        return self.definition

    def _definition(self, document, now_ms):
        digest = hashlib.sha256(document.encode()).hexdigest()
        cursor = self.connection.execute(
            "SELECT id FROM definition WHERE digest = ?", (digest,)
        )
        row = cursor.fetchone()
        if row:
            return row[0]
        cursor = self.connection.execute(
            "INSERT INTO definition (digest, document, first_seen_ms) VALUES (?, ?, ?)",
            (digest, document, now_ms),
        )
        self.connection.commit()
        return cursor.lastrowid

    def record(self, node, sample, received_ms):
        """Keep one reception. Committed before returning: a pass that ends in a
        crash still leaves what it heard."""
        _version, report, sequence, seconds, count, flags = SAMPLE_HEADER.unpack_from(sample)
        self.connection.execute(
            "INSERT INTO sample (node, report, sequence, node_seconds, clock_set,"
            " incomplete, value_count, received_ms, definition, frame)"
            " VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)",
            (
                node,
                report,
                sequence,
                seconds,
                0 if flags & 2 else 1,
                1 if flags & 1 else 0,
                count,
                received_ms,
                self._definition_of(report, count),
                sample,
            ),
        )
        self.connection.commit()

    def close(self):
        self.connection.close()

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()
