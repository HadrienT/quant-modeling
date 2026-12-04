---
name: scripting-assistant
description: Use when working on the scripting assistant of quant-modeling (the LLM chat of the /scripting page, api/app/assistant/, route POST /api/assistant/scripting/chat): its Anthropic API call, configuration, visitor quota, status route or prompt.
---

# The scripting assistant

The chat of the `/scripting` page (`api/app/assistant/`, route
`POST /api/assistant/scripting/chat`) calls **Claude Haiku 5.5** through the
Anthropic API with the official `anthropic` SDK (`assistant/llm.py`, issue #337).
It no longer uses AgenticEnv's `llama-server`.

## Configuration

| Variable | Meaning |
|---|---|
| `ANTHROPIC_API_KEY` | in `.env`, a secret, never committed. Empty: the assistant says it is not configured |
| `QM_LLM_MODEL` | default `claude-haiku-5-5` |
| `QM_LLM_EFFORT` | default `medium` |
| `QM_LLM_MAX_TOKENS` | default 16000, thinking included |

No `temperature`: this model answers 400 to it.

Only the question, the history, the editor's script and its last error are sent.

## Quota (production is public, every question is billed)

A visitor who is not logged in gets **10 questions per day**
(`assistant/quota.py`: in-memory counter per IP hash, plus a global cap;
`QM_ASSISTANT_ANON_DAILY` and `QM_ASSISTANT_ANON_DAILY_TOTAL`). After that the
route answers 429 with the code `anonymous_quota_exhausted` and the page
suggests logging in. A logged-in user (JWT) is not counted, and one of the two
slots is reserved for them.

## Checks

- Any script written by the model is checked by the real parser before being
  offered.
- `GET /api/assistant/status` (public, cached 15 s) says whether a key is
  configured and accepted (`GET /v1/models/{id}`, free) and with which model;
  the page shows it.
- The prompt (`assistant/prompt.py`) describes the scripting language. `pytest`
  validates its examples against the parser and fails if they no longer pass.

Operations (key rotation, prepaid credit, cost per question):
`deploy/RUNBOOK.md`, section "Scripting assistant: the Anthropic API key".
