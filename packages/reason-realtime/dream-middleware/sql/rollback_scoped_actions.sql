-- Offline only. Never project scoped receipts onto an unscoped key.
BEGIN;
SET LOCAL row_security = off;

DO $rollback$
DECLARE
  target name := current_schema();
  marker name;
BEGIN
  PERFORM set_config('search_path', format('%I, pg_temp', target), true);
  EXECUTE format('LOCK TABLE %I._resync_actions IN ACCESS EXCLUSIVE MODE', target);
  EXECUTE format('LOCK TABLE %I._resync_command_cursors IN ACCESS EXCLUSIVE MODE', target);
  SELECT c.conname INTO STRICT marker
    FROM pg_constraint c
    JOIN pg_attribute s ON s.attrelid = c.conrelid AND s.attname = 'scope_hash'
    JOIN pg_attribute a ON a.attrelid = c.conrelid AND a.attname = 'action_id'
    WHERE c.conrelid = '_resync_actions'::regclass AND c.contype = 'p'
      AND c.conkey = ARRAY[s.attnum, a.attnum];

  IF EXISTS (SELECT FROM _resync_actions
             WHERE scope_hash IS DISTINCT FROM '' OR request_hash IS NOT NULL) THEN
    RAISE EXCEPTION 'Cannot roll back while scoped receipts exist';
  END IF;

  IF EXISTS (SELECT FROM _resync_command_cursors) THEN
    RAISE EXCEPTION 'Cannot roll back while command cursors exist';
  END IF;
  DROP TABLE _resync_command_cursors;

  IF marker = 'resync_provisioned_pk' THEN
    -- Legacy per-mutation tables were never modified.
    DROP TABLE _resync_actions;
  ELSIF marker = 'resync_upgraded_pk' THEN
    -- Dropping scope_hash also removes its dependent partial index and check.
    ALTER TABLE _resync_actions
      DROP CONSTRAINT resync_upgraded_pk,
      DROP CONSTRAINT resync_receipt_status,
      DROP COLUMN scope_hash,
      DROP COLUMN request_hash;
    ALTER TABLE _resync_actions ADD PRIMARY KEY (action_id);
  ELSE
    RAISE EXCEPTION 'Unknown scoped ledger primary key; refusing rollback';
  END IF;
END
$rollback$;
COMMIT;
