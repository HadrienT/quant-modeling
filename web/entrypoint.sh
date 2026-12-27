#!/bin/bash
set -e

# ── Render nginx config from template ───────────────────────────
# Only ${PORT} and ${API_URL} are substituted — every other $var is an nginx
# runtime variable and must survive (blueprint WP 14 pitfall).
envsubst '${PORT} ${API_URL}' \
  < /etc/nginx/templates/default.conf.template \
  > /etc/nginx/conf.d/default.conf

# ── Runtime app configuration (blueprint WP 14 §1) ──────────────
# One image, many environments: the app reads /config.json before its first
# request. VITE_* is NOT used and the API key never appears here.
cat > /usr/share/nginx/html/config.json <<EOF
{
  "apiBase": "${APP_API_BASE:-}",
  "commitSha": "${COMMIT_SHA:-dev}"
}
EOF

# ── Start uvicorn (API) then nginx ─────────────────────────────
# --proxy-headers: uvicorn is behind nginx (127.0.0.1), itself behind cloudflared
# and Cloudflare. Trust the immediate peer's X-Forwarded-* so request.url.scheme
# and the logged client IP are the real ones, not nginx's loopback address.
# --timeout-graceful-shutdown: on SIGTERM, how long the requests in progress
# have to finish before uvicorn cancels them and runs the shutdown hooks. An
# idle API stops at once; without the option it would wait for them forever.
uvicorn api.app.main:app --host 127.0.0.1 --port 8000 \
  --timeout-graceful-shutdown 8 \
  --proxy-headers --forwarded-allow-ips=127.0.0.1 &
uvicorn_pid=$!
nginx_pid=

# ── Stop (issue #865) ───────────────────────────────────────────
# This script is PID 1: the kernel drops a signal PID 1 has no handler for, so
# without the trap `docker stop` waited its grace period, then killed both
# processes and the API's shutdown hooks (audit flush, telemetry) never ran.
# nginx first, with SIGQUIT: no new connection, those in progress go on. Then
# uvicorn, waited for as long as its hooks take: the bound is Docker's
# (stop_grace_period in docker-compose.prod.yml).
stop_both() {
  trap '' TERM INT
  [[ -n "$nginx_pid" ]] && kill -QUIT "$nginx_pid" 2>/dev/null
  kill -TERM "$uvicorn_pid" 2>/dev/null
  wait "$uvicorn_pid"
  if [[ -n "$nginx_pid" ]]; then
    # The API is gone: only a slow client can still hold nginx. 2 s for it.
    for _ in $(seq 1 20); do
      kill -0 "$nginx_pid" 2>/dev/null || break
      sleep 0.1
    done
    kill -TERM "$nginx_pid" 2>/dev/null
    wait "$nginx_pid"
  fi
  return 0
}
on_signal() {
  set +e
  echo "entrypoint: stopping nginx and uvicorn"
  stop_both
  echo "entrypoint: stopped"
  exit 0
}
trap on_signal TERM INT

echo "Waiting for uvicorn on port 8000..."
for _ in $(seq 1 30); do
  curl -sf http://127.0.0.1:8000/health > /dev/null 2>&1 && { echo "uvicorn ready"; break; }
  kill -0 "$uvicorn_pid" 2>/dev/null || { echo "uvicorn exited during startup" >&2; exit 1; }
  sleep 1
done

# pid path + `user` are already set for a non-root runtime in the image's
# /etc/nginx/nginx.conf (see Dockerfile.prod).
nginx -g 'daemon off;' &
nginx_pid=$!

# Exit as soon as either process stops, so Docker restarts the whole container
# instead of leaving it half-alive (a dead API behind a live nginx, or vice versa).
# The one still alive is stopped cleanly first: an nginx that dies must not cost
# the audit events the API holds in memory.
set +e
wait -n "$uvicorn_pid" "$nginx_pid"
status=$?
echo "entrypoint: a process exited with status $status, stopping the other" >&2
stop_both
exit "$status"
