"""The end-of-day option history, from Postgres or from its Parquet files.

`options.chain_history` and `options.chain_history_iv` are data-ingest's two
largest tables. It also keeps them as files, one a ticker and a month
(~/data-ingest/docs/option-parquet.md), and `QM_OPTION_HISTORY` says which of
the two is read:

- `postgres`, the default: the tables;
- `files`: the files under the folder `QM_OPTION_FILES`.

Both give the same arrays, bit for bit. The load registries, the forwards, the
discounts and the settlements are read from Postgres either way: a file is only
used when it holds the sessions the registry says, and nothing falls back from
the files to the tables.

A failure is an `OptionHistoryError`. Its message is shown to the user, so it
names no path: the cause goes to the log.
"""

from __future__ import annotations

import logging
import math
import os
from dataclasses import dataclass, fields
from datetime import date
from pathlib import Path
from typing import TYPE_CHECKING, Iterator, Optional, Sequence, Tuple

import numpy as np

from . import db
from .logging_utils import LOGGER_NAME

if TYPE_CHECKING:
    import pyarrow as pa
    import pyarrow.compute as pc

    from .option_files import Registry

_log = logging.getLogger(LOGGER_NAME)

OPTION_HISTORY_ENV = "QM_OPTION_HISTORY"
OPTION_FILES_ENV = "QM_OPTION_FILES"
OPTION_HISTORY = ("postgres", "files")

#: Threads that decode a file. Arrow would take one a core of the machine,
#: which the API's container shares and may only use two of.
THREADS = 2


class OptionHistoryError(db.StoreUnavailable):
    """The option history cannot be read as it is configured: 503, as for the
    database, with a message that can be shown, and a cause to look at."""

    user_facing = True
    logged = True


@dataclass(frozen=True)
class Quotes:
    """The quotes of one root by date, expiry, type (calls first) and strike,
    one array a column. A missing bid or ask is NaN."""

    date: np.ndarray  # datetime64[D]
    expiry: np.ndarray  # datetime64[D]
    is_call: np.ndarray  # int64, 1 or 0
    strike: np.ndarray
    bid: np.ndarray
    ask: np.ndarray

    def __len__(self) -> int:
        return len(self.date)


def files_root() -> Optional[Path]:
    """The folder to read the history from, None when it is read from Postgres."""
    value = os.environ.get(OPTION_HISTORY_ENV, "").strip().lower() or "postgres"
    if value not in OPTION_HISTORY:
        _log.error("%s=%r", OPTION_HISTORY_ENV, value)
        raise OptionHistoryError(
            f"The option history is misconfigured on this server: "
            f"{OPTION_HISTORY_ENV} must be one of {', '.join(OPTION_HISTORY)}."
        )
    if value == "postgres":
        return None
    folder = os.environ.get(OPTION_FILES_ENV, "").strip()
    if not folder or not Path(folder).is_dir():
        _log.error("%s=%r is not a folder", OPTION_FILES_ENV, folder)
        raise OptionHistoryError(
            "The option history files are not available on this server "
            f"({OPTION_FILES_ENV})."
        )
    return Path(folder)


def file_months(
    root: Path,
    table: str,
    source: str,
    ticker: str,
    first: date,
    last: date,
    registry: Registry,
    columns: Sequence[str],
    where: Optional[pc.Expression] = None,
) -> Iterator[Tuple[str, pa.Table]]:
    """`option_files.months`, with errors that can be shown."""
    import pyarrow as pa

    from . import option_files

    pa.set_cpu_count(min(THREADS, pa.cpu_count()))
    try:
        for month in option_files.months(
            root, table, source, ticker, first, last, registry, columns, where
        ):
            yield month
            # Arrow keeps what it freed: give it back before the next month.
            pa.default_memory_pool().release_unused()
    except (
        option_files.OptionFilesError,
        OSError,
        KeyError,
        OverflowError,  # a damaged footer
        pa.ArrowException,
    ) as exc:
        _log.error("option history files: %s", exc)
        raise OptionHistoryError(
            f"The option history files of {source} {ticker} between {first} and "
            f"{last} cannot be read, or are not what the load registry "
            f"(options.{table}_loads) says."
        ) from exc


def quotes(
    source: str,
    ticker: str,
    root: str,
    start: date,
    end: date,
    max_expiry_days: int,
    max_abs_log_moneyness: float,
    closes: Sequence[Tuple[date, float]],
) -> Quotes:
    """The quotes of one root that an option strategy may look at: up to
    `max_expiry_days` calendar days ahead, within `max_abs_log_moneyness` of
    the expiry's forward, or of the index's close of the day (`closes`) when
    the expiry has no usable forward."""
    folder = files_root()
    window = (source, ticker, root, start, end, max_expiry_days)
    if folder is None:
        return _from_rows(
            db.option_history_quotes(*window, max_abs_log_moneyness, closes)
        )
    return _from_files(folder, *window, max_abs_log_moneyness, closes)


