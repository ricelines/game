#!/usr/bin/env bash
# Host a world at https://$AMB_HOST from $AMB_HOME, never from this checkout.
#
#   deploy/host.sh release        build this checkout and stage it as a read-only release
#   deploy/host.sh deploy [ID]    check, back up, switch to release ID (default: newest), verify
#   deploy/host.sh rollback       return to the previous release and its pre-deploy backup
#   deploy/host.sh adopt WORLD PLAN KEYS ASSETS
#                                 copy a world hosted elsewhere into $AMB_HOME (once)
#   deploy/host.sh start|stop|status
#
# $AMB_HOME holds the world (state/), releases (releases/, current, previous) and the
# backups taken before each deploy (backups/). An executable $AMB_HOME/backup-hook is
# run with each new backup directory, for example to copy it off the machine.
set -euo pipefail
cd "$(dirname "$0")/.."
checkout="$PWD"
home="${AMB_HOME:-/var/lib/ambergris}"
host="${AMB_HOST:-game.ricelines.com}"
state="$home/state"
world="$state/world"
assets="$state/assets"
plan="$state/plan.json"
# The server writes a fresh world's player keys relative to its working directory.
keys="$state/.runtime/keys"
releases="$home/releases"
backups="$home/backups"
keep_backups=5
units=(ambergris-caddy ambergris-gateway ambergris-server)

run_unit() {
  local name="$1" directory="$2"
  shift 2
  sudo systemd-run --quiet --unit="$name" --uid="$(id -u)" --gid="$(id -g)" \
    --working-directory="$directory" -p Restart=on-failure -p RestartSec=2 \
    -p Environment="HOME=$HOME" -p Environment="PATH=$PATH" "$@"
}

wait_for() {
  for _ in $(seq 1 120); do
    if "$@" 2>/dev/null; then return 0; fi
    for unit in "${units[@]}"; do
      restarts="$(systemctl show -p NRestarts --value "$unit" 2>/dev/null || true)"
      if systemctl is-failed --quiet "$unit" || [[ -n "$restarts" && "$restarts" != 0 ]]; then
        echo "$unit failed; see: journalctl -u $unit" >&2
        return 1
      fi
    done
    sleep 1
  done
  echo "timed out waiting for: $*" >&2
  return 1
}

stop() {
  for unit in "${units[@]}"; do
    sudo systemctl stop "$unit" 2>/dev/null || true
    sudo systemctl reset-failed "$unit" 2>/dev/null || true
  done
}

newest_snapshot() {
  compgen -G "$world/snapshots/snap-*.amb.zst" >/dev/null || return 0
  ls "$world"/snapshots/snap-*.amb.zst | sort -t- -k2 -n | tail -1
}

ensure_home() {
  if [[ ! -d "$home" ]]; then
    sudo install -d -o "$(id -u)" -g "$(id -g)" -m 0750 "$home"
  fi
  mkdir -p "$state" "$releases" "$backups"
}

release() {
  ensure_home
  .tools/bin/cmake --build .build/release --target amb-server
  client/build.sh
  local commit dirty="" id staging
  commit="$(git rev-parse --short=12 HEAD)"
  [[ -z "$(git status --porcelain)" ]] || dirty="-dirty"
  id="$(date -u +%Y%m%d-%H%M%S)-$commit$dirty"
  staging="$releases/.staging-$id"
  mkdir -p "$staging/.build/bake" "$staging/.cache"
  cp .build/release/amb-server "$staging/"
  cp -a client/dist "$staging/client"
  cp -a config.toml amb bake gateway content deploy "$staging/"
  cp .build/bake/amb_bake_native .build/bake/libamb_bake_geometry.so "$staging/.build/bake/"
  cp .cache/bake-runtime.json "$staging/.cache/"
  # The Python toolchain is rebuilt by tools/bootstrap.py; the release only points at it.
  ln -s "$checkout/.venv" "$staging/.venv"
  find "$staging" -name __pycache__ -prune -exec rm -rf {} +
  printf '{"id": "%s", "commit": "%s", "dirty": %s, "built": "%s", "checkout": "%s"}\n' \
    "$id" "$(git rev-parse HEAD)" "$([[ -n $dirty ]] && echo true || echo false)" \
    "$(date -u +%FT%TZ)" "$checkout" >"$staging/release.json"
  # Bake jobs write under .cache; everything else in a release stays as built.
  find "$staging" -path "$staging/.cache" -prune -o -type f -exec chmod a-w {} +
  mv "$staging" "$releases/$id"
  echo "staged release $id${dirty:+ (from uncommitted changes)}"
}

