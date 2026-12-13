-- Owner only. Do not grant the server role table access for this report.
-- psql -X "$OWNER_DB_URL" -v hand_uuid=xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx \
--   -f demos/poker/server/sql/diagnose.sql
\set ON_ERROR_STOP on
\pset pager off
BEGIN READ ONLY;
SET LOCAL search_path = pg_catalog, pg_temp;

-- A single AI move can produce multiple viewer frames in the same revision.
-- Project only the structured action fields, never the surrounding event.
SELECT DISTINCT ON (e.revision)
  h.hand_uuid, h.hand_number, e.revision,
  diagnostic->>'engine' AS engine,
  diagnostic->>'seat' AS seat,
  diagnostic->>'street' AS street,
  diagnostic->>'pot' AS pot,
  diagnostic->>'call' AS call,
  diagnostic->>'minimum' AS minimum,
  diagnostic->>'maximum' AS maximum,
  diagnostic->'sizes' AS sizes,
  diagnostic->>'choice' AS choice,
  diagnostic->>'model' AS model,
  diagnostic->>'adjustment' AS adjustment,
  diagnostic->>'action' AS action,
  diagnostic->>'requestMs' AS request_ms,
  diagnostic->>'pacingMs' AS pacing_ms,
  diagnostic->>'reason' AS reason
FROM river_room.hands h JOIN river_room.events e USING (game_id, hand_number)
WHERE h.hand_uuid = :'hand_uuid'::uuid AND e.diagnostic IS NOT NULL
ORDER BY e.revision, e.ordinal;
COMMIT;
