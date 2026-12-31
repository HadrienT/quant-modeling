"""Sign in with Google — OpenID Connect authorization-code flow with PKCE.

The API is the OAuth client (confidential: it holds GOOGLE_CLIENT_SECRET), the
browser only navigates:

    /api/auth/google/login     -> 302 to Google, sets a short-lived state cookie
    /api/auth/google/callback  -> Google redirects back with ?code&state; we
                                  exchange the code, verify the ID token, then
                                  redirect to the SPA with our own JWT.

`requests` talks to Google, PyJWT verifies the ID token against Google's published keys.

Google accounts are stored as `google:<sub>` — `sub` is Google's stable account
id (an email can change or be recycled). Password usernames cannot contain ':'
(see auth.register_user), so a password account can never collide with, or
pre-claim, a Google one.
"""

from __future__ import annotations

import base64
import hashlib
import os
import re
import secrets
import time
from dataclasses import dataclass
from datetime import datetime, timedelta, timezone
from typing import Any, Optional
from urllib.parse import urlencode

import jwt
import requests
from fastapi import HTTPException

from .auth import JWT_ALGORITHM, JWT_SECRET

AUTH_URL = "https://accounts.google.com/o/oauth2/v2/auth"
TOKEN_URL = "https://oauth2.googleapis.com/token"
JWKS_URL = "https://www.googleapis.com/oauth2/v3/certs"
ISSUERS = ("https://accounts.google.com", "accounts.google.com")

STATE_COOKIE = "qm_oauth_state"
STATE_TTL_S = 600
_HTTP_TIMEOUT_S = 8
_JWKS_TTL_S = 3600
#: How far Google's clock may be from ours when it dates a token.
_CLOCK_SKEW_S = 10


@dataclass(frozen=True)
class GoogleProfile:
    sub: str
    email: str


def _client_id() -> str:
    return os.getenv("GOOGLE_CLIENT_ID", "").strip()


def _client_secret() -> str:
    return os.getenv("GOOGLE_CLIENT_SECRET", "").strip()


def is_enabled() -> bool:
    return bool(_client_id() and _client_secret())


def public_url() -> str:
    """Origin users reach the app on; Google must be told the same one."""
    return os.getenv("QM_PUBLIC_URL", "http://localhost:5180").rstrip("/")


def redirect_uri() -> str:
    return f"{public_url()}/api/auth/google/callback"


def cookie_secure() -> bool:
    return public_url().startswith("https://")


def _require_enabled() -> None:
    if not is_enabled():
        raise HTTPException(status_code=404, detail="Google sign-in is not configured")


# ── State cookie (CSRF + PKCE verifier + nonce, signed, 10 min) ──────────────


def _pkce_challenge(verifier: str) -> str:
    digest = hashlib.sha256(verifier.encode()).digest()
    return base64.urlsafe_b64encode(digest).rstrip(b"=").decode()


def safe_next(path: Optional[str]) -> str:
    """The page to come back to after sign-in, or "/" for anything that is not
    plainly a path of this app: the value comes from a query string, and an
    unchecked one would make the callback an open redirect."""
    if (
        not path
        or len(path) > 512
        or not path.startswith("/")
        or path.startswith("//")
        or path.startswith("/api/")
        or any(c in path for c in "\\#")
        or any(ord(c) < 0x20 or ord(c) == 0x7F for c in path)
    ):
        return "/"
    return path


def safe_flow(flow: Optional[str]) -> str:
    """The value the page made up for this sign-in, or "" for anything else
    than a plain identifier. It comes back beside our token, so that the page
    takes the token of a sign-in it started and no other."""
    return flow if flow and re.fullmatch(r"[A-Za-z0-9_-]{16,64}", flow) else ""


def flow_of(state_cookie: Optional[str]) -> str:
    try:
        return safe_flow(_read_state_cookie(state_cookie).get("flow"))
    except HTTPException:
        return ""


def return_path(state_cookie: Optional[str]) -> str:
    """Where the callback sends the visitor: the page recorded in the state
    cookie at /login, "/" when the cookie is missing or no longer valid."""
    try:
        return safe_next(_read_state_cookie(state_cookie).get("next"))
    except HTTPException:
        return "/"


def start_login(
    next_path: Optional[str] = None, flow: Optional[str] = None
) -> tuple[str, str]:
    """Return (google_authorization_url, signed_state_cookie_value)."""
    _require_enabled()
    state = secrets.token_urlsafe(24)
    verifier = secrets.token_urlsafe(48)
    nonce = secrets.token_urlsafe(16)
    cookie = jwt.encode(
        {
            "typ": "oauth_state",
            "state": state,
            "verifier": verifier,
            "nonce": nonce,
            "next": safe_next(next_path),
            "flow": safe_flow(flow),
            "exp": datetime.now(timezone.utc) + timedelta(seconds=STATE_TTL_S),
        },
        JWT_SECRET,
        algorithm=JWT_ALGORITHM,
    )
    url = (
        AUTH_URL
        + "?"
        + urlencode(
            {
                "client_id": _client_id(),
                "redirect_uri": redirect_uri(),
                "response_type": "code",
                "scope": "openid email",
                "state": state,
                "nonce": nonce,
                "code_challenge": _pkce_challenge(verifier),
                "code_challenge_method": "S256",
                "prompt": "select_account",
            }
        )
    )
    return url, cookie


