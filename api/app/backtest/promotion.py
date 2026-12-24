"""Promotion of a validated strategy to quant-trading (issue #625, ADR-012 in
`blueprint/decisions.md`).

A strategy is promoted from one report of a research family: the trial it is
the report of (a ledger row of kind `strategy` or `report`, the same request)
and the last row it counted, `up_to`. Nothing the page holds is trusted: rows
recorded after `up_to` refuse the promotion. The report is run again here as
its replay runs it (`family.replay_trials`: the ledger is append-only, so its
rows up to `up_to` are the same today, and nothing is recorded), its validation section is read, and the
package is built only when every criterion of `CRITERIA` holds and every
integrity check passes.

The package is the format `quant-trading.promotion.v1`, canonical in
quant-trading's `docs/contract.md` §3.5: `format`, `fingerprint`, `script`,
`account`, `quantbacktest` and `report_sha256` are required; the criteria,
the trial family and the data window are extra fields, which quant-trading
keeps in the package's SHA-256. On registration quant-trading runs
`validate_strategy(script, allow_short, allow_borrowing)` and compares the
fingerprint, and refuses a build other than its own or a `-dirty` /
`unknown` sha: the checks below refuse those first, so a package this route
returns is one quant-trading can register with the same wheel.

`report_sha256` is the SHA-256 of the canonical JSON (`canonical_json`) of
the report carried in the package's `report` field, its timing left out
(`compute_ms` measures this server, not the strategy).

The file the page saves is `package_json`, the canonical JSON itself, sent as
one string (issue #836). JavaScript has one number type: a page that parsed the
package and wrote it again would write `0.0` as `0`, and neither digest would
be that of its file. Saved as sent, the file's own SHA-256 is `package_sha256`
(the digest quant-trading records on registration), and the bytes of its
`report` field have the SHA-256 `report_sha256`.

Nothing is computed here either (see `engine.py`): the figures are the
engine's, this module compares them with thresholds and says which fail.
"""

from __future__ import annotations

import hashlib
import json
import re
from dataclasses import asdict, dataclass
from typing import Any, Literal, Optional

import numpy as np
import quantbacktest as qb
from pydantic import BaseModel

from ..audit import emit
from ..audit.payloads import BacktestPromotionPayload, PromotionCheckResult
from ..logging_utils import get_logger
from . import family as fm
from . import ledger as lg
from . import report as rp
from . import schemas as s

FORMAT = "quant-trading.promotion.v1"

#: quant-trading's limit on the script (contract §3.5), in bytes of UTF-8.
MAX_SCRIPT_BYTES = 64 * 1024


@dataclass(frozen=True)
class PromotionCriteria:
    """The thresholds a strategy must meet to be promoted (ADR-012, status
    Accepted: the maintainer's decision; change them here only)."""

    #: The report's `validation.deflated_sharpe_ratio` must exceed this:
    #: Bailey and López de Prado (2014), "to reject H0: SR = 0 with a 5%
    #: significance level, the observed DSR must exceed 0.95".
    min_deflated_sharpe_ratio: float = 0.95
    #: The report's `validation.probability_of_backtest_overfitting` must
    #: not exceed this: Bailey, Borwein, López de Prado and Zhu (2017,
    #: §3.1), "a customary approach would be to reject models for which PBO
    #: is estimated to be greater than 0.05".
    max_probability_of_backtest_overfitting: float = 0.05
    #: The report's `headline.minimum_track_record_years` (at a zero
    #: benchmark, 95% confidence) must be shorter than the history by this
    #: factor (1: shorter than the history, Bailey and López de Prado 2012,
    #: §4).
    max_track_record_share_of_history: float = 1.0


#: The one place the promotion thresholds live.
CRITERIA = PromotionCriteria()

#: The account a configuration's script is validated for: the page's
#: methods are long-only and fully invested (`family.script`), and
#: `family.fingerprint` validates with the engine's defaults, which are these.
ACCOUNT = {"allow_short": False, "allow_borrowing": False}

