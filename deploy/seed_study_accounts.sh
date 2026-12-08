#!/usr/bin/env bash
# Creates one fresh account per study participant (p01..pNN), each with the
# friend "jack" already added, so every visitor starts from the same state.
#
# Usage: ./seed_study_accounts.sh https://your-split-url 20
# All accounts use the password below.
set -euo pipefail

BASE="${1:-http://localhost:8080}"
COUNT="${2:-20}"
PASS="study1234"

register() {  # prints "token user_id", or nothing if the user already exists
  curl -s -X POST "$BASE/auth/register" -H 'Content-Type: application/json' \
    -d "{\"username\":\"$1\",\"email\":\"$1@study.test\",\"password\":\"$PASS\"}" |
    python3 -c 'import sys,json; d=json.load(sys.stdin); print(d["token"], d["user_id"]) if "token" in d else None'
}

read -r _ JACK_ID < <(register jack) || true
if [ -z "${JACK_ID:-}" ]; then
  JACK_ID=$(curl -s -X POST "$BASE/auth/login" -H 'Content-Type: application/json' \
    -d "{\"login\":\"jack\",\"password\":\"$PASS\"}" |
    python3 -c 'import sys,json; print(json.load(sys.stdin)["user_id"])')
fi
echo "jack = user $JACK_ID"

for n in $(seq 1 "$COUNT"); do
  i=$(printf "%02d" "$n")
  u="p$i"
  if read -r TOKEN _ < <(register "$u") && [ -n "${TOKEN:-}" ]; then
    curl -s -o /dev/null -X POST "$BASE/friends" -H 'Content-Type: application/json' \
      -H "Authorization: Bearer $TOKEN" -d "{\"friend_user_id\":$JACK_ID}"
    echo "created $u (friend jack added)"
  else
    echo "skipped $u (already exists)"
  fi
  unset TOKEN
done
echo "Password for every account: $PASS"
