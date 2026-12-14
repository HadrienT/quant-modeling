---
name: deploy
description: Use when a quant-modeling task touches deployment: the production image (web/Dockerfile.prod, docker-compose.prod.yml), scripts/deploy.sh, the ~/quant-modeling-prod worktree, the Cloudflare tunnel, VITE_* build variables, or production .env settings.
---

# Deployment of quant-modeling

The project is **self-hosted**, not on Google Cloud: GCP's cost was the reason
for the move. The target is `docker-compose.prod.yml` on the personal server,
exposed over HTTPS by a **Cloudflare tunnel** (no open port).

## Two directories, one repository

`git worktree`: `~/quant-modeling` is **development** (branches, commits, PRs;
Claude sessions work there). `~/quant-modeling-prod` is **the live site, always
on `main`**, only used for `./scripts/deploy.sh` (which pulls `main`, rebuilds
the image and restarts). Normal flow: branch → PR → merge into `main` → deploy
from the production directory. Never edit or commit from
`~/quant-modeling-prod`. There is no deployment branch: production deploys `main`.

## The image

`web/Dockerfile.prod` is the foundation, multi-stage: C++ wheel → the Pricing
page's GPU kernels compiled on the CPU (stage `kernel-builder`, no GPU needed,
issue #560) → Vite build → nginx + uvicorn. The kernels are baked into
`/app/kernels` (`QM_KERNEL_BAKED_DIR`); before the swap, `deploy.sh` compiles
the page's kernels the image lacks, on the real market and on the CPU
(`kernel_warmup --compile --page`, nothing launched). Nothing is warmed on the
GPUs at deploy or at start (`deploy/RUNBOOK.md`, "GPU script kernels").

**Vite trap**: `VITE_*` variables are **inlined at build time**, not read at
runtime. Changing `VITE_API_BASE` requires rebuilding the image, or going
through the runtime injection mechanism described in
`blueprint/wp/14-deploy-selfhost.md`.

## Where the rest is

- Full procedure, operations and troubleshooting: `deploy/RUNBOOK.md`.
- Design: `blueprint/wp/14-deploy-selfhost.md`.