_SHA = re.compile(r"^[0-9a-f]{40}$")
_VERSION = re.compile(r"^\d+\.\d+\.\d+$")


class NotPromotable(RuntimeError):
    """The trial is not a report that can be promoted (a 422)."""


# ── Shapes ───────────────────────────────────────────────────────────────────


class PromotionCheck(BaseModel):
    key: str
    #: `criterion`: a threshold of ADR-012 the maintainer decides;
    #: `integrity`: what quant-trading would refuse anyway.
    kind: Literal["criterion", "integrity"]
    label: str
    passed: bool
    value: Optional[float] = None
    threshold: Optional[float] = None
    #: What was compared, in one sentence, as the page shows it.
    detail: str
    #: The reference the threshold comes from (doc and section).
    source: Optional[str] = None


class PromotionAccount(BaseModel):
    allow_short: bool
    allow_borrowing: bool


class PromotionBuild(BaseModel):
    version: str
    git_sha: str


class PromotionFamily(BaseModel):
    """The research family whose trials the report counted. The ledger
    never names the account (`family.owner_key`): neither does this."""

    id: str
    name: str
    question: str
    #: The ledger row of the trial promoted, and the last row its report
    #: counted.
    trial_id: int
    up_to: int
    #: Runs recorded in the family, failed ones included.
    recorded: int
    failed: int
    #: Distinct trials on the run's periods: the N of the deflated Sharpe ratio.
    columns: int
    duplicates: int
    not_aligned: int
    closed: bool


class PromotionWindow(BaseModel):
    """The window of the strategy and the data it read."""

    start: str
    end: str
    first: str
    last: str
    days: int
    periods: int
    years: float
    data_fingerprint: str
    tickers: list[str]
    universe: str


class PromotionCriteriaRecord(BaseModel):
    decision: str
    thresholds: dict[str, float]
    checks: list[PromotionCheck]


class PromotionPackage(BaseModel):
    """`quant-trading.promotion.v1` (quant-trading docs/contract.md §3.5)."""

    format: Literal["quant-trading.promotion.v1"]
    fingerprint: str
    script: str
    account: PromotionAccount
    quantbacktest: PromotionBuild
    report_sha256: str
    # Extra fields, kept in the package's SHA-256 by quant-trading.
    quantmodeling_sha: str
    criteria: PromotionCriteriaRecord
    trial_family: PromotionFamily
    data_window: PromotionWindow
    #: The strategy report (`report_document`): `report_sha256` is the
    #: SHA-256 of its canonical JSON.
    report: dict[str, Any]


class PromotionResponse(BaseModel):
    promotable: bool
    checks: list[PromotionCheck]
    #: Why not, naming every check that failed (None when promotable).
    refusal: Optional[str] = None
    #: The package, to read (None when refused). Not to be written to a file:
    #: a JavaScript client would change its numbers' text (issue #836).
    package: Optional[PromotionPackage] = None
    #: The file to download: `canonical_json(package)`, to save byte for byte
    #: in UTF-8.
    package_json: Optional[str] = None
    #: SHA-256 of `package_json`, so of the file.
    package_sha256: Optional[str] = None
    filename: Optional[str] = None


# ── Canonical form ───────────────────────────────────────────────────────────


def canonical_json(value: Any) -> bytes:
    """Keys sorted, no space, UTF-8; floats as Python writes them (the
    shortest form that reads back to the same double)."""
    return json.dumps(
        value, sort_keys=True, separators=(",", ":"), ensure_ascii=False
    ).encode("utf-8")


def report_document(report: s.StrategyReportResponse) -> dict[str, Any]:
    """The report as the package carries it: its timing left out."""
    return report.model_dump(mode="json", exclude={"compute_ms"})


def report_sha256(report: s.StrategyReportResponse) -> str:
    """The SHA-256 of the report's canonical JSON. A reader re-encodes the
    parsed `report` field with `canonical_json` and finds the same digest:
    the digest names the values, not the bytes a client happened to write."""
    return hashlib.sha256(canonical_json(report_document(report))).hexdigest()