start() {
  local current
  current="$(readlink -f "$home/current")"
  [[ -x "$current/amb-server" ]] || { echo "no current release in $home" >&2; return 1; }
  # Callers test start's status, which turns off set -e here: every step returns on failure.
  nix build nixpkgs#caddy --out-link "$home/caddy" || return 1
  if [[ ! -f "$plan" ]]; then
    (cd "$current" && python3 bake/run.py -m content.prepare --mode seeded --stakes off \
      --restricted-host-bake --assets "$assets" --output "$plan") || return 1
  fi
  for port in 80 443; do
    sudo iptables -C nixos-fw -p tcp --dport "$port" -j nixos-fw-accept 2>/dev/null ||
      sudo iptables -I nixos-fw -p tcp --dport "$port" -j nixos-fw-accept
  done
  run_unit ambergris-server "$state" "$current/amb-server" run --profile development \
    --config "$current/config.toml" --plan "$plan" --data "$world" --assets "$assets" \
    --client "$current/client" || return 1
  wait_for test -s "$keys/spectator.key" || return 1
  wait_for bash -c 'exec 3<>/dev/tcp/127.0.0.1/8080' || return 1
  run_unit ambergris-gateway "$current" python3 "$current/bake/run.py" -m gateway.service \
    --bake --restricted-host-bake --assets "$assets" || return 1
  run_unit ambergris-caddy "$current" -p AmbientCapabilities=CAP_NET_BIND_SERVICE \
    -p Environment="AMB_HOST=$host" -p Environment="AMB_ROOT=$current" \
    -p Environment="AMB_SPECTATOR_KEY=$(tr -d '[:space:]' <"$keys/spectator.key")" \
    "$home/caddy/bin/caddy" run --config "$current/deploy/Caddyfile" --adapter caddyfile ||
    return 1
  wait_for curl -sf -o /dev/null "https://$host/" || return 1
  echo "https://$host/ is up on release $(basename "$current")"
}

# The restored world under the new release must hold everything it held under the
# old one. Both restore a copy of the newest snapshot offline and are compared.
preflight() {
  local release="$1" snapshot probe old_server old_config
  snapshot="$(newest_snapshot)"
  [[ -n "$snapshot" ]] || return 0
  if [[ ! -L "$home/current" ]]; then
    echo "preflight: no current release to compare with (first deploy of an adopted world)"
    return 0
  fi
  old_server="$home/current/amb-server"
  old_config="$home/current/config.toml"
  probe="$(mktemp -d "$home/.preflight-XXXXXX")"
  cp "$snapshot" "$probe/"
  for side in old new; do
    local server="$old_server" config="$old_config"
    if [[ $side == new ]]; then
      server="$release/amb-server"
      config="$release/config.toml"
    fi
    mkdir "$probe/$side"
    if ! "$server" run --profile development --config "$config" --plan "$plan" \
      --data "$probe/$side" --catalog "$world" --assets "$assets" \
      --restore "$probe/$(basename "$snapshot")" --steps 0 --no-network --unpaced \
      --report "$probe/$side/report.json" >"$probe/$side/server.log" 2>&1; then
      echo "preflight: the $side release cannot restore $(basename "$snapshot")" >&2
      tail -5 "$probe/$side/server.log" >&2
      return 1
    fi
  done
  python3 deploy/preflight.py "$probe/old/report.json" "$probe/new/report.json" || return 1
  rm -rf "$probe"
}

