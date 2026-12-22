# Sourced by deploy-kelvin-data.sh and prewarm-mcp.sh (they define SSH and HOST).
# require_active SERVICE...: fails unless ssh works and every service answers exactly "active".
# The old check, `ssh ... is-active A B | grep -vx active && exit 1 || true`, passed when ssh failed
# and when every service was down: the pipeline's non-zero exit skipped the exit 1 (ABT #3944).
require_active() {
  local states svc state
  local -a lines
  # "|| true" runs on the BOX: is-active exits 3 for a stopped unit, which is an answer, while a
  # non-zero exit of ssh itself then only ever means the question was not answered.
  if ! states="$($SSH "$HOST" "systemctl is-active $* || true")"; then
    echo "could not ask $HOST whether $* are active (ssh failed)" >&2
    return 1
  fi
  mapfile -t lines <<<"$states"
  local i=0 bad=0
  for svc in "$@"; do
    state="${lines[$i]:-no answer}"
    [[ "$state" == active ]] || { echo "$svc is not active: $state" >&2; bad=1; }
    i=$((i + 1))
  done
  return $bad
}