# ── Checks ───────────────────────────────────────────────────────────────────

_DSR = "Bailey and López de Prado (2014), The Deflated Sharpe Ratio"
_PBO = (
    "Bailey, Borwein, López de Prado and Zhu (2017), The Probability of "
    "Backtest Overfitting, §3.1"
)
_MINTRL = "Bailey and López de Prado (2012), The Sharpe Ratio Efficient Frontier, §4"


def _figure(
    report: s.StrategyReportResponse, section: str, name: str
) -> tuple[Optional[float], Optional[str]]:
    """A figure's value, or the engine's reason for omitting it."""
    for sec in report.sections:
        if sec.name != section:
            continue
        if name in sec.figures and sec.figures[name].value is not None:
            return float(sec.figures[name].value), None
        return None, sec.omitted.get(name) or report.omitted.get(f"{section}.{name}")
    return None, f"the report has no {section} section"


def _missing(why: Optional[str]) -> str:
    return f"not computed: {why or 'the engine gave no value'}"


def statistical_checks(
    report: s.StrategyReportResponse, years: float, criteria: PromotionCriteria
) -> list[PromotionCheck]:
    dsr, why = _figure(report, "validation", "deflated_sharpe_ratio")
    n = report.trials
    out = [
        PromotionCheck(
            key="deflated_sharpe_ratio",
            kind="criterion",
            label="Deflated Sharpe ratio",
            passed=dsr is not None and dsr > criteria.min_deflated_sharpe_ratio,
            value=dsr,
            threshold=criteria.min_deflated_sharpe_ratio,
            detail=(
                _missing(why)
                if dsr is None
                else f"{dsr:.4f} over {n} trial(s) of the family, must exceed "
                f"{criteria.min_deflated_sharpe_ratio:g}"
            ),
            source=_DSR,
        )
    ]
    pbo, why = _figure(report, "validation", "probability_of_backtest_overfitting")
    limit = criteria.max_probability_of_backtest_overfitting
    out.append(
        PromotionCheck(
            key="probability_of_backtest_overfitting",
            kind="criterion",
            label="Probability of backtest overfitting",
            passed=pbo is not None and pbo <= limit,
            value=pbo,
            threshold=limit,
            detail=(
                _missing(why)
                if pbo is None
                else f"{pbo:.4f} over {n} trial(s), must not exceed {limit:g}"
            ),
            source=_PBO,
        )
    )
    trl, why = _figure(report, "headline", "minimum_track_record_years")
    bound = criteria.max_track_record_share_of_history * years
    out.append(
        PromotionCheck(
            key="minimum_track_record_length",
            kind="criterion",
            label="Minimum track record length",
            passed=trl is not None and trl < bound,
            value=trl,
            threshold=bound,
            detail=(
                _missing(why)
                if trl is None
                else f"{trl:.2f} years needed at 95% confidence against a zero "
                f"Sharpe ratio, must be shorter than {bound:.2f} years of history"
            ),
            source=_MINTRL,
        )
    )
    return out


def build_check(info: dict[str, Any]) -> PromotionCheck:
    version, sha = str(info.get("version", "")), str(info.get("git_sha", ""))
    clean = bool(_SHA.match(sha)) and bool(_VERSION.match(version))
    return PromotionCheck(
        key="engine_build",
        kind="integrity",
        label="Clean engine build",
        passed=clean,
        detail=(
            f"quantbacktest {version}, commit {sha}"
            if clean
            else f"quantbacktest {version!r}, commit {sha!r}: quant-trading "
            "registers only a released build of 40 hexadecimal digits, never a "
            "-dirty or unknown one"
        ),
    )


