"""A made-up end-of-day option history, written both to a throwaway Postgres and
to Parquet files as data-ingest writes them (its docs/option-parquet.md), for
the tests that read it from the two places and compare."""

import json
import os
from datetime import date, datetime, timedelta, timezone

import pyarrow as pa
import pyarrow.parquet as pq
import pytest

from api.app.option_files import FORMAT

#: A throwaway Postgres, whose `options` and `prices` schemas the tests drop and
#: make again: never data-ingest's. For example
#:   docker run -d --rm -e POSTGRES_PASSWORD=x -p 127.0.0.1:55433:5432 postgres:17
#:   QM_TEST_PG_DSN="host=127.0.0.1 port=55433 user=postgres password=x" pytest
TEST_DSN_ENV = "QM_TEST_PG_DSN"
needs_postgres = pytest.mark.skipif(
    not os.getenv(TEST_DSN_ENV), reason=f"no throwaway Postgres ({TEST_DSN_ENV})"
)

EPOCH = datetime(1970, 1, 1, tzinfo=timezone.utc)
LOADED = datetime(2026, 12, 28, 3, 4, 5, 678901, tzinfo=timezone.utc)

#: The columns read here, a few others of data-ingest's tables, and their types.
SCHEMAS = {
    "chain_history": pa.schema(
        [
            ("source", pa.string()),
            ("date", pa.date32()),
            ("ticker", pa.string()),
            ("expiry", pa.date32()),
            ("root", pa.string()),
            ("option_type", pa.string()),
            ("strike", pa.float64()),
            ("bid", pa.float64()),
            ("ask", pa.float64()),
            ("volume", pa.int64()),
        ]
    ),
    "chain_history_iv": pa.schema(
        [
            ("source", pa.string()),
            ("date", pa.date32()),
            ("ticker", pa.string()),
            ("expiry", pa.date32()),
            ("root", pa.string()),
            ("option_type", pa.string()),
            ("strike", pa.float64()),
            ("ttm", pa.float64()),
            ("mid", pa.float64()),
            ("bid", pa.float64()),
            ("ask", pa.float64()),
            ("implied_vol", pa.float64()),
            ("flags", pa.int32()),
        ]
    ),
}
_SQL = {
    pa.string(): "text",
    pa.date32(): "date",
    pa.float64(): "double precision",
    pa.int64(): "bigint",
    pa.int32(): "integer",
}
KEY = ("source", "date", "ticker", "expiry", "root", "option_type", "strike")


def registry_of(rows, loaded=LOADED):
    """(source, ticker, date) -> (rows, loaded_at in microseconds)."""
    stamp = (loaded - EPOCH) // timedelta(microseconds=1)
    out = {}
    for r in rows:
        k = r["source"], r["ticker"], r["date"]
        out[k] = (out.get(k, (0,))[0] + 1, stamp)
    return out


def write_files(root, table, rows, loaded=LOADED, row_group_size=50):
    """One file a source, a ticker and a month, its sessions in the footer."""
    loads = registry_of(rows, loaded)
    parts = {}
    for r in sorted(rows, key=lambda r: tuple(r[k] for k in KEY)):
        parts.setdefault((r["source"], r["ticker"], f"{r['date']:%Y-%m}"), []).append(r)
    for (source, ticker, month), kept in parts.items():
        said = {
            "format": FORMAT,
            "sessions": {
                d.isoformat(): list(counted)
                for (s, t, d), counted in loads.items()
                if (s, t, f"{d:%Y-%m}") == (source, ticker, month)
            },
        }
        path = root / table / source / ticker / f"{month}.parquet"
        path.parent.mkdir(parents=True, exist_ok=True)
        schema = SCHEMAS[table].with_metadata(
            {b"data_ingest.copied_from": json.dumps(said).encode()}
        )
        pq.write_table(
            pa.Table.from_pylist(kept, schema=schema),
            path,
            compression="zstd",
            row_group_size=row_group_size,
            write_page_checksum=True,
        )


def fill_postgres(conn, table, rows, loaded=LOADED):
    schema = SCHEMAS[table]
    columns = ", ".join(f"{f.name} {_SQL[f.type]}" for f in schema)
    conn.execute(
        f"CREATE TABLE options.{table} ({columns}, PRIMARY KEY ({', '.join(KEY)}))"
    )
    with (
        conn.cursor() as cur,
        cur.copy(f"COPY options.{table} ({', '.join(schema.names)}) FROM STDIN") as c,
    ):
        for r in rows:
            c.write_row([r[n] for n in schema.names])
    conn.execute(
        f"CREATE TABLE options.{table}_loads (source text, ticker text, date date, "
        "row_count integer, loaded_at timestamptz, valuation_time timestamptz, "
        "method_version integer, PRIMARY KEY (source, ticker, date))"
    )
    for (source, ticker, day), (count, _) in registry_of(rows, loaded).items():
        conn.execute(
            f"INSERT INTO options.{table}_loads VALUES (%s, %s, %s, %s, %s, %s, 9)",
            (source, ticker, day, count, loaded, datetime(*day.timetuple()[:3], 21)),
        )


def fill_expiries(conn, terms):
    """A rejected expiry's status is "rejected:<reason>"."""
    conn.execute(
        "CREATE TABLE options.chain_history_iv_expiries (source text, ticker text, "
        "root text, date date, expiry date, ttm double precision, "
        "forward double precision, discount double precision, status text, rejection_reason text, "
        "parity_forward double precision, "
        "PRIMARY KEY (source, date, ticker, expiry, root))"
    )
    with conn.cursor() as cur:
        cur.executemany(
            "INSERT INTO options.chain_history_iv_expiries (source, ticker, root, "
            "date, expiry, forward, discount, status, rejection_reason, ttm, parity_forward) "
            "VALUES (%s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s)",
            [
                (*t[:7], status, reason or None, (t[4] - t[3]).days / 365.0, None)
                for t in terms
                for status, _, reason in [t[7].partition(":")]
            ],
        )


@pytest.fixture
def postgres(monkeypatch):
    """A connection to the throwaway database, which `api.app.db` reads too."""
    import psycopg

    from api.app import db

    dsn = os.environ[TEST_DSN_ENV]
    with psycopg.connect(dsn, autocommit=True) as conn:
        loaded = conn.execute("SELECT to_regclass('macro.fred_series')").fetchone()
        assert loaded == (None,), f"{TEST_DSN_ENV} is data-ingest's database"
        conn.execute("SET timezone = 'UTC'")
        for schema in ("options", "prices"):
            conn.execute(f"DROP SCHEMA IF EXISTS {schema} CASCADE")
            conn.execute(f"CREATE SCHEMA {schema}")
        db.close_pool()
        monkeypatch.setattr(db, "_dsn", lambda: dsn)
        yield conn
        db.close_pool()
