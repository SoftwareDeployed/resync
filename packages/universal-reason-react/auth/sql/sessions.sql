-- The tables of AuthSession.Sql, for one application. Apply them to the schema
-- your server's role uses, and again after an update: what is there stays. A
-- role that does not own them needs SELECT, INSERT, UPDATE and DELETE on the
-- tables and USAGE on the sequence.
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

-- One row for each guest: a visitor without an account whom the application
-- remembers. It goes when that browser signs in or out, and some time after it
-- has expired. Tables of the application may refer to guest_id.
CREATE TABLE IF NOT EXISTS resync_guest (
  token_hash text PRIMARY KEY,
  guest_id text NOT NULL UNIQUE,
  expires_at timestamptz NOT NULL
);
CREATE INDEX IF NOT EXISTS resync_guest_expiry ON resync_guest (expires_at);
