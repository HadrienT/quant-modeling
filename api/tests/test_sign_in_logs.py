"""A sign-in's query string is written in no log and no trace; every other
request keeps its own."""

import logging

from fastapi import FastAPI
from fastapi.testclient import TestClient
from opentelemetry.instrumentation.fastapi import FastAPIInstrumentor
from opentelemetry.sdk.trace import TracerProvider
from opentelemetry.sdk.trace.export import SimpleSpanProcessor
from opentelemetry.sdk.trace.export.in_memory_span_exporter import InMemorySpanExporter
from uvicorn.logging import AccessFormatter

from api.app import logging_utils, telemetry

SIGN_IN = "/api/auth/google/callback"


def _line(path: str) -> str:
    logging_utils.configure_logging()
    lines = []

    class Keep(logging.Handler):
        def emit(self, record):
            lines.append(self.format(record))

    handler = Keep()
    handler.setFormatter(AccessFormatter("%(request_line)s %(status_code)s"))
    logger = logging.getLogger("uvicorn.access")
    level = logger.level
    logger.addHandler(handler)
    logger.setLevel(logging.INFO)
    try:
        # as uvicorn's protocols write it
        logger.info('%s - "%s %s HTTP/%s" %d', "1.2.3.4:5", "GET", path, "1.1", 302)
    finally:
        logger.removeHandler(handler)
        logger.setLevel(level)
    [line] = lines
    return line


def test_the_access_log():
    line = _line(f"{SIGN_IN}?code=abc&state=def")
    assert "abc" not in line and "def" not in line
    assert f"GET {SIGN_IN} HTTP/1.1" in line
    assert "/price?ticker=X" in _line("/price?ticker=X")


def test_the_traces(monkeypatch):
    monkeypatch.setenv("OTEL_SEMCONV_STABILITY_OPT_IN", "http")
    app = FastAPI()
    app.get(SIGN_IN)(lambda: "ok")
    app.get("/other")(lambda: "ok")
    spans, provider = InMemorySpanExporter(), TracerProvider()
    provider.add_span_processor(SimpleSpanProcessor(spans))
    FastAPIInstrumentor.instrument_app(
        app,
        tracer_provider=provider,
        server_request_hook=telemetry._without_sign_in_query,
    )
    client = TestClient(app)
    client.get(SIGN_IN, params={"code": "abc"})
    client.get("/other", params={"code": "abc"})
    held = [s.name for s in spans.get_finished_spans() if "abc" in s.to_json()]
    assert held and all("/other" in name for name in held)
