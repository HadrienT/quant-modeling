#!/usr/bin/env bash
# Build and (re)start the production stack from this worktree (blueprint WP 14).
#
#   ~/quant-modeling-prod/scripts/deploy.sh
#
# Idempotent, and safe on boot (the systemd unit calls it). Records the deployed
# commit in .env so that a bare `docker compose up -d` brings up the SAME image.
set -euo pipefail

cd "$(dirname "$0")/.."
COMPOSE=(docker compose -f docker-compose.prod.yml)

if [[ ! -f .env ]]; then
  echo "✗ .env is missing. Copy .env.placeholder and fill it in." >&2
  exit 1
fi

# Fast-forward to the remote when reachable. Non-fatal: on boot the network may
# not be up yet, and a stale checkout still deploys a working (older) site.
# Not when scripts/auto-deploy.sh calls (DEPLOY_NO_PULL=1: it deploys exactly
# the commit whose CI it checked), and not onto a commit it had to roll back —
# the boot unit runs this script, and must not bring that commit back.
rolled_back="$(cat "$(git rev-parse --absolute-git-dir)/autodeploy-failed" 2>/dev/null || true)"
if [[ -n "${DEPLOY_NO_PULL:-}" ]]; then
  :
elif git rev-parse --abbrev-ref --symbolic-full-name '@{u}' >/dev/null 2>&1; then
  git fetch --quiet 2>/dev/null || true
  if [[ -n "$rolled_back" && "$(git rev-parse '@{u}')" == "$rolled_back" ]]; then
    echo "⚠ $(git rev-parse --short '@{u}') was rolled back by auto-deploy — staying on $(git rev-parse --short HEAD)"
  else
    git merge --ff-only --quiet '@{u}' 2>/dev/null \
      && echo "→ synced with $(git rev-parse --abbrev-ref '@{u}')" \
      || echo "⚠ git pull skipped (offline or diverged) — deploying the current checkout"
  fi
fi

docker network inspect dataplatform >/dev/null 2>&1 || docker network create dataplatform

# The option history's files are a read-only mount of data-ingest's folder, which
# compose refuses to create. Look before the running site is touched. Without the
# folder a site that reads the tables starts on an empty one; one that reads the
# files has nothing to read, and is not deployed.
env_value() { grep -E "^$1=" .env | tail -1 | cut -d= -f2- || true; }
option_files="${QM_OPTION_FILES_DIR:-$(env_value QM_OPTION_FILES_DIR)}"
option_files="${option_files:-../data-ingest/data/parquet}"
option_files="${option_files/#\~/$HOME}"
if [[ ! -d "$option_files" ]]; then
  if [[ "${QM_OPTION_HISTORY:-$(env_value QM_OPTION_HISTORY)}" == "files" ]]; then
    echo "✗ QM_OPTION_HISTORY=files and $option_files is not a folder (QM_OPTION_FILES_DIR in .env)" >&2
    exit 1
  fi
  echo "⚠ $option_files is not a folder — deploying without the option history's files"
  QM_OPTION_FILES_DIR="$(git rev-parse --absolute-git-dir)/no-option-files"
  mkdir -p "$QM_OPTION_FILES_DIR"
  export QM_OPTION_FILES_DIR
fi

COMMIT_SHA="$(git rev-parse --short HEAD)"
export COMMIT_SHA
echo "→ deploying $COMMIT_SHA"

# The tunnel is in the `tunnel` compose profile; include it once the token is set.
if grep -qE '^CLOUDFLARE_TUNNEL_TOKEN=.+' .env; then
  COMPOSE+=(--profile tunnel)
else
  echo "⚠ CLOUDFLARE_TUNNEL_TOKEN not set in .env — deploying 'app' only (see deploy/RUNBOOK.md §3)"
fi

# The commit deployed before this one: its image is kept for auto-deploy.sh's rollback.
previous="$(grep -E '^COMMIT_SHA=' .env | tail -1 | cut -d= -f2)"

