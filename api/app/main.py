import logging
import os
from contextlib import asynccontextmanager

from fastapi import FastAPI, HTTPException, Request
from fastapi.encoders import jsonable_encoder
from fastapi.exceptions import RequestValidationError
from fastapi.middleware.cors import CORSMiddleware
from fastapi.responses import JSONResponse
from fastapi.routing import APIRoute
from pydantic import BaseModel

from . import db, owner_files
from .audit.middleware import AuditMiddleware
from .audit.sinks import close_sink, get_sink
from .logging_utils import LOGGER_NAME, configure_logging
from .routers.market import router as market_router
from .routers.pricing import router as pricing_router
from .routers.local_vol_pricing import router as local_vol_router
from .routers.simulation import router as simulation_router
from .routers.portfolio import router as portfolio_router
from .routers.portfolio_valuation import router as portfolio_valuation_router
from .routers.auth import router as auth_router
from .routers.backtest import router as backtest_router
from .routers.assistant import router as assistant_router
from .routers.admin import router as admin_router
from .routers.site import router as site_router
from .routers.credit import router as credit_router
from .routers.rates_derivatives import router as rates_derivatives_router
from .routers.errors import store_unavailable
from .routers.frtb import router as frtb_router
from .routers.desk import router as desk_router
from .routers.market_making import router as market_making_router
from .routers.xva import router as xva_router
from .telemetry import setup_telemetry, shutdown_telemetry

configure_logging()


def _operation_id(route: APIRoute) -> str:
    """Readable operationIds → readable generated hook names (blueprint WP 02 §6.2)."""
    name = route.name
    for suffix in ("_endpoint", "_route"):
        if name.endswith(suffix):
            name = name[: -len(suffix)]
    return name


@asynccontextmanager
async def _lifespan(_app: FastAPI):
    """Startup, then shutdown, in this order (the handlers are defined below;
    a lifespan replaces the deprecated `on_event` hooks, #724)."""
    for start in _STARTUP:
        start()
    yield
    for stop in _SHUTDOWN:
        stop()


app = FastAPI(
    title="quantModeling API",
    version="0.1.0",
    generate_unique_id_function=_operation_id,
    lifespan=_lifespan,
)


class ApiError(BaseModel):
    """Single error shape for the whole API (blueprint WP 02 §6.4)."""

    code: str
    message: str
    detail: object | None = None


@app.exception_handler(HTTPException)
async def _http_exception_handler(_: Request, exc: HTTPException) -> JSONResponse:
    codes = {
        400: "bad_request",
        401: "unauthorized",
        403: "forbidden",
        404: "not_found",
        409: "conflict",
        422: "unprocessable",
        429: "rate_limited",
    }
    return JSONResponse(
        status_code=exc.status_code,
        content=ApiError(
            # A route may name its own code (e.g. the assistant's anonymous
            # quota) when the status alone does not tell the client what to do.
            code=getattr(exc, "code", None) or codes.get(exc.status_code, "error"),
            message=str(exc.detail) if exc.detail else "Request failed",
        ).model_dump(),
        headers=getattr(exc, "headers", None),
    )


@app.exception_handler(db.StoreUnavailable)
async def _store_unavailable_handler(
    request: Request, _: db.StoreUnavailable
) -> JSONResponse:
    """The market data store cannot be reached: 503, wherever it surfaces.
    The cause stays in the logs, not in the response."""
    return await _http_exception_handler(request, store_unavailable())


@app.exception_handler(RequestValidationError)
async def _validation_exception_handler(
    _: Request, exc: RequestValidationError
) -> JSONResponse:
    return JSONResponse(
        status_code=422,
        content=ApiError(
            code="unprocessable",
            message="One or more parameters are invalid.",
            # A custom validator that raises ValueError leaves the exception
            # itself in `ctx.error`, which json cannot serialise: stringify it
            # rather than turn a 422 into a 500.
            detail=jsonable_encoder(exc.errors(), custom_encoder={Exception: str}),
        ).model_dump(),
    )


cors_origins = [
    origin.strip()
    for origin in os.getenv("CORS_ALLOW_ORIGINS", "").split(",")
    if origin.strip()
]
if not cors_origins:
    cors_origins = ["*"]

app.add_middleware(
    CORSMiddleware,
    allow_origins=cors_origins,
    allow_credentials=True,
    allow_methods=["*"],
    allow_headers=["*"],
)

app.add_middleware(AuditMiddleware)
# Outermost, so the audit middleware already runs inside the request's span and
# every audit event carries its trace id (blueprint WP 18d).
setup_telemetry(app)


