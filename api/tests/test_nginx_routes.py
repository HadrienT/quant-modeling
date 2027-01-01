"""Every API route is reachable through the production nginx.

nginx (web/nginx.conf.template) forwards only a few path prefixes to the API;
a route outside them works in tests (which call the API directly) and 404s on
the live site. The forwarded prefixes are read from the template itself, so
this test follows it.

The reverse for the pages: none may fall under the rules that drop scanners
(`return 444`), or opening its address fails (the admin panel did)."""

import os
import re
from pathlib import Path

os.environ.setdefault("JWT_SECRET", "test-only-secret-not-for-deployment")

from fastapi.routing import APIRoute, iter_route_contexts  # noqa: E402

from app.logging_utils import SIGN_IN_PATHS  # noqa: E402
from app.main import app  # noqa: E402

NGINX = Path(__file__).resolve().parents[2] / "web/nginx.conf.template"
ROUTER = Path(__file__).resolve().parents[2] / "web/src/app/router.tsx"
#: FastAPI's own documentation routes, not served in production on purpose.
NOT_PUBLIC = {"/openapi.json", "/docs", "/docs/oauth2-redirect", "/redoc"}


def forwarded() -> list:
    """One regex per nginx location that proxies to the API."""
    text = NGINX.read_text(encoding="utf-8")
    out = []
    # A block ends at a line holding only "}" (the body has "${API_URL}").
    for m in re.finditer(r"location\s+(=|~\*?|)\s*(\S+)\s*\{(.*?)\n\s*\}", text, re.S):
        kind, path, body = m.groups()
        if "${API_URL}" not in body:
            continue
        if kind == "=":
            out.append(re.compile(re.escape(path) + "$"))
        elif kind.startswith("~"):
            out.append(re.compile(path))
        else:
            out.append(re.compile(re.escape(path)))
    return out


def test_nginx_forwards_something():
    assert len(forwarded()) >= 2


def test_every_api_route_is_forwarded_by_nginx():
    rules = forwarded()
    # app.routes holds an included router as one entry: walk into it
    routes = [
        r
        for r in iter_route_contexts(app.routes)
        if isinstance(r.original_route, APIRoute)
    ]
    assert len(routes) > 50
    missing = [
        r.path
        for r in routes
        if r.path not in NOT_PUBLIC and not any(rule.match(r.path) for rule in rules)
    ]
    assert not missing, (
        f"not forwarded by web/nginx.conf.template: {missing} -- "
        "put them under /api/, /market/ or /price/"
    )


def test_the_sign_in_block_logs_no_query():
    text = NGINX.read_text(encoding="utf-8")
    [block] = re.findall(rf"location {SIGN_IN_PATHS} \{{(.*?)\n    \}}", text, re.S)
    assert re.search(r"access_log\s+\S+ no_query;", block)
    assert re.search(r"error_log\s+\S+ crit;", block)
    [line] = re.findall(r"log_format no_query (.*?);", text, re.S)
    assert "$uri" in line
    for name in (
        "$request ",
        '$request"',
        "$args",
        "$query",
        "$request_uri",
        "referer",
    ):
        assert name not in line


def test_no_page_is_dropped_as_a_scanner():
    blocked = [
        re.compile(path, re.I if kind == "~*" else 0)
        for kind, path in re.findall(
            r"location\s+(~\*?)\s*(\S+)\s*\{\s*return 444;",
            NGINX.read_text(encoding="utf-8"),
        )
    ]
    assert len(blocked) >= 2
    assert any(rule.search("/wp-admin") for rule in blocked)
    pages = re.findall(r'\bpath: "(/[^"]*)"', ROUTER.read_text(encoding="utf-8"))
    assert "/admin" in pages
    dropped = [p for p in pages if any(rule.search(p) for rule in blocked)]
    assert not dropped, f"web/nginx.conf.template closes the connection on {dropped}"