def _read_state_cookie(cookie: Optional[str]) -> dict[str, Any]:
    if not cookie:
        raise HTTPException(status_code=400, detail="Missing OAuth state")
    try:
        claims = jwt.decode(cookie, JWT_SECRET, algorithms=[JWT_ALGORITHM])
    except jwt.PyJWTError as exc:
        raise HTTPException(
            status_code=400, detail="Invalid or expired OAuth state"
        ) from exc
    if claims.get("typ") != "oauth_state":
        raise HTTPException(status_code=400, detail="Invalid OAuth state")
    return claims


# ── Google round-trip ────────────────────────────────────────────────────────

_jwks_cache: tuple[float, dict[str, Any]] = (0.0, {})


def _google_keys(force: bool = False) -> dict[str, Any]:
    global _jwks_cache
    fetched_at, keys = _jwks_cache
    if force or not keys or time.monotonic() - fetched_at > _JWKS_TTL_S:
        resp = requests.get(JWKS_URL, timeout=_HTTP_TIMEOUT_S)
        resp.raise_for_status()
        keys = resp.json()
        _jwks_cache = (time.monotonic(), keys)
    return keys


def _exchange_code(code: str, verifier: str) -> dict[str, Any]:
    try:
        resp = requests.post(
            TOKEN_URL,
            data={
                "code": code,
                "client_id": _client_id(),
                "client_secret": _client_secret(),
                "redirect_uri": redirect_uri(),
                "grant_type": "authorization_code",
                "code_verifier": verifier,
            },
            timeout=_HTTP_TIMEOUT_S,
        )
    except requests.RequestException as exc:
        raise HTTPException(status_code=502, detail="Could not reach Google") from exc
    if resp.status_code != 200:
        raise HTTPException(status_code=400, detail="Google rejected the sign-in code")
    return resp.json()


def _check_at_hash(claims: dict[str, Any], access_token: Optional[str]) -> None:
    """The ID token names the access token it came with, when it carries
    `at_hash` (OpenID Connect Core 1.0, §3.1.3.6): the left half of its
    SHA-256, base64url without padding."""
    if "at_hash" not in claims:
        return
    digest = hashlib.sha256((access_token or "").encode()).digest()[:16]
    expected = base64.urlsafe_b64encode(digest).rstrip(b"=").decode()
    if not secrets.compare_digest(str(claims["at_hash"]).encode(), expected.encode()):
        raise jwt.InvalidTokenError("at_hash does not match the access token")


def _verify_id_token(tokens: dict[str, Any], nonce: str) -> GoogleProfile:
    id_token = tokens.get("id_token")
    if not id_token:
        raise HTTPException(status_code=400, detail="Google returned no ID token")

    def _decode(keys: dict[str, Any]) -> dict[str, Any]:
        kid = jwt.get_unverified_header(id_token).get("kid")
        try:
            key = jwt.PyJWKSet.from_dict(keys)[kid]
        except KeyError as exc:
            raise jwt.InvalidKeyError("no such key") from exc
        # The issuer has two valid spellings: checked below.
        claims = jwt.decode(
            id_token,
            key,
            algorithms=["RS256"],
            audience=_client_id(),
            leeway=_CLOCK_SKEW_S,
            # a clock ahead of ours is no reason to refuse a sign-in: `exp` and
            # the nonce bound the token's life
            options={"require": ["exp", "iat", "aud", "sub"], "verify_iat": False},
        )
        _check_at_hash(claims, tokens.get("access_token"))
        return claims

    try:
        try:
            claims = _decode(_google_keys())
        except jwt.PyJWTError:
            # Google rotates its keys: retry once against a fresh set.
            claims = _decode(_google_keys(force=True))
    except (jwt.PyJWTError, requests.RequestException) as exc:
        raise HTTPException(status_code=400, detail="Invalid Google ID token") from exc

    if claims.get("iss") not in ISSUERS or claims.get("nonce") != nonce:
        raise HTTPException(status_code=400, detail="Invalid Google ID token")
    sub = claims.get("sub")
    email = claims.get("email", "")
    if not sub or not email or claims.get("email_verified") is not True:
        raise HTTPException(
            status_code=400, detail="Google account has no verified email"
        )
    return GoogleProfile(sub=str(sub), email=str(email).lower())


def complete_login(
    *, code: str, state: str, state_cookie: Optional[str]
) -> GoogleProfile:
    """Validate the callback and return the verified Google identity."""
    _require_enabled()
    claims = _read_state_cookie(state_cookie)
    if not secrets.compare_digest(str(claims.get("state", "")), state):
        raise HTTPException(status_code=400, detail="OAuth state mismatch")
    tokens = _exchange_code(code, claims["verifier"])
    return _verify_id_token(tokens, claims["nonce"])
