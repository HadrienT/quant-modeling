"""UTC timestamps stored as ISO 8601 strings (portfolios, trades).

Written timezone-aware (`2026-12-17T10:00:00.123456+00:00`). Records written
before #724 hold naive UTC strings (the deprecated naive-UTC clock, no
offset), the browser writes `toISOString()` (`...Z`) and the demo portfolios
`+00:00`: `parse_timestamp` reads all three as the same UTC instant, so
ordering never depends on which of them a record carries."""

from datetime import datetime, timezone

#: Sorts before every real timestamp: an empty or unreadable `created_at`.
EPOCH = datetime.min.replace(tzinfo=timezone.utc)


def utc_now_iso() -> str:
    """Now, in UTC, as an ISO 8601 string with its `+00:00` offset."""
    return datetime.now(timezone.utc).isoformat()


def parse_timestamp(stamp: str | None) -> datetime:
    """The UTC instant of a stored timestamp, naive strings read as UTC;
    EPOCH when empty or unreadable."""
    if not stamp:
        return EPOCH
    try:
        parsed = datetime.fromisoformat(stamp)
    except ValueError:
        return EPOCH
    if parsed.tzinfo is None:
        return parsed.replace(tzinfo=timezone.utc)
    return parsed.astimezone(timezone.utc)
