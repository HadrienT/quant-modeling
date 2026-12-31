"""Lightweight JWT auth — blueprint WP 04.

Users live in the pluggable Storage backend (local JSON by default, no GCP
needed). JWT_SECRET has no default: the app refuses to start without a real one
(a default secret is worse than a missing one — it goes unnoticed).
"""

import asyncio
import contextvars
import os
import threading
import time
from collections import deque
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timedelta, timezone
from typing import Callable, Deque, Dict, Literal, Optional, TypeVar

import bcrypt
import jwt
from fastapi import Depends, Header, HTTPException
from pydantic import BaseModel

from .audit.emit import emit
from .audit.payloads import AuthEventPayload, AuthOutcome
from .request_context import current_ip_hash
from .storage import get_storage

# ── Config (fail fast) ───────────────────────────────────────────────────────

JWT_SECRET = os.getenv("JWT_SECRET", "")
if not JWT_SECRET or JWT_SECRET == "change-me-in-production" or len(JWT_SECRET) < 16:
    raise RuntimeError(
        "JWT_SECRET is unset, too short (<16 chars), or still the placeholder. "
        "Set a strong random value before starting the API (blueprint WP 04)."
    )

JWT_ALGORITHM = "HS256"
JWT_EXPIRE_HOURS = int(os.getenv("JWT_EXPIRE_HOURS", "72"))
MIN_PASSWORD_LEN = int(os.getenv("QM_MIN_PASSWORD_LEN", "8"))
_USERS_KEY = "auth/users"

MAX_USERNAME_LEN = 64
#: Of a name that signs in: an account may be older than MAX_USERNAME_LEN.
MAX_SIGN_IN_NAME_LEN = 1024
#: What bcrypt reads of a password; it refuses a longer one.
MAX_PASSWORD_BYTES = 72


class _SlidingLimit:
    """At most `limit` hits per key over the last `window_s` seconds, in this
    process. A key without a recent hit is forgotten."""

    def __init__(self, limit: int, window_s: float):
        self.limit = limit
        self.window_s = window_s
        self._hits: Dict[str, Deque[float]] = {}
        self._lock = threading.Lock()
        self._swept = time.monotonic()

    def hit(self, key: str) -> bool:
        """Count one hit; False, counting nothing, when there is none left."""
        now = time.monotonic()
        with self._lock:
            if now - self._swept > self.window_s:
                self._swept = now
                for k in [
                    k for k, q in self._hits.items() if now - q[-1] > self.window_s
                ]:
                    del self._hits[k]
            q = self._hits.get(key)
            while q and now - q[0] > self.window_s:
                q.popleft()
            if q and len(q) >= self.limit:
                return False
            if q is None:
                q = self._hits[key] = deque()
            q.append(now)
            return True

    def reset(self) -> None:
        with self._lock:
            self._hits.clear()


# In-process rate limits (WP 04 server tasks). Sign-ins count per account and
# address, so that failures from one address do not shut the owner out, then
# per address over all accounts, then per account over all addresses.
_LOGIN_PER_PAIR = _SlidingLimit(10, 300)
_LOGIN_PER_ADDRESS = _SlidingLimit(50, 300)
_LOGIN_PER_ACCOUNT = _SlidingLimit(200, 300)
_REGISTER_PER_ADDRESS = _SlidingLimit(
    int(os.getenv("QM_REGISTER_PER_HOUR") or 10), 3600
)


def reset_rate_limits() -> None:
    for limit in (
        _LOGIN_PER_PAIR,
        _LOGIN_PER_ADDRESS,
        _LOGIN_PER_ACCOUNT,
        _REGISTER_PER_ADDRESS,
    ):
        limit.reset()


# bcrypt costs a quarter of a second of CPU on purpose. It runs on threads of
# its own: neither the event loop nor the pool the other routes share waits.
_HASHING = ThreadPoolExecutor(max_workers=2, thread_name_prefix="auth")
T = TypeVar("T")


async def off_loop(func: Callable[..., T], *args) -> T:
    """`func(*args)` on the authentication threads, with the request's context
    (the audit events read it)."""
    context = contextvars.copy_context()
    return await asyncio.get_running_loop().run_in_executor(
        _HASHING, lambda: context.run(func, *args)
    )


def _hash_password(password: str) -> str:
    return bcrypt.hashpw(password.encode(), bcrypt.gensalt()).decode()


def _verify_password(password: str, hashed: str) -> bool:
    return bcrypt.checkpw(password.encode(), hashed.encode())


# ── Models ───────────────────────────────────────────────────────────────────