def script_check(script: str, recorded_fingerprint: str) -> PromotionCheck:
    size = len(script.encode("utf-8"))
    checked = qb.validate_strategy(script, **ACCOUNT)
    fingerprint = str(checked.get("fingerprint") or "")
    if size > MAX_SCRIPT_BYTES:
        passed, detail = False, (
            f"the script takes {size} bytes, more than quant-trading's "
            f"{MAX_SCRIPT_BYTES}"
        )
    elif not checked["ok"]:
        passed, detail = False, (
            f"the engine does not validate the script: {checked['errors']}"
        )
    elif fingerprint != recorded_fingerprint:
        passed, detail = False, (
            f"the engine's fingerprint {fingerprint[:12]}… differs from the "
            f"one recorded, {recorded_fingerprint[:12]}…"
        )
    else:
        passed, detail = True, (
            f"validated without short selling or borrowing, fingerprint "
            f"{fingerprint[:12]}…, {size} bytes"
        )
    return PromotionCheck(
        key="script", kind="integrity", label="Script", passed=passed, detail=detail
    )


# ── The promotion ────────────────────────────────────────────────────────────


@dataclass
class _Replayed:
    report: s.StrategyReportResponse
    digest: str
    periods: int


def _replay(trial: lg.Trial, up_to: int) -> _Replayed:
    """The report of the trial, run again on the ledger as it was."""
    try:
        req = s.StrategyRequest.model_validate(trial.request)
    except ValueError as exc:
        raise NotPromotable(
            f"trial {trial.id}'s request is no longer valid for a report: {exc}"
        ) from exc
    hook = fm.replay_trials(trial.family_id, trial.id, up_to)
    seen: dict[str, Any] = {}

    def trials(dates: np.ndarray, returns: np.ndarray):
        seen["digest"] = lg.series_digest(dates, returns)
        seen["periods"] = int(len(returns))
        return hook(dates, returns)

    report = rp.run_report(req, trials)
    return _Replayed(report, seen["digest"], seen["periods"])


def _state(outcome: str, family_id: str, **fields: Any) -> None:
    """The request's `backtest.promotion` event (quant-platform contract §2,
    ADR-024 there). A failure here is logged: the answer stands without it."""
    try:
        emit(
            "backtest.promotion",
            BacktestPromotionPayload(outcome=outcome, family_id=family_id, **fields),
        )
    except Exception:  # noqa: BLE001
        get_logger().exception("the promotion's audit event was not built")


def promote(
    family_id: str,
    trial_id: int,
    owner: str,
    up_to: Optional[int] = None,
    criteria: Optional[PromotionCriteria] = None,
) -> PromotionResponse:
    """The promotion package of a report of the family, or the checks that
    refuse it. `up_to`: the last ledger row that report counted, the trial's
    own by default. Raises `lg.UnknownFamily` for a family of another
    account, `NotPromotable` for a row no report can be made of.

    Once the family is known to be the account's and to hold the trial, the
    request leaves one audit event, whatever its outcome; before that, none."""
    criteria = criteria or CRITERIA
    ledger = lg.get_ledger()
    found = ledger.owned_family(family_id, owner)
    rows = {t.id: t for t in ledger.trials(family_id)}
    trial = rows.get(trial_id)
    if trial is None:
        raise lg.UnknownFamily(
            f"No trial {trial_id} in the research family {found.name!r}."
        )
    judged = dict(
        trial_id=trial_id,
        up_to=trial_id if up_to is None else up_to,
        strategy_fingerprint=trial.strategy_fingerprint,
    )
    try:
        response = _judge(ledger, found, rows, trial, up_to, criteria)
    except NotPromotable:
        _state("not_judged", family_id, reason="not_promotable")
        raise
    except Exception:
        _state("not_judged", family_id, reason="run_failed", **judged)
        raise
    package = response.package
    _state(
        "granted" if package else "refused",
        family_id,
        **judged,
        report_sha256=package.report_sha256 if package else None,
        checks=[
            PromotionCheckResult(**c.model_dump(include=_STATED_OF_A_CHECK))
            for c in response.checks
        ],
    )
    return response


_STATED_OF_A_CHECK = set(PromotionCheckResult.model_fields)


