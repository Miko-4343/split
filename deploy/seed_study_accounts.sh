#!/usr/bin/env bash
# Creates one fresh account per study participant, so every visitor starts
# from the same state. Each account gets:
#   - friends "jack" and "miha"
#   - a group "Dinner with Miha and Jack" with both of them in it
#     (needed for Task 1, the equal three-way split, and Task 2, claim items)
#
# Usage: ./seed_study_accounts.sh https://your-split-url [count] [prefix]
#   ./seed_study_accounts.sh https://debill.kosmiha.eu 20 s   -> s01..s20
# Accounts that already exist are skipped, never reset: use a new prefix
# for a clean set. All new accounts use the password below.
set -euo pipefail

BASE="${1:-http://localhost:8080}"
COUNT="${2:-20}"
PREFIX="${3:-s}"
PASS="study1234"
GROUP_NAME="Dinner with Miha and Jack"

json() { python3 -c "import sys,json; d=json.load(sys.stdin); print(d.get('$1',''))"; }

post() {  # post PATH JSON [TOKEN]
  curl -s -X POST "$BASE$1" -H 'Content-Type: application/json' \
    ${3:+-H "Authorization: Bearer $3"} -d "$2"
}

register() {  # prints the new user's token, or nothing if the name is taken
  post /auth/register "{\"username\":\"$1\",\"email\":\"$1@study.test\",\"password\":\"$PASS\"}" | json token
}

# Make sure the two friends exist; find their ids with the first new token.
register jack >/dev/null || true
register miha >/dev/null || true

for n in $(seq 1 "$COUNT"); do
  u="$PREFIX$(printf "%02d" "$n")"
  TOKEN=$(register "$u")
  if [ -z "$TOKEN" ]; then
    echo "skipped $u (already exists)"
    continue
  fi
  ids=()
  for f in jack miha; do
    fid=$(curl -s "$BASE/users/lookup?username=$f" -H "Authorization: Bearer $TOKEN" | json id)
    if [ -z "$fid" ]; then echo "could not find user $f"; exit 1; fi
    post /friends "{\"friend_user_id\":$fid}" "$TOKEN" >/dev/null
    ids+=("$fid")
  done
  gid=$(post /groups "{\"name\":\"$GROUP_NAME\"}" "$TOKEN" | json id)
  for fid in "${ids[@]}"; do
    post "/groups/$gid/members" "{\"user_id\":$fid}" "$TOKEN" >/dev/null
  done
  echo "created $u (friends jack, miha; group \"$GROUP_NAME\")"
done
echo "Password for every new account: $PASS"