class UserRecord(BaseModel):
    username: str
    hashed_password: str  # "" for accounts created through Google
    created_at: str = ""
    email: str = ""  # only set for Google accounts


class AuthRequest(BaseModel):
    username: str
    password: str


class AuthResponse(BaseModel):
    token: str
    username: str


class UserInfo(BaseModel):
    username: str
    email: Optional[str] = None
    provider: Literal["password", "google"] = "password"
    created_at: Optional[str] = None  # ISO 8601, absent for very old accounts
    is_admin: bool = False  # named in QM_ADMIN_USERS: the front shows the admin panel


# ── User store ───────────────────────────────────────────────────────────────


#: Held from the read of the store to its write: the callers are on threads.
_USERS_LOCK = threading.RLock()


def _load_users() -> dict[str, UserRecord]:
    raw = get_storage().read_json(_USERS_KEY) or {}
    return {k: UserRecord(**v) for k, v in raw.items()}


def _save_users(users: dict[str, UserRecord]) -> None:
    get_storage().write_json(_USERS_KEY, {k: v.model_dump() for k, v in users.items()})


# ── Token helpers ────────────────────────────────────────────────────────────


def _create_token(username: str) -> str:
    now = datetime.now(timezone.utc)
    expire = now + timedelta(hours=JWT_EXPIRE_HOURS)
    return jwt.encode(
        {"sub": username, "iat": now, "exp": expire},
        JWT_SECRET,
        algorithm=JWT_ALGORITHM,
    )


def _decode_claims(token: str) -> Optional[dict]:
    try:
        return jwt.decode(
            token,
            JWT_SECRET,
            algorithms=[JWT_ALGORITHM],
            # `iat` is ours, compared with the account in _token_matches_account
            options={"require": ["exp", "sub"], "verify_iat": False},
        )
    except jwt.PyJWTError:
        return None


def _token_matches_account(claims: dict) -> bool:
    """A JWT is stateless: without this check, a token would outlive the
    deletion of its account, and would even open a new account registered
    later under the same name. The account must exist, and must not be younger
    than the token (`iat`; tokens issued before `iat` was added carry none)."""
    user = _load_users().get(claims.get("sub", ""))
    if user is None:
        return False
    iat = claims.get("iat")
    if iat is None or not user.created_at:
        return True
    created = datetime.fromisoformat(user.created_at).timestamp()
    return int(iat) >= int(created)


def _too_many(username: str) -> HTTPException:
    emit(
        "auth.rate_limited",
        AuthEventPayload(outcome=AuthOutcome.RATE_LIMITED, ip_hash=current_ip_hash()),
        username=username,
    )
    return HTTPException(status_code=429, detail="Too many attempts. Try again later.")


def _rate_limit(username: str) -> None:
    address = current_ip_hash() or "unknown"
    # The address first: past its limit, a new name leaves no key behind.
    if not (
        _LOGIN_PER_ADDRESS.hit(address)
        and _LOGIN_PER_PAIR.hit(f"{address} {username}")
        and _LOGIN_PER_ACCOUNT.hit(username)
    ):
        raise _too_many(username)


# ── Public helpers / dependencies ────────────────────────────────────────────


def register_user(username: str, password: str) -> AuthResponse:
    username = username.strip().lower()
    if len(username) < 2:
        raise HTTPException(status_code=400, detail="Username too short")
    if len(username) > MAX_USERNAME_LEN:
        raise HTTPException(
            status_code=400,
            detail=f"Username must be at most {MAX_USERNAME_LEN} characters",
        )
    if ":" in username:
        # ':' namespaces provider accounts ("google:<sub>"): a password user must
        # never be able to claim one.
        raise HTTPException(status_code=400, detail="Username cannot contain ':'")
    if len(password) < MIN_PASSWORD_LEN:
        raise HTTPException(
            status_code=400,
            detail=f"Password must be at least {MIN_PASSWORD_LEN} characters",
        )

    if len(password.encode()) > MAX_PASSWORD_BYTES:
        raise HTTPException(
            status_code=400,
            detail=f"Password must be at most {MAX_PASSWORD_BYTES} bytes",
        )
    # A name of QM_ADMIN_USERS belongs to the account that exists when it is
    # listed there: it is not open to registration.
    # Every attempt counts, a name already taken included.
    if not _REGISTER_PER_ADDRESS.hit(current_ip_hash() or "unknown"):
        raise _too_many(username)
    taken = HTTPException(status_code=409, detail="Username already taken")
    if username in {name.lower() for name in _admin_users()}:
        raise taken
    if username in _load_users():
        raise taken

    hashed = _hash_password(password)
    with _USERS_LOCK:
        users = _load_users()
        if username in users:
            raise taken
        users[username] = UserRecord(
            username=username,
            hashed_password=hashed,
            created_at=datetime.now(timezone.utc).isoformat(),
        )
        _save_users(users)
    emit(
        "auth.register",
        AuthEventPayload(outcome=AuthOutcome.REGISTER, ip_hash=current_ip_hash()),
        username=username,
    )
    return AuthResponse(token=_create_token(username), username=username)