def _judge(
    ledger: lg.TrialLedger,
    found: lg.Family,
    rows: dict[int, lg.Trial],
    trial: lg.Trial,
    up_to: Optional[int],
    criteria: PromotionCriteria,
) -> PromotionResponse:
    family_id, trial_id = found.id, trial.id
    if trial.kind not in ("strategy", "report"):
        raise NotPromotable(
            f"Trial {trial_id} is a {trial.kind} run: a strategy is promoted from "
            "its strategy report, whose validation section counts the family's "
            "trials. Run the strategy in this family, open its report, then "
            "promote it."
        )
    if trial.status != "completed" or trial.series_digest is None:
        raise NotPromotable(f"Trial {trial_id} failed: there is nothing to promote.")

    last = trial_id if up_to is None else up_to
    if last < trial_id or last not in rows:
        raise NotPromotable(
            f"Row {last} is not a row of the family a report of trial {trial_id} "
            "could have counted up to."
        )

    replayed = _replay(trial, last)
    report = replayed.report
    ppy = float(report.identity.settings.get("periods_per_year", 252.0))
    years = replayed.periods / ppy

    later = sum(1 for row in rows if row > last)
    checks = statistical_checks(report, years, criteria)
    checks += [
        PromotionCheck(
            key="every_trial_counted",
            kind="integrity",
            label="Every trial counted",
            passed=later == 0,
            value=float(later),
            threshold=0.0,
            detail=(
                "the report counted every run of the family"
                if later == 0
                else f"{later} run(s) were recorded in the family after this "
                "report: its deflated Sharpe ratio and PBO do not count them. "
                "Run the report again"
            ),
            source=_DSR,
        ),
        PromotionCheck(
            key="reproduced",
            kind="integrity",
            label="Report reproduced",
            passed=replayed.digest == trial.series_digest,
            detail=(
                "the run again gives the recorded returns to the bit"
                if replayed.digest == trial.series_digest
                else "the run again does not give the returns recorded with the "
                "report (revised market data or another engine): run the "
                "report again"
            ),
        ),
        build_check(qb.build_info()),
        script_check(trial.script, trial.strategy_fingerprint),
    ]
    failed = [c for c in checks if not c.passed]
    if failed:
        return PromotionResponse(
            promotable=False,
            checks=checks,
            refusal="Not promoted: "
            + "; ".join(f"{c.label.lower()}, {c.detail}" for c in failed)
            + ".",
        )

    info = qb.build_info()
    t = report.family
    assert t is not None  # a report of a family carries its table
    req = s.StrategyRequest.model_validate(trial.request)
    package = PromotionPackage(
        format=FORMAT,
        fingerprint=trial.strategy_fingerprint,
        script=trial.script,
        account=PromotionAccount(**ACCOUNT),
        quantbacktest=PromotionBuild(
            version=str(info["version"]), git_sha=str(info["git_sha"])
        ),
        report_sha256=report_sha256(report),
        quantmodeling_sha=str(info.get("quantmodeling_sha", "")),
        criteria=PromotionCriteriaRecord(
            decision="ADR-012 (blueprint/decisions.md), status Accepted",
            thresholds=asdict(criteria),
            checks=checks,
        ),
        trial_family=PromotionFamily(
            id=found.id,
            name=found.name,
            question=found.question,
            trial_id=trial.id,
            up_to=last,
            recorded=t.recorded,
            failed=t.failed,
            columns=t.columns,
            duplicates=t.duplicates,
            not_aligned=t.not_aligned,
            closed=ledger.family(family_id).closed,
        ),
        data_window=PromotionWindow(
            start=trial.window_start,
            end=trial.window_end,
            first=report.data.first.isoformat(),
            last=report.data.last.isoformat(),
            days=report.data.days,
            periods=replayed.periods,
            years=years,
            data_fingerprint=report.data_fingerprint,
            tickers=list(report.tickers),
            universe=req.universe,
        ),
        report=report_document(report),
    )
    document = canonical_json(package.model_dump(mode="json"))
    return PromotionResponse(
        promotable=True,
        checks=checks,
        package=package,
        package_json=document.decode("utf-8"),
        package_sha256=hashlib.sha256(document).hexdigest(),
        filename=f"promotion-{trial.strategy_fingerprint[:12]}.json",
    )