def _from_rows(rows: Sequence[tuple]) -> Quotes:
    def nan(v):
        return np.nan if v is None else float(v)

    return Quotes(
        date=np.array([q[0] for q in rows], dtype="datetime64[D]"),
        expiry=np.array([q[1] for q in rows], dtype="datetime64[D]"),
        is_call=np.array([1 if q[2] else 0 for q in rows], dtype=np.int64),
        strike=np.array([q[3] for q in rows], dtype=np.float64),
        bid=np.array([nan(q[4]) for q in rows], dtype=np.float64),
        ask=np.array([nan(q[5]) for q in rows], dtype=np.float64),
    )


def _from_files(
    folder: Path,
    source: str,
    ticker: str,
    root: str,
    start: date,
    end: date,
    max_expiry_days: int,
    band: float,
    closes: Sequence[Tuple[date, float]],
) -> Quotes:
    """What `db.option_history_quotes` selects, a month at a time. The files
    are in the order of its ORDER BY, for one root."""
    import pyarrow.compute as pc

    terms = db.option_history_terms(source, ticker, root, start, end, max_expiry_days)
    term_keys = _keys(
        np.array([t[0] for t in terms], dtype="datetime64[D]"),
        np.array([t[1] for t in terms], dtype="datetime64[D]"),
    )
    forwards = np.array([t[2] for t in terms], dtype=np.float64)
    closing = np.array([c for _, c in closes], dtype=np.float64)
    closing_days = np.array([d for d, _ in closes], dtype="datetime64[D]")
    parts = [_from_rows([])]
    months = file_months(
        folder,
        "chain_history",
        source,
        ticker,
        start,
        end,
        lambda: db.option_history_registry("chain_history", source, ticker, start, end),
        ["date", "expiry", "option_type", "strike", "bid", "ask"],
        pc.field("root") == root,
    )
    for _, rows in months:
        day, expiry = rows["date"].to_numpy(), rows["expiry"].to_numpy()
        strike = rows["strike"].to_numpy()
        # The two joins: the forward if one is usable, else the close.
        centre = _looked_up(day, closing_days, closing)
        forward = _looked_up(_keys(day, expiry), term_keys, forwards)
        centre = np.where(np.isnan(forward), centre, forward)
        near = np.flatnonzero((expiry - day).astype(np.int64) <= max_expiry_days)
        keep = near[_within(strike[near] / centre[near], band)]
        parts.append(
            Quotes(
                date=day[keep],
                expiry=expiry[keep],
                is_call=pc.equal(rows["option_type"], "call")
                .to_numpy()[keep]
                .astype(np.int64),
                strike=strike[keep],
                bid=_floats(rows["bid"])[keep],
                ask=_floats(rows["ask"])[keep],
            )
        )
    return Quotes(
        **{
            f.name: np.concatenate([getattr(p, f.name) for p in parts])
            for f in fields(Quotes)
        }
    )


def _looked_up(wanted: np.ndarray, keys: np.ndarray, values: np.ndarray) -> np.ndarray:
    """The value of each wanted key, NaN without one. `keys` are sorted."""
    if not len(keys):
        return np.full(len(wanted), np.nan)
    at = np.minimum(np.searchsorted(keys, wanted), len(keys) - 1)
    return np.where(keys[at] == wanted, values[at], np.nan)


def _keys(day: np.ndarray, expiry: np.ndarray) -> np.ndarray:
    """One integer a (date, expiry), in their order."""
    return day.astype(np.int64) * 1_000_000 + expiry.astype(np.int64)


def _floats(column: pa.ChunkedArray) -> np.ndarray:
    """A nullable column of doubles, a NULL and a NaN both as numpy's NaN."""
    values = np.array(column.to_numpy(), dtype=np.float64)
    values[np.isnan(values)] = np.nan
    return values


def _within(ratio: np.ndarray, band: float) -> np.ndarray:
    """abs(ln(ratio)) <= band as Postgres computes it. Its `ln` is the C
    library's, Python's `math.log`; numpy's own may differ in the last bit,
    which matters to a strike on the edge of the band."""
    if np.any(ratio <= 0.0):
        raise OptionHistoryError(
            "The option history holds a strike or a forward that is not positive."
        )
    distance = np.abs(np.log(ratio))
    inside = distance <= band
    for i in np.flatnonzero(np.abs(distance - band) < 1e-12):
        inside[i] = abs(math.log(ratio[i])) <= band
    return inside
