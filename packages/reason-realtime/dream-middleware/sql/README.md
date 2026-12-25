# Scoped action receipts (PostgreSQL)

This is a one-time, offline cutover, not startup DDL. The guard uses PostgreSQL transaction status functions (`txid_current`, `txid_status`); verify runtime access to both on the writer. Tested with PostgreSQL 16. Use a backup and rehearse on a copy. Do not mix old and new writers or dual-write.

## Staying on the unscoped ledger

No migration is required for UUID case changes. Upgrade all writers together:
new writers insert lowercase UUIDs and recognize existing mixed-case keys in
both generic and per-mutation tables. Native `uuid` uses the primary key.
For large `text` ledgers, have the owner add an expression index to avoid a
scan on each claim, e.g. `CREATE INDEX CONCURRENTLY ON _resync_actions
(lower(action_id));` (repeat for each active per-mutation table instead if
there is no generic table). The runtime does not create this index. Check
for previously duplicated case variants and reconcile ambiguous outcomes
before deployment; don't delete receipts that still have outstanding retries.

## Cutover

1. Stop accepting new work. **Drain or permanently retire every retry with an opaque, noncanonical or transformed legacy ID before switching**, including offline clients and queues. Never assign a new UUID to an old retry. Preserving arbitrary text does not associate it with a reformatted ID. If you cannot establish that these retries are gone, do not migrate.
2. **Stop all writers**, including workers, cleanup jobs and schema initializers; wait for in-flight transactions. Keep them stopped until verification. Use a separate owner/DDL role with full row visibility, in a fresh session. Set `search_path` to the trusted application schema and verify `SELECT current_schema();` for both migration and runtime roles. Both scripts run their own transaction with `row_security = off` so filtering fails rather than hiding receipts.
3. Check the legacy layout. An existing `_resync_actions` is authoritative and must have a single-column `action_id` primary key (`text` or `uuid`), standard metadata types, and no other global ID uniqueness or dependent foreign keys. If per-mutation tables also contain outstanding retries not covered by this generic ledger, drain them first. Without a generic table, reserve `_resync_actions_*` exclusively for legacy mutation tables with `action_id`; keep those originals intact through the rollback window.
4. From this directory run, replacing `app` with the intended schema:

   ```sh
   psql -X -v ON_ERROR_STOP=1 -c 'SET search_path TO app' -f scoped_actions.sql
   ```

5. Verify the key, grants and tombstone count (original generic row count, or distinct per-table IDs across all mutations). Existing generic table grants survive. Give the non-owner runtime schema `USAGE` and only `SELECT, INSERT, UPDATE` on `_resync_actions` and (for ordered commands) `_resync_command_cursors`; check inherited/default grants too. For example, `GRANT SELECT, INSERT, UPDATE ON app._resync_actions, app._resync_command_cursors TO app_runtime;`. Start only the scoped runtime. The old per-mutation tables are not active ledgers.

## Contract and retention

The sole ledger is `_resync_actions`, keyed by `(scope_hash, action_id)`. New installations use `action_id text`; upgrades keep the original type. `mutation_name text DEFAULT ''`, `status text DEFAULT 'ok'` (`ok` or `failed`), `processed_at timestamptz DEFAULT now()` and `scope_hash text` are required. `error_message text` and `request_hash text` are nullable.

- Scoped receipts require two 64-character lowercase hex hashes and a canonical lowercase hyphenated UUID (assigned version 1–8, RFC 9562 variant). Validate the original spelling before a PostgreSQL `uuid` cast, which normalizes input.
- Legacy rows have `scope_hash = ''` and `request_hash IS NULL`. The guard must reject matching IDs across all scopes using `scope_hash = '' AND lower(action_id::text) = $1` with a canonical UUID (partial index). These tombstones have no owner; never replay their status or message. Existing generic metadata stays in place. Per-mutation imports copy only IDs, coalesce exact duplicates and start their retention clock at migration.

Ordered sessions keep **one** `last_processed` position per scope in `_resync_command_cursors`, independently of the receipt ledger. Advance it in the claim transaction even for business rejections. Do not expire cursor rows with receipts. Retire one only after that authenticated scope can never be resumed or reused.

Only an operator should `DELETE` expired receipts. Retain successes, failures and tombstones beyond the maximum retry/offline horizon; review existing `processed_at` cleanup jobs before enabling them. Deletion permits execution again. If retries are unbounded, keep the rows until retries are permanently retired.

## Rollback

Quiesce all writers again and retire scoped retries. **Rollback refuses while any scoped receipt or command cursor remains.** Wait for safe expiry, retirement of all ordered scopes and operator cleanup; do not truncate or delete live state to force rollback. Use the same schema and DDL role:

```sh
psql -X -v ON_ERROR_STOP=1 -c 'SET search_path TO app' -f rollback_scoped_actions.sql
```

The script checks under an exclusive lock. Do not rename or repurpose the PK markers: `resync_provisioned_pk` drops the newly created generic table, restoring the original per-mutation layout (or no ledger on a fresh install); `resync_upgraded_pk` restores the generic `action_id` PK in place, retaining normalized legacy metadata, not custom PK names. Verify the original tables, grants and legacy runtime requirements before restarting old writers. On any error keep writers stopped and investigate.