class HealthResponse(BaseModel):
    status: str
    version: str


@app.get("/health", response_model=HealthResponse)
def health() -> HealthResponse:
    return HealthResponse(status="ok", version=os.getenv("COMMIT_SHA", "dev"))


def _start_audit_sink() -> None:
    # Built at startup rather than on the first event: the Kafka producer's
    # thread starts republishing a spool left by a previous run straight away.
    get_sink()


def _start_ledger_statements() -> None:
    # The trial ledger checked, and its last row stated to the audit trail, at
    # each start and twice a day, in a thread (issue #856).
    from .backtest import statements

    statements.start()


def _stop_ledger_statements() -> None:
    from .backtest import statements

    statements.stop()


def _warm_up_gpu() -> None:
    # The first CUDA call of a process creates the context and loads the
    # kernels (~0.3 s). Paid here, so that the compute time shown for the first
    # GPU pricing is the pricing's own (blueprint/wp/19-gpu.md §8). A failure
    # only means the GPU is unusable: the API keeps pricing on the CPU.
    import quantmodeling as qm

    if not qm.gpu_devices():
        return
    try:
        qm.gpu_warm_up()
        logging.getLogger(LOGGER_NAME).info("gpu warmed up: %s", qm.gpu_devices()[0])
    except Exception:  # noqa: BLE001
        logging.getLogger(LOGGER_NAME).exception("gpu warm-up failed")


def _start_calibration_warmup() -> None:
    # Heston and SLV calibrated for each new snapshot before the first
    # request needs them (issue #90); off unless QM_CALIBRATION_WARMUP=1.
    from . import calibration_warmup

    calibration_warmup.start()


def _warm_chain_cache() -> None:
    # The Price page's default ticker read into memory before its first
    # pricing (#332), in the background: a database that is down or a
    # registry not deployed yet only means the first request reads it.
    import threading
    from datetime import date

    from . import market_snapshot

    def warm() -> None:
        log = logging.getLogger(LOGGER_NAME)
        try:
            cached = market_snapshot.warm_chain("SPY", date.today())
            log.info("option-chain cache warmed for SPY: %s", cached)
        except Exception as exc:  # noqa: BLE001
            log.info("option-chain cache not warmed: %s", exc)

    threading.Thread(target=warm, name="chain-cache-warmup", daemon=True).start()


def _start_kernel_warmup() -> None:
    # The GPU kernels of the catalogue's shapes and of the scripts priced
    # before, compiled or read from disk before the first request needs them
    # (WP 27 lot L1b); off unless QM_KERNEL_WARMUP=1.
    from . import kernel_warmup

    kernel_warmup.start()


def _start_gpu_pool_trim() -> None:
    # The GPU pools' memory given back once the API is idle (issue #350).
    from . import gpu_pool

    gpu_pool.start()


def _stop_gpu_pool_trim() -> None:
    from . import gpu_pool

    gpu_pool.stop()


def _stop_kernel_warmup() -> None:
    from . import kernel_warmup

    kernel_warmup.stop()


def _stop_calibration_warmup() -> None:
    from . import calibration_warmup

    calibration_warmup.stop()


def _flush_audit_and_telemetry() -> None:
    # Queued audit events are flushed to Kafka, or spooled (blueprint WP 18b).
    close_sink()
    shutdown_telemetry()


def _close_db_pool() -> None:
    from .db import close_pool

    try:
        close_pool()
    except Exception:  # noqa: BLE001
        pass


_STARTUP = (
    owner_files.move_all,
    _start_audit_sink,
    _start_ledger_statements,
    _warm_up_gpu,
    _start_calibration_warmup,
    _warm_chain_cache,
    _start_kernel_warmup,
    _start_gpu_pool_trim,
)
_SHUTDOWN = (
    _stop_gpu_pool_trim,
    _stop_kernel_warmup,
    _stop_calibration_warmup,
    _stop_ledger_statements,
    _flush_audit_and_telemetry,
    _close_db_pool,
)


app.include_router(market_router)
app.include_router(pricing_router)
app.include_router(local_vol_router)
app.include_router(simulation_router)
app.include_router(portfolio_router)
app.include_router(portfolio_valuation_router)
app.include_router(auth_router)
app.include_router(backtest_router)
app.include_router(assistant_router)
app.include_router(admin_router)
app.include_router(site_router)
app.include_router(credit_router)
app.include_router(rates_derivatives_router)
app.include_router(xva_router)
app.include_router(frtb_router)
app.include_router(market_making_router)
app.include_router(desk_router)