# Each deploy tags its image with its commit, and `docker image prune` only removes
# untagged images, so old deploys piled up (~1 GB each). After a healthy deploy, keep
# this image and the previous one, remove the other commit-tagged ones. `docker rmi`
# without -f refuses any image a container still uses.
IMAGE=ghcr.io/hadrient/quant-modeling
remove_old_images() {
  [[ "$COMMIT_SHA" =~ ^[0-9a-f]{7,40}$ ]] || return 0
  local tag
  docker image ls "$IMAGE" --format '{{.Tag}}' | while read -r tag; do
    [[ "$tag" =~ ^[0-9a-f]{7,40}$ ]] || continue
    [[ "$tag" == "$COMMIT_SHA" || "$tag" == "$previous" ]] && continue
    docker rmi "$IMAGE:$tag" >/dev/null 2>&1 && echo "→ removed old image $tag" || true
  done
}

# The Infrastructure page's code figures (issue #404), counted here where the
# sibling repositories are checked out, and built into the front end.
python3 scripts/code_stats.py || echo "⚠ code stats skipped: the page shows — for them"

"${COMPOSE[@]}" build

# The GPU kernels of the Pricing page are compiled on the CPU while the image
# builds and baked into it (issue #560, web/Dockerfile.prod's kernel stage).
# What the image's synthetic inputs cannot reach (the service's rewriting of
# a request on the real market: a product's signed parts, a smoothed price
# run; 26 of the page's 219 requests, 3 to 5 s each on a first pricing) is
# compiled here, in the new image before the swap: the page's own requests on
# the default ticker's market, in a compile-only process (QM_KERNEL_COMPILE_
# ONLY): NVRTC and nvJitLink on the CPU, nothing launched, no GPU memory. The
# running container keeps serving. Only on a swap; QM_PREWARM=0 skips it.
running="$(docker inspect -f '{{.State.Running}} {{.Config.Image}}' quant-modeling 2>/dev/null || true)"
if [[ "${QM_PREWARM:-1}" == "1" && "$running" == "true "* && "$running" != "true $IMAGE:$COMMIT_SHA" ]]; then
  echo "→ compiling the Pricing page's missing GPU kernels in the new image (CPU only) before the swap"
  timeout "${QM_PREWARM_TIMEOUT:-20m}" "${COMPOSE[@]}" run --rm --no-deps -T \
    -e QM_KERNEL_WARMUP=0 -e QM_CALIBRATION_WARMUP=0 app \
    python -m api.app.kernel_warmup --compile --page \
    || echo "⚠ the kernel pass did not finish: a missing kernel compiles on its first request"
fi

"${COMPOSE[@]}" up -d --remove-orphans

# Persist the tag so `docker compose up -d` (systemd unit, or a bare call) runs
# THIS image, not whatever ${COMMIT_SHA:-latest} last resolved to (e.g. :dev).
if grep -qE '^COMMIT_SHA=' .env; then
  sed -i "s/^COMMIT_SHA=.*/COMMIT_SHA=${COMMIT_SHA}/" .env
else
  printf '\nCOMMIT_SHA=%s\n' "${COMMIT_SHA}" >> .env
fi

# Health gate — poll the container's own healthcheck endpoint.
port="$(grep -E '^QM_WEB_PORT=' .env | cut -d= -f2)"; port="${port:-8091}"
echo -n "→ waiting for health on 127.0.0.1:${port} "
for _ in $(seq 1 60); do
  if curl -sf "http://127.0.0.1:${port}/health" >/dev/null 2>&1; then
    echo "ok"
    curl -s "http://127.0.0.1:${port}/health"; echo
    docker image prune -f >/dev/null
    remove_old_images
    echo "✓ deployed $COMMIT_SHA"
    exit 0
  fi
  echo -n "."
  sleep 2
done

echo " FAILED" >&2
"${COMPOSE[@]}" logs --tail 40 app >&2
exit 1
