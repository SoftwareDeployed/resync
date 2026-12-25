#!/usr/bin/env bash
set -euo pipefail

if [[ $# != 1 || ! -f $1 || ! -x $1 ]]; then
  echo "usage: bash $0 <built-test-executable>" >&2
  exit 2
fi
exe=$1
[[ $exe == */* ]] || exe=./$exe
if (( EUID == 0 )); then
  echo 'Run this test as a non-root user.' >&2
  exit 2
fi
for tool in initdb pg_ctl psql; do command -v "$tool" >/dev/null; done
sql=$(cd "$(dirname "$0")/../../sql" && pwd)
for var in "${!PG@}"; do unset "$var"; done
unset DB_URL DATABASE_URL
export LC_ALL=C PGPORT=5432 PGDATABASE=postgres PGUSER=resync_test
umask 077
tmp=$(mktemp -d /tmp/resync-pg.XXXXXXXX)
export PGHOST="$tmp" RESYNC_TEST_SOCKET="$tmp"
data=$tmp/data
cleanup() {
  if [[ -f $data/postmaster.pid ]]; then
    pg_ctl -D "$data" -m immediate -w stop >/dev/null || return 1
  fi
  rm -rf -- "$tmp"
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM
initdb -D "$data" -U fixture_owner --auth-local=trust --auth-host=reject --no-locale -E UTF8 >/dev/null
pg_ctl -D "$data" -l "$tmp/server.log" -w start \
  -o "-c listen_addresses='' -k $tmp -p $PGPORT" >/dev/null || {
  tail "$tmp/server.log" >&2
  exit 1
}

legacy=019ebb8d-9185-74d6-a7b7-000000000001
db() {
  psql -XqAt -U fixture_owner -v ON_ERROR_STOP=1 -v legacy="$legacy" "$@"
}
expect() {
  local actual
  actual=$(db -c "$1")
  if [[ $actual != "$2" ]]; then
    echo "$layout: expected '$2', got '$actual' for $1" >&2
    exit 1
  fi
}
rollback() { db -c 'SET search_path TO public' -f "$sql/rollback_scoped_actions.sql"; }
refuse_rollback() {
  if rollback >"$tmp/rollback.log" 2>&1 || ! grep -Fq "Cannot roll back while $1 exist" "$tmp/rollback.log"; then
    echo "Expected rollback to refuse live $1" >&2
    tail "$tmp/rollback.log" >&2
    exit 1
  fi
}

db <<'SQL'
CREATE ROLE resync_test LOGIN;
REVOKE CREATE, TEMP ON DATABASE postgres FROM PUBLIC;
REVOKE CREATE ON SCHEMA public FROM PUBLIC;
GRANT USAGE ON SCHEMA public TO resync_test;
CREATE TABLE public.test_effects (n integer PRIMARY KEY, total integer NOT NULL);
GRANT SELECT, INSERT, UPDATE ON public.test_effects TO resync_test;
CREATE FUNCTION public.expire_test_receipt() RETURNS integer
LANGUAGE plpgsql SECURITY DEFINER SET search_path = pg_catalog, pg_temp AS $$
DECLARE expired integer;
BEGIN
  DELETE FROM public._resync_actions WHERE scope_hash <> ''
    AND action_id::text = '019ebb8d-9185-74d6-a7b7-000000000007';
  GET DIAGNOSTICS expired = ROW_COUNT;
  RETURN expired;
END $$;
REVOKE ALL ON FUNCTION public.expire_test_receipt() FROM PUBLIC;
GRANT EXECUTE ON FUNCTION public.expire_test_receipt() TO resync_test;
SQL

# Replay pre-upgrade receipts as the DML-only role, without scoped migration.
for layout in uuid text; do
  for table in _resync_actions _resync_actions_save; do
    db -v ledger="$table" -v id_type="$layout" <<'SQL'
CREATE TABLE :ledger (
  action_id :id_type PRIMARY KEY, mutation_name text NOT NULL DEFAULT 'save',
  status text NOT NULL DEFAULT 'ok', processed_at timestamptz NOT NULL DEFAULT NOW(),
  error_message text
);
INSERT INTO :ledger (action_id, status, error_message) VALUES
  ('019EBB8D-9185-74D6-A7B7-000000000001', 'ok', NULL),
  ('019EBb8d-9185-74D6-a7B7-000000000002', 'failed', 'prior rejection');
GRANT SELECT, INSERT, UPDATE ON :ledger TO resync_test;
SQL
    "$exe" spellings
    expect "SELECT count(*) FROM $table" 2
    db -c "DROP TABLE $table"
  done
done

for layout in uuid text per_mutation; do
  echo "Testing $layout migration"
  if [[ $layout == per_mutation ]]; then
    db <<'SQL'
CREATE TABLE _resync_actions_a (action_id text PRIMARY KEY);
CREATE TABLE _resync_actions_b (action_id text PRIMARY KEY);
INSERT INTO _resync_actions_a VALUES (upper(:'legacy'));
INSERT INTO _resync_actions_b VALUES (upper(:'legacy'));
SQL
  else
    db -v id_type="$layout" <<'SQL'
CREATE TABLE _resync_actions (action_id :id_type PRIMARY KEY, status text, error_message text);
INSERT INTO _resync_actions VALUES (:'legacy', 'failed', 'private legacy message');
GRANT SELECT, INSERT, UPDATE ON _resync_actions TO resync_test;
SQL
  fi
  db -c 'SET search_path TO public' -f "$sql/scoped_actions.sql"
  expect "SELECT count(*), count(*) FILTER (WHERE scope_hash = '' AND request_hash IS NULL
    AND lower(action_id::text) = '$legacy') FROM _resync_actions" '1|1'
  if [[ $layout == per_mutation ]]; then
    db -c 'GRANT SELECT, INSERT, UPDATE ON _resync_actions TO resync_test'
  else
    expect 'SELECT status, error_message FROM _resync_actions' 'failed|private legacy message'
  fi
  # Legacy IDs are preserved, but scoped rows require the same version
  # and variant as the public UUID parser, even on a text ledger.
  for invalid in 019ebb8d-9185-04d6-a7b7-000000000001 019ebb8d-9185-74d6-c7b7-000000000001; do
    if db -c "INSERT INTO _resync_actions (scope_hash, action_id, request_hash)
      VALUES (repeat('a',64), '$invalid', repeat('b',64))" >"$tmp/invalid.log" 2>&1 ||
        ! grep -Fq 'resync_receipt_shape' "$tmp/invalid.log"; then
      echo "$layout: expected scoped UUID constraint to reject $invalid" >&2
      exit 1
    fi
  done
  db -c 'GRANT SELECT, INSERT, UPDATE ON _resync_command_cursors TO resync_test'
  db -c 'TRUNCATE test_effects'
  "$exe" exercise
  expect 'SELECT last_processed FROM _resync_command_cursors' 2
  db -c "DELETE FROM _resync_actions WHERE action_id::text = '019ebb8d-9185-74d6-a7b7-000000000008'"
  "$exe" restart

  refuse_rollback 'scoped receipts'
  # Simulate operator expiry only after all clients and retries have drained.
  db -c "DELETE FROM _resync_actions WHERE scope_hash <> ''"
  refuse_rollback 'command cursors'
  db -c 'DELETE FROM _resync_command_cursors'
  rollback
  expect "SELECT to_regclass('public._resync_command_cursors') IS NULL" t
  if [[ $layout == per_mutation ]]; then
    expect "SELECT to_regclass('public._resync_actions') IS NULL" t
    for table in _resync_actions_a _resync_actions_b; do
      expect "SELECT action_id = upper('$legacy') FROM $table" t
    done
  else
    expect 'SELECT action_id, pg_typeof(action_id), status, error_message FROM _resync_actions' \
      "$legacy|$layout|failed|private legacy message"
    expect "SELECT pg_get_constraintdef(oid) FROM pg_constraint
      WHERE conrelid = '_resync_actions'::regclass AND contype = 'p'" 'PRIMARY KEY (action_id)'
    "$exe" legacy
    db -c 'DROP TABLE _resync_actions'
  fi
done
