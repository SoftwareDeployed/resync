-- PostgreSQL 16+. Apply explicitly as the trusted owner in a dedicated database:
-- psql -X -v ON_ERROR_STOP=1 "$OWNER_DB_URL" -f demos/poker/server/sql/poker.sql
-- Then grant ONLY these privileges to the separate server login (replace poker_app):
-- GRANT USAGE ON SCHEMA river_room TO poker_app;
-- GRANT EXECUTE ON FUNCTION river_room.save(jsonb), river_room.load(text),
--   river_room.summaries(text), river_room.replay(text, integer) TO poker_app;
-- The login must not own the schema, inherit the owner, or have table access.
-- Keep statement parameter logging disabled for this database and its clients.
BEGIN;
SET LOCAL search_path = pg_catalog, pg_temp;
CREATE SCHEMA IF NOT EXISTS river_room;
REVOKE ALL ON SCHEMA river_room FROM PUBLIC;

-- A closed game is a tombstone: even a delayed create cannot resurrect it.
CREATE TABLE IF NOT EXISTS river_room.games (
  id text PRIMARY KEY CHECK (id ~ '^[0-9a-f]{32}$'),
  revision integer NOT NULL CHECK (revision >= 0),
  checkpoint jsonb CHECK (jsonb_typeof(checkpoint) = 'object')
);

CREATE TABLE IF NOT EXISTS river_room.operations (
  game_id text NOT NULL REFERENCES river_room.games,
  operation text NOT NULL CHECK (operation ~ '^[0-9a-f]{32}$'),
  revision integer NOT NULL,
  fingerprint bytea NOT NULL,
  PRIMARY KEY (game_id, operation)
);

CREATE TABLE IF NOT EXISTS river_room.members (
  game_id text NOT NULL REFERENCES river_room.games,
  seat integer NOT NULL CHECK (seat BETWEEN 0 AND 5),
  -- NULL is a vacated seat. Keep the occupancy boundary without retaining
  -- a former player's credential digest after they leave.
  digest text UNIQUE CHECK (digest ~ '^[0-9a-f]{64}$'),
  joined_revision integer NOT NULL,
  PRIMARY KEY (game_id, seat)
);

-- A replacement occupant must never inherit the old occupant's hole cards.
-- Keep replay data independent of the private checkpoint and credential table.
CREATE TABLE IF NOT EXISTS river_room.events (
  game_id text NOT NULL REFERENCES river_room.games,
  seat integer NOT NULL,
  joined_revision integer NOT NULL,
  hand_number integer NOT NULL CHECK (hand_number > 0),
  revision integer NOT NULL,
  ordinal bigint NOT NULL,
  game jsonb NOT NULL,
  decision jsonb,
  PRIMARY KEY (game_id, seat, joined_revision, hand_number, revision, ordinal)
);

-- The UUID is a support reference, never a credential. Preserve existing
-- identifiers on repeated migrations, including hands still in progress.
CREATE TABLE IF NOT EXISTS river_room.hands (
  game_id text NOT NULL REFERENCES river_room.games,
  hand_number integer NOT NULL CHECK (hand_number > 0),
  hand_uuid uuid NOT NULL UNIQUE DEFAULT gen_random_uuid(),
  PRIMARY KEY (game_id, hand_number)
);

-- Keep owner-only diagnostics separate from the public decision object.
ALTER TABLE river_room.events ADD COLUMN IF NOT EXISTS diagnostic jsonb;
INSERT INTO river_room.hands (game_id, hand_number)
  SELECT DISTINCT game_id, hand_number FROM river_room.events
  ON CONFLICT (game_id, hand_number) DO NOTHING;

CREATE INDEX IF NOT EXISTS diagnostic_events ON river_room.events
  (game_id, hand_number, revision, ordinal) WHERE diagnostic IS NOT NULL;

-- The final frame is the source of truth for each viewer's hand summary.
CREATE INDEX IF NOT EXISTS settled_events ON river_room.events
  (game_id, seat, joined_revision, hand_number DESC, revision DESC, ordinal DESC)
  WHERE game->'handOver' = 'true'::jsonb;

CREATE OR REPLACE FUNCTION river_room.save(payload jsonb) RETURNS integer
LANGUAGE plpgsql SECURITY DEFINER SET search_path = pg_catalog, pg_temp AS $$
DECLARE
  gid text := payload->>'id';
  op text := payload->>'operation';
  expected integer := (payload->>'revision')::integer;
  snapshot jsonb := nullif(payload->'checkpoint', 'null'::jsonb);
  fingerprint bytea := sha256(convert_to(payload::text, 'UTF8'));
  diagnostic_data jsonb := nullif(payload->'diagnostic', 'null'::jsonb);
  prior river_room.operations%ROWTYPE;
  current_revision integer;
  closed boolean;
  frame record;
  view_game jsonb;
  viewer river_room.members%ROWTYPE;
