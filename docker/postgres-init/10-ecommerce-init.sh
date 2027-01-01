#!/usr/bin/env bash
set -euo pipefail

psql_cmd=(psql -v ON_ERROR_STOP=1 --username "$POSTGRES_USER" --dbname "$POSTGRES_DB")

"${psql_cmd[@]}" <<'SQL'
CREATE EXTENSION IF NOT EXISTS pgcrypto;

CREATE OR REPLACE FUNCTION uuidv7()
RETURNS uuid
LANGUAGE sql
AS $$
  SELECT gen_random_uuid();
$$;
SQL

for file in \
  /seed-sql/premise.sql \
  /seed-sql/period.sql \
  /seed-sql/inventory.sql \
  /seed-sql/orders.sql \
  /seed-sql/generated/realtime.sql
do
  if [[ -s "$file" ]]; then
    echo "Applying $file"
    "${psql_cmd[@]}" -f "$file"
  else
    # Stopping here would leave out the files after this one as well, and the
    # container would restart with half a database.
    echo "Skipping $file: it is missing or empty" >&2
  fi
done
