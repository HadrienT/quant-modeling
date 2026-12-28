---
name: audit-telemetry
description: Use when adding or changing a log, an audit or business event, a metric or a trace in quant-modeling (api/app/audit/, api/app/telemetry.py, logging_utils.py), or touching valuation recording and replay (valuation.py, replay.py, xva_record.py), or the link to ~/quant-platform.
---

# Logs, audit events and telemetry

Their destination is the sibling repository `~/quant-platform` (Kafka,
append-only audit Postgres, OpenTelemetry Collector → Prometheus / Loki /
Tempo, Grafana). Producer ↔ platform contract:
`~/quant-platform/docs/contract.md`. Design on this side:
`blueprint/wp/18-observability.md` (WP 18, done). Infrastructure changes for
observability belong in `~/quant-platform`, not here.

## Transport

- **Production**: audit events go to the platform's Kafka
  (`QM_AUDIT_SINK=kafka`, `kafka:9092`) and metrics / traces to its OTel
  Collector (`otel-collector:4318`), through the Docker network `dataplatform`.
  If the platform is absent, events wait in `LOG_DIR/spool` and leave on their
  own; the site never depends on the platform.
- **Dev**: the transport stays the spool. `dataplatform` leads to the
  **production** platform, whose audit database is append-only: never send a
  test event there. `QM_AUDIT_SINK=kafka` alone is refused (events stay in the
  spool): it also needs `QM_AUDIT_KAFKA_ALLOWED=1`, which only
  `docker-compose.prod.yml` sets. Set it by hand for a disposable broker only,
  never in a `.env`.

## Rules for new code

- Any new log or business event goes through `api/app/audit/` (`emit()`,
  `record_fallback()`); never an ad hoc file or logging system.
- A new event type needs its topic in quant-platform's contract first, then in
  `audit/sinks.py`, and its words on the privacy page.
- An event that must name nobody is emitted with `anonymous=True`: leaving
  `username` out means "the current user".
- Any new metric goes through `api/app/telemetry.py`. Never a ticker, a user or
  an IP as a label.
- Application logs go to stdout and to `LOG_DIR/api.jsonl`
  (`api/app/logging_utils.py`), with the `trace_id`.

## Valuation recording and replay

Each pricing emits a `pricing.valuation` (`api/app/valuation.py`) that
`POST /api/admin/replay/{id}` can replay (`api/app/replay.py`), as it does an
`xva.valuation` (`api/app/xva_record.py`) and a `frtb.capital`
(`api/app/frtb_record.py`). The xVA of a portfolio's netting set
is not replayable: its portfolio is not recorded.

## The trial ledger's statements

`backtest.trial` (`api/app/backtest/statements.py`, WP 24 § #856) states each
row of the ledger once committed, and the last one at each start and every 12
hours. `TrialLedger.record()` does it: a new caller has nothing to add. Never
compute a hash again to state it, never edit `trial_ledger.stated.json`.

Operations (checking that events arrive, replay setup, rollback to the spool):
`deploy/RUNBOOK.md` §9.
