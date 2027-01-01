import json
import logging
import logging.handlers
import os
from pathlib import Path

from .request_context import current_trace_id

LOGGER_NAME = "quantmodeling.api"
LOG_RETENTION_DAYS = 30
#: Routes whose query string is written in no log and no trace: a sign-in's
#: values. nginx.conf.template does the same.
SIGN_IN_PATHS = "/api/auth/google/"


def without_sign_in_query(record: logging.LogRecord) -> bool:
    """A filter of uvicorn's access log, whose arguments are the client, the
    method, the path with its query, the HTTP version and the status."""
    args = record.args
    if isinstance(args, tuple) and len(args) == 5:
        path = str(args[2])
        if path.startswith(SIGN_IN_PATHS):
            record.args = (*args[:2], path.partition("?")[0], *args[3:])
    return True


class JsonFormatter(logging.Formatter):
    _standard = {
        "args",
        "asctime",
        "created",
        "exc_info",
        "exc_text",
        "filename",
        "funcName",
        "levelname",
        "levelno",
        "lineno",
        "module",
        "msecs",
        "message",
        "msg",
        "name",
        "pathname",
        "process",
        "processName",
        "relativeCreated",
        "stack_info",
        "thread",
        "threadName",
    }

    @staticmethod
    def _round_floats(value):
        if isinstance(value, float):
            return round(value, 3)
        if isinstance(value, dict):
            return {key: JsonFormatter._round_floats(val) for key, val in value.items()}
        if isinstance(value, (list, tuple)):
            return [JsonFormatter._round_floats(val) for val in value]
        return value

    def format(self, record: logging.LogRecord) -> str:
        extras = {
            key: value
            for key, value in record.__dict__.items()
            if key not in self._standard
        }
        payload = {
            "level": record.levelname,
            "logger": record.name,
            "message": record.getMessage(),
            "time": self.formatTime(record, "%Y-%m-%dT%H:%M:%S"),
        }
        # The active trace (blueprint WP 18d): in Loki, a log line then links
        # to its trace in Tempo, and a trace finds its log lines.
        trace_id = current_trace_id()
        if trace_id:
            payload["trace_id"] = trace_id
        if extras:
            payload["extra"] = self._round_floats(extras)
        if record.exc_info:
            payload["exception"] = self.formatException(record.exc_info)
        return json.dumps(payload, ensure_ascii=True)


def configure_logging() -> logging.Logger:
    log_dir = Path(os.getenv("LOG_DIR", "/tmp/quantmodeling"))
    log_dir.mkdir(parents=True, exist_ok=True)
    log_path = log_dir / "api.jsonl"

    # Rotated at midnight, 30 days kept: the retention the privacy policy
    # announces (the same as Loki's), instead of a file that never shrinks.
    handler = logging.handlers.TimedRotatingFileHandler(
        log_path, when="midnight", backupCount=LOG_RETENTION_DAYS, encoding="utf-8"
    )
    handler.setFormatter(JsonFormatter())

    api_logger = logging.getLogger(LOGGER_NAME)
    api_logger.setLevel(logging.INFO)
    # A second setup (tests, reloads) replaces the handlers: close the old
    # ones, or their log file stays open (a ResourceWarning, #724).
    for old in api_logger.handlers:
        old.close()
    api_logger.handlers.clear()
    api_logger.addHandler(handler)

    # Also log to stdout so docker-compose shows the output
    console = logging.StreamHandler()
    console.setFormatter(JsonFormatter())
    api_logger.addHandler(console)

    api_logger.propagate = False
    # once: adding the same filter again does nothing
    logging.getLogger("uvicorn.access").addFilter(without_sign_in_query)
    return api_logger


def get_logger() -> logging.Logger:
    return logging.getLogger(LOGGER_NAME)
