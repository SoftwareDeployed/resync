-- The tables of AuthSession.Sql, for one application. Apply them to the schema
-- your server's role uses. A role that does not own them needs SELECT, INSERT,
-- UPDATE and DELETE on both tables and USAGE on the sequence.
CREATE TABLE IF NOT EXISTS resync_session (
  -- A hash of the token in the cookie, never the token itself.
  token_hash text PRIMARY KEY,
  user_id text NOT NULL,
  role text NOT NULL,
  expires_at timestamptz NOT NULL
);
CREATE INDEX IF NOT EXISTS resync_session_user_id ON resync_session (user_id);
CREATE INDEX IF NOT EXISTS resync_session_expiry ON resync_session (expires_at);

-- Numbers the sign-ins and the times when all sessions of a user were ended,
-- so that one can tell which came first.
CREATE SEQUENCE IF NOT EXISTS resync_session_order;

-- One row for each user who has signed in or whose sessions were ended. It
-- stays. ended_at is the number at which all sessions of that user were last
-- ended, or 0.
CREATE TABLE IF NOT EXISTS resync_session_user (
  user_id text PRIMARY KEY,
  ended_at bigint NOT NULL
);