BEGIN
  IF (jsonb_typeof(payload->'id') = 'string' AND gid ~ '^[0-9a-f]{32}$'
      AND jsonb_typeof(payload->'operation') = 'string' AND op ~ '^[0-9a-f]{32}$'
      AND jsonb_typeof(payload->'revision') = 'number' AND expected >= 0
      AND jsonb_typeof(payload->'members') = 'array'
      AND jsonb_typeof(payload->'events') = 'array'
      AND ((jsonb_typeof(snapshot) = 'object' AND payload->'members' <> '[]'::jsonb)
        OR (payload->'checkpoint' = 'null'::jsonb AND expected > 0
            AND payload->'members' = '[]'::jsonb AND payload->'events' = '[]'::jsonb))) IS NOT TRUE
  THEN RAISE EXCEPTION 'Invalid game change'; END IF;

  -- No arbitrary nested model output, prompts or snapshots in diagnostics.
  IF diagnostic_data IS NOT NULL THEN
    IF (jsonb_typeof(diagnostic_data) = 'object'
        AND diagnostic_data->>'engine' IN ('jev', 'local', 'fallback')
        AND jsonb_typeof(diagnostic_data->'sizes') = 'object'
        AND payload->'events' <> '[]'::jsonb) IS NOT TRUE
       OR diagnostic_data - ARRAY['engine','seat','street','pot','call','minimum','maximum',
          'sizes','choice','model','adjustment','action','requestMs','pacingMs','reason'] <> '{}'::jsonb
       OR EXISTS (SELECT FROM jsonb_each(diagnostic_data - 'sizes')
                  WHERE jsonb_typeof(value) IN ('array', 'object'))
       OR EXISTS (SELECT FROM jsonb_each(diagnostic_data->'sizes')
                  WHERE jsonb_typeof(value) <> 'number' OR value::text !~ '^[0-9]+$')
    THEN RAISE EXCEPTION 'Invalid action diagnostic'; END IF;
  END IF;

  -- Serialize creation races as well as updates. A retry after an ambiguous
  -- connection failure returns its original revision, even after later writes.
  IF expected = 0 THEN
    INSERT INTO river_room.games (id, revision) VALUES (gid, 0) ON CONFLICT DO NOTHING;
  END IF;
  SELECT revision, checkpoint IS NULL AND revision > 0 INTO current_revision, closed
    FROM river_room.games WHERE id = gid FOR UPDATE;
  SELECT * INTO prior FROM river_room.operations WHERE game_id = gid AND operation = op;
  IF FOUND THEN
    IF prior.fingerprint <> fingerprint THEN RAISE EXCEPTION 'Conflicting operation'; END IF;
    RETURN prior.revision;
  END IF;
  IF current_revision IS DISTINCT FROM expected OR closed THEN
    RAISE EXCEPTION 'Stale game change';
  END IF;

  UPDATE river_room.games SET revision = expected + 1, checkpoint = snapshot WHERE id = gid;
  INSERT INTO river_room.operations (game_id, operation, revision, fingerprint)
    VALUES (gid, op, expected + 1, fingerprint);

  UPDATE river_room.members m SET digest = NULL
    WHERE m.game_id = gid AND m.digest IS NOT NULL AND NOT EXISTS (
      SELECT FROM jsonb_array_elements(payload->'members') x
      WHERE (x->>'seat')::integer = m.seat AND x->>'digest' = m.digest
    );
  INSERT INTO river_room.members AS occupant (game_id, seat, digest, joined_revision)
    SELECT gid, CASE WHEN jsonb_typeof(x->'seat') = 'number' THEN (x->>'seat')::integer END,
           CASE WHEN jsonb_typeof(x->'digest') = 'string' THEN x->>'digest' END, expected + 1
    FROM jsonb_array_elements(payload->'members') x
    ON CONFLICT (game_id, seat) DO UPDATE
      SET digest = EXCLUDED.digest, joined_revision = EXCLUDED.joined_revision
      WHERE occupant.digest IS NULL;
  IF (SELECT count(*) FROM river_room.members WHERE game_id = gid AND digest IS NOT NULL)
      <> jsonb_array_length(payload->'members')
  THEN RAISE EXCEPTION 'Invalid membership'; END IF;

  FOR frame IN SELECT * FROM jsonb_array_elements(payload->'events') WITH ORDINALITY LOOP
    view_game := frame.value->'game';
    -- Redaction is performed by PokerProtocol, not by this storage layer.
    -- Reject obvious native snapshots rather than archiving the private deck.
    IF (jsonb_typeof(frame.value->'seat') = 'number'
        AND jsonb_typeof(view_game->'handNumber') = 'number'
        AND jsonb_typeof(view_game->'handOver') = 'boolean'
        AND (view_game->'handOver' = 'false'::jsonb OR
             (jsonb_typeof(view_game->'awardedPot') = 'number' AND jsonb_typeof(view_game->'result') = 'string'))
        AND coalesce(view_game->'deck', '[]'::jsonb) = '[]'::jsonb
        AND coalesce(view_game->'nextCard', '0'::jsonb) = '0'::jsonb
        AND coalesce(view_game->'rngSeed', '0'::jsonb) = '0'::jsonb
        AND (NOT (frame.value ? 'decision') OR jsonb_typeof(frame.value->'decision') = 'object')) IS NOT TRUE
    THEN RAISE EXCEPTION 'Invalid replay frame'; END IF;
    SELECT * INTO STRICT viewer FROM river_room.members
      WHERE game_id = gid AND seat = (frame.value->>'seat')::integer AND digest IS NOT NULL;
    INSERT INTO river_room.hands (game_id, hand_number)
      VALUES (gid, (view_game->>'handNumber')::integer)
      ON CONFLICT (game_id, hand_number) DO NOTHING;
    INSERT INTO river_room.events (game_id, seat, joined_revision, hand_number, revision, ordinal,
                                   game, decision, diagnostic)
      VALUES (gid, viewer.seat, viewer.joined_revision, (view_game->>'handNumber')::integer,
              expected + 1, frame.ordinality, view_game, frame.value->'decision', diagnostic_data);
  END LOOP;
  PERFORM pg_notify('river_room', json_build_object('id', gid, 'revision', expected + 1)::text);
  RETURN expected + 1;
