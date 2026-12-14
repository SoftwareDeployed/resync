#!/bin/sh
# Only sourced by the PostgreSQL image when creating a fresh poker-data volume.
# Keep the schema owned by postgres. The game can only call its four routines.
psql -X -v ON_ERROR_STOP=1 --username "$POSTGRES_USER" --dbname "$POSTGRES_DB" <<'SQL'
CREATE ROLE poker_app LOGIN;
GRANT USAGE ON SCHEMA river_room TO poker_app;
GRANT EXECUTE ON FUNCTION river_room.save(jsonb), river_room.load(text),
  river_room.summaries(text), river_room.replay(text, integer) TO poker_app;
SQL

# The development image runs as uid 0. Map that OS identity to poker_app
# only, never to the database owner. The DB has no network interface.
printf '%s\n' 'poker root poker_app' >> "$PGDATA/pg_ident.conf"
printf '%s\n' 'local poker poker_app peer map=poker' 'local all postgres peer' > "$PGDATA/pg_hba.conf"