backup() {
  local label="$1" snapshot target
  snapshot="$(newest_snapshot)"
  [[ -n "$snapshot" ]] || return 0
  target="$backups/$(date -u +%Y%m%d-%H%M%S)-$label"
  mkdir -p "$target/snapshots"
  cp -a "$snapshot" "$target/snapshots/"
  cp -a "$world/registry" "$world/scripts" "$world/keys" "$target/"
  cp -a "$state/.runtime" "$plan" "$target/"
  [[ -L "$home/current" ]] && readlink "$home/current" >"$target/release"
  echo "$target"
  ls -d "$backups"/*/ | sort | head -n -"$keep_backups" | xargs -r rm -rf
  if [[ -x "$home/backup-hook" ]]; then "$home/backup-hook" "$target"; fi
}

verify() {
  local current="$1" expected
  expected="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["id"])' \
    "$current/release.json")"
  sleep 5
  for unit in "${units[@]}"; do
    systemctl is-active --quiet "$unit" || { echo "$unit is not running" >&2; return 1; }
    [[ "$(systemctl show -p NRestarts --value "$unit")" == 0 ]] ||
      { echo "$unit restarted" >&2; return 1; }
  done
  [[ "$(basename "$(readlink -f "$home/current")")" == "$expected" ]] ||
    { echo "current does not point at $expected" >&2; return 1; }
  # The server routes GET only; a HEAD request is not the page.
  curl -sf -D - -o /dev/null "http://127.0.0.1:8080/" |
    grep -qi '^cross-origin-embedder-policy: require-corp' ||
    { echo "the game page lacks cross-origin isolation" >&2; return 1; }
  cmp -s <(curl -sf "http://127.0.0.1:8080/index.html") "$current/client/index.html" ||
    { echo "the server does not serve this release's client" >&2; return 1; }
  curl -sf -o /dev/null "https://$host/" || { echo "https://$host/ does not answer" >&2; return 1; }
  journalctl -u ambergris-server -o cat --since "-10min" | grep -q '"status":"running"' ||
    { echo "the server did not report a running world" >&2; return 1; }
}

deploy() {
  ensure_home
  local id="${1:-}" target previous
  [[ -n "$id" ]] || id="$(ls "$releases" | grep -v '^\.' | sort | tail -1)"
  target="$releases/$id"
  [[ -x "$target/amb-server" ]] || { echo "no release $id" >&2; exit 1; }
  preflight "$target"
  # A saved world restores across upgrades: rebake its assemblies under the release's
  # bake version and add the files viewers fetch. Both only add to the asset store.
  if [[ -n "$(newest_snapshot)" ]]; then
    (cd "$target" && python3 bake/run.py -m content.migrate --server "$target/amb-server" \
      --data "$world" --assets "$assets" --config "$target/config.toml" --restricted-host-bake)
  fi
  stop
  # The first deploy after adopt takes the world as its old host left it when stopped.
  if [[ -f "$home/adopt-from" ]]; then
    rsync -a "$(cat "$home/adopt-from")/" "$world/"
    rm "$home/adopt-from"
  fi
  backup "before-$id"
  previous="$(readlink "$home/current" 2>/dev/null || true)"
  [[ -z "$previous" ]] || ln -sfn "$previous" "$home/previous"
  ln -sfn "$target" "$home/current"
  if start && verify "$target"; then
    echo "deployed $id"
  else
    echo "release $id failed verification; rolling back" >&2
    rollback
    exit 1
  fi
}

rollback() {
  local previous last
  previous="$(readlink "$home/previous" 2>/dev/null || true)"
  [[ -n "$previous" ]] || { echo "no previous release to return to" >&2; exit 1; }
  last="$(ls -d "$backups"/*-before-*/ 2>/dev/null | sort | tail -1)"
  [[ -n "$last" ]] || { echo "no pre-deploy backup to return to" >&2; exit 1; }
  stop
  # As games do: back to the last backup before the deploy, on the old release.
  local abandoned="$backups/$(date -u +%Y%m%d-%H%M%S)-abandoned"
  mkdir -p "$abandoned"
  mv "$world/snapshots" "$abandoned/snapshots"
  mkdir "$world/snapshots"
  cp -a "$last/snapshots/." "$world/snapshots/"
  ln -sfn "$previous" "$home/current"
  rm "$home/previous"
  start
  echo "rolled back to $(basename "$previous") from $(basename "$last")"
}

# Copy a world hosted elsewhere into $AMB_HOME while it keeps running; the first
# deploy stops it and takes its final snapshot.
adopt() {
  [[ $# == 4 ]] || { echo "usage: deploy/host.sh adopt WORLD PLAN KEYS ASSETS" >&2; exit 2; }
  local source_world="$1" source_plan="$2" source_keys="$3" source_assets="$4"
  ensure_home
  [[ ! -e "$world" ]] || { echo "$world already exists" >&2; exit 1; }
  mkdir -p "$keys"
  cp "$source_plan" "$plan"
  cp -a "$source_keys/." "$keys/"
  rsync -a "$source_assets/" "$assets/"
  rsync -a "$source_world/" "$world/"
  realpath "$source_world" >"$home/adopt-from"
  echo "adopted $source_world into $home; the next deploy takes it over"
}

case "${1:-}" in
release) release ;;
deploy) deploy "${2:-}" ;;
rollback) rollback ;;
adopt) shift; adopt "$@" ;;
start) stop; start ;;
stop) stop ;;
status)
  echo "home $home, release $(basename "$(readlink -f "$home/current" 2>/dev/null || echo none)")"
  systemctl status --no-pager "${units[@]}" || true
  ;;
*) sed -n '2,13p' "$0" >&2; exit 2 ;;
esac