END;
$$;

-- Native server only. Never forward this function's result to a browser.
CREATE OR REPLACE FUNCTION river_room.load(viewer_digest text) RETURNS jsonb
LANGUAGE sql STABLE SECURITY DEFINER SET search_path = pg_catalog, pg_temp AS $$
  SELECT jsonb_build_object('id', g.id, 'revision', g.revision, 'seat', m.seat,
    'checkpoint', g.checkpoint, 'members', (
      SELECT jsonb_agg(jsonb_build_object('seat', s.seat, 'digest', s.digest) ORDER BY s.seat)
      FROM river_room.members s WHERE s.game_id = g.id AND s.digest IS NOT NULL))
  FROM river_room.members m JOIN river_room.games g ON g.id = m.game_id
  WHERE m.digest = viewer_digest AND g.checkpoint IS NOT NULL
$$;

CREATE OR REPLACE FUNCTION river_room.summaries(viewer_digest text) RETURNS jsonb
LANGUAGE sql STABLE SECURITY DEFINER SET search_path = pg_catalog, pg_temp AS $$
  SELECT coalesce(jsonb_agg(jsonb_build_object('number', hand_number, 'uuid', hand_uuid,
    'pot', game->'awardedPot', 'result', game->'result') ORDER BY hand_number DESC), '[]'::jsonb)
  FROM (
    SELECT DISTINCT ON (hand_number) game_id, hand_number, game
    FROM river_room.members m JOIN river_room.events e USING (game_id, seat, joined_revision)
    WHERE m.digest = viewer_digest AND game->'handOver' = 'true'::jsonb
    ORDER BY hand_number DESC, revision DESC, ordinal DESC
  ) settled JOIN river_room.hands USING (game_id, hand_number)
$$;

CREATE OR REPLACE FUNCTION river_room.replay(viewer_digest text, number integer) RETURNS jsonb
LANGUAGE sql STABLE SECURITY DEFINER SET search_path = pg_catalog, pg_temp AS $$
  SELECT CASE WHEN bool_or(game->'handOver' = 'true'::jsonb) THEN
    jsonb_agg(jsonb_build_object('game', game) ||
      CASE WHEN decision IS NULL THEN '{}'::jsonb ELSE jsonb_build_object('decision', decision) END
      ORDER BY revision, ordinal)
    ELSE '[]'::jsonb END
  FROM river_room.members m JOIN river_room.events e USING (game_id, seat, joined_revision)
  WHERE m.digest = viewer_digest AND hand_number = number
$$;

REVOKE ALL ON ALL TABLES IN SCHEMA river_room FROM PUBLIC;
REVOKE ALL ON FUNCTION river_room.save(jsonb), river_room.load(text),
  river_room.summaries(text), river_room.replay(text, integer) FROM PUBLIC;
COMMIT;
