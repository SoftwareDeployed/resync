-- Offline, one time only. Read README.md before running either script.
BEGIN;
SET LOCAL row_security = off;

DO $migration$
DECLARE
  target name := current_schema();
  provisioned boolean;
  old_pk name;
  source name;
BEGIN
  -- Never pick up a ledger from a later search_path entry.
  PERFORM set_config('search_path', format('%I, pg_temp', target), true);
  provisioned := to_regclass(format('%I._resync_actions', target)) IS NULL;
  IF provisioned THEN
    CREATE TABLE _resync_actions (action_id text NOT NULL);
  ELSE
    LOCK TABLE _resync_actions IN ACCESS EXCLUSIVE MODE;
    SELECT c.conname INTO STRICT old_pk
      FROM pg_constraint c JOIN pg_attribute a ON a.attrelid = c.conrelid
      WHERE c.conrelid = '_resync_actions'::regclass AND c.contype = 'p'
        AND c.conkey = ARRAY[a.attnum] AND a.attname = 'action_id'
        AND a.atttypid IN ('uuid'::regtype, 'text'::regtype);
    EXECUTE format('ALTER TABLE _resync_actions DROP CONSTRAINT %I', old_pk);
  END IF;

  -- Also handle ledgers created before the legacy status columns were added.
  ALTER TABLE _resync_actions
    ADD COLUMN IF NOT EXISTS mutation_name text DEFAULT '',
    ADD COLUMN IF NOT EXISTS status text DEFAULT 'ok',
    ADD COLUMN IF NOT EXISTS processed_at timestamptz DEFAULT now(),
    ADD COLUMN IF NOT EXISTS error_message text,
    ADD COLUMN scope_hash text NOT NULL DEFAULT '',
    ADD COLUMN request_hash text;
  UPDATE _resync_actions SET
    mutation_name = coalesce(mutation_name, ''),
    status = coalesce(status, 'ok'),
    processed_at = coalesce(processed_at, now())
  WHERE mutation_name IS NULL OR status IS NULL OR processed_at IS NULL;

  ALTER TABLE _resync_actions
    ALTER COLUMN mutation_name SET DEFAULT '', ALTER COLUMN mutation_name SET NOT NULL,
    ALTER COLUMN status SET DEFAULT 'ok', ALTER COLUMN status SET NOT NULL,
    ALTER COLUMN processed_at SET DEFAULT now(), ALTER COLUMN processed_at SET NOT NULL,
    ALTER COLUMN error_message DROP NOT NULL,
    ALTER COLUMN scope_hash DROP DEFAULT,
    ADD CONSTRAINT resync_receipt_status CHECK (status IN ('ok', 'failed')),
    ADD CONSTRAINT resync_receipt_shape CHECK (
      (scope_hash = '' AND request_hash IS NULL) OR
      (scope_hash COLLATE "C" ~ '^[0-9a-f]{64}$' AND request_hash IS NOT NULL
       AND request_hash COLLATE "C" ~ '^[0-9a-f]{64}$'
       AND action_id::text COLLATE "C" ~ '^[0-9a-f]{8}-[0-9a-f]{4}-[1-8][0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$')
    );

  -- The PK name records whether rollback should remove or retain this table.
  IF provisioned THEN
    ALTER TABLE _resync_actions ADD CONSTRAINT resync_provisioned_pk
      PRIMARY KEY (scope_hash, action_id);
    -- Import only IDs. All old mutations sharing an ID need just one barrier.
    FOR source IN
      SELECT relname FROM pg_class JOIN pg_namespace ON pg_namespace.oid = relnamespace
      WHERE nspname = target AND relkind IN ('r', 'p')
        AND starts_with(relname::text, '_resync_actions_')
    LOOP
      EXECUTE format($import$
        INSERT INTO _resync_actions (scope_hash, action_id)
        SELECT '', action_id::text FROM %I.%I
        ON CONFLICT (scope_hash, action_id) DO NOTHING
      $import$, target, source);
    END LOOP;
  ELSE
    ALTER TABLE _resync_actions ADD CONSTRAINT resync_upgraded_pk
      PRIMARY KEY (scope_hash, action_id);
  END IF;
END
$migration$;

-- One high-water mark per ordered scope. Receipt expiry must not erase it.
CREATE TABLE _resync_command_cursors (
  scope_hash text PRIMARY KEY CHECK (scope_hash COLLATE "C" ~ '^[0-9a-f]{64}$'),
  last_processed bigint NOT NULL CHECK (last_processed > 0)
);

CREATE INDEX resync_legacy_action_id ON _resync_actions (lower(action_id::text))
  WHERE scope_hash = '';
COMMIT;
