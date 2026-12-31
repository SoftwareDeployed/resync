-- The command ledger, which the poker server requires when it starts. The
-- PostgreSQL image runs this for a new poker-data volume only. For an older one
-- see "Run with Docker" in demos/poker/README.md.
CREATE SCHEMA ledger;
SET search_path TO ledger;
\i /ledger/scoped_actions.sql
GRANT USAGE ON SCHEMA ledger TO poker_app;
GRANT SELECT, INSERT, UPDATE ON _resync_actions, _resync_command_cursors TO poker_app;
ALTER ROLE poker_app SET search_path TO ledger;