def login_user(username: str, password: str) -> AuthResponse:
    username = username.strip().lower()
    if (
        len(username) > MAX_SIGN_IN_NAME_LEN
        or len(password.encode()) > MAX_PASSWORD_BYTES
    ):
        # No account has either: nothing to look up, to count or to record.
        raise HTTPException(status_code=401, detail="Invalid credentials")
    _rate_limit(username)
    user = _load_users().get(username)
    if (
        user is None
        or not user.hashed_password  # Google account: no password to check
        or not _verify_password(password, user.hashed_password)
    ):
        emit(
            "auth.login_failed",
            AuthEventPayload(
                outcome=AuthOutcome.LOGIN_FAILED, ip_hash=current_ip_hash()
            ),
            username=username,
        )
        raise HTTPException(status_code=401, detail="Invalid credentials")
    emit(
        "auth.login_ok",
        AuthEventPayload(outcome=AuthOutcome.LOGIN_OK, ip_hash=current_ip_hash()),
        username=username,
    )
    return AuthResponse(token=_create_token(username), username=username)


def login_google(sub: str, email: str) -> AuthResponse:
    """Find or create the account for a verified Google identity, issue a JWT."""
    username = f"google:{sub}"
    with _USERS_LOCK:
        users = _load_users()
        user = users.get(username)
        created = user is None
        if user is None:
            users[username] = UserRecord(
                username=username,
                hashed_password="",
                created_at=datetime.now(timezone.utc).isoformat(),
                email=email,
            )
            _save_users(users)
        elif user.email != email:
            user.email = email  # keep the display email current
            _save_users(users)
    emit(
        "auth.register" if created else "auth.login_ok",
        AuthEventPayload(
            outcome=AuthOutcome.REGISTER if created else AuthOutcome.LOGIN_OK,
            ip_hash=current_ip_hash(),
        ),
        username=username,
    )
    return AuthResponse(token=_create_token(username), username=username)


def user_info(username: str) -> UserInfo:
    user = _load_users().get(username)
    if user is None:
        return UserInfo(username=username, is_admin=username in _admin_users())
    return UserInfo(
        username=username,
        is_admin=username in _admin_users(),
        email=user.email or None,
        provider="google" if username.startswith("google:") else "password",
        created_at=user.created_at or None,
    )


def forget_user(username: str) -> bool:
    """Remove the account record. Its data (portfolios) is the caller's to
    delete first — see `account.delete_account`."""
    with _USERS_LOCK:
        users = _load_users()
        if users.pop(username, None) is None:
            return False
        _save_users(users)
    emit(
        "auth.account_deleted",
        AuthEventPayload(
            outcome=AuthOutcome.ACCOUNT_DELETED, ip_hash=current_ip_hash()
        ),
        username=username,
    )
    return True


def _bearer_claims(authorization: Optional[str]) -> Optional[dict]:
    if not authorization:
        return None
    parts = authorization.split()
    if len(parts) != 2 or parts[0].lower() != "bearer":
        return None
    return _decode_claims(parts[1])


def decode_bearer_token(authorization: Optional[str]) -> Optional[str]:
    """Shared by the `optional_user` dependency and `AuditMiddleware`, which
    decodes once per request to populate `username` in the audit context."""
    claims = _bearer_claims(authorization)
    return claims.get("sub") if claims else None


def optional_user(authorization: Optional[str] = Header(default=None)) -> Optional[str]:
    claims = _bearer_claims(authorization)
    if claims is None or not _token_matches_account(claims):
        return None
    return claims.get("sub")


def require_user(user: Optional[str] = Depends(optional_user)) -> str:
    if user is None:
        raise HTTPException(status_code=401, detail="Authentication required")
    return user


def _admin_users() -> set[str]:
    return {u.strip() for u in os.getenv("QM_ADMIN_USERS", "").split(",") if u.strip()}


def require_admin(user: str = Depends(require_user)) -> str:
    """Accounts named in `QM_ADMIN_USERS` (comma-separated). Unset, nobody is
    an administrator: an admin route is closed rather than open by default."""
    if user not in _admin_users():
        raise HTTPException(status_code=403, detail="Administrator only")
    return user
