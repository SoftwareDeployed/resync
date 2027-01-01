-- Fresh database schema. Every chat query runs in a transaction with an
-- authenticated, transaction-local resync.chat_owner set by Visitor.ml.
-- Explicit predicates also apply to superusers and table owners.
-- The server keeps its guests in the tables of
-- packages/universal-reason-react/auth/sql/sessions.sql. Apply that file too.
-- No owner is empty. A pooled connection that has served somebody keeps an
-- empty resync.chat_owner, so a write that forgot to set it has to fail.
-- @table threads
-- @id_column id
CREATE TABLE threads (
  owner_key text NOT NULL DEFAULT current_setting('resync.chat_owner') CHECK (owner_key <> ''),
  id uuid NOT NULL DEFAULT gen_random_uuid(),
  title text NOT NULL DEFAULT 'New Chat',
  created_at timestamptz NOT NULL DEFAULT NOW(),
  updated_at timestamptz NOT NULL DEFAULT NOW(),
  PRIMARY KEY (owner_key, id)
);
CREATE INDEX threads_created_at ON threads (created_at);

-- @table messages
-- @id_column id
CREATE TABLE messages (
  owner_key text NOT NULL DEFAULT current_setting('resync.chat_owner') CHECK (owner_key <> ''),
  id uuid NOT NULL DEFAULT gen_random_uuid(),
  thread_id uuid NOT NULL,
  role text NOT NULL,
  content text NOT NULL DEFAULT '',
  created_at timestamptz NOT NULL DEFAULT NOW(),
  PRIMARY KEY (owner_key, id),
  FOREIGN KEY (owner_key, thread_id) REFERENCES threads(owner_key, id) ON DELETE CASCADE
);
CREATE INDEX messages_by_thread ON messages (owner_key, thread_id, created_at);

-- Only a digest of the snapshot link is stored. Parent deletion revokes it.
CREATE TABLE chat_snapshots (
  token_hash text PRIMARY KEY,
  owner_key text NOT NULL DEFAULT current_setting('resync.chat_owner') CHECK (owner_key <> ''),
  thread_id uuid NOT NULL,
  expires_at timestamptz NOT NULL,
  transcript jsonb NOT NULL,
  FOREIGN KEY (owner_key, thread_id) REFERENCES threads(owner_key, id) ON DELETE CASCADE
);
CREATE INDEX snapshots_by_thread ON chat_snapshots (owner_key, thread_id);
ALTER TABLE chat_snapshots ENABLE ROW LEVEL SECURITY;
CREATE POLICY publish_snapshot ON chat_snapshots FOR INSERT
  WITH CHECK (owner_key = current_setting('resync.chat_owner', true));
CREATE POLICY read_snapshot ON chat_snapshots FOR SELECT
  USING (token_hash = current_setting('resync.snapshot_hash', true) AND expires_at > now());

-- A subscription may precede an optimistic create. Recording a view can
-- never grant access to a different visitor's channel, even on UUID reuse.
CREATE TABLE active_thread_views (
  owner_key text NOT NULL DEFAULT current_setting('resync.chat_owner') CHECK (owner_key <> ''),
  thread_id uuid NOT NULL,
  viewed_at timestamptz NOT NULL DEFAULT NOW(),
  PRIMARY KEY (owner_key, thread_id)
);
CREATE INDEX views_by_age ON active_thread_views (viewed_at);

-- Restrict the runtime login even if an outdated query omits its owner filter.
ALTER TABLE threads ENABLE ROW LEVEL SECURITY;
ALTER TABLE messages ENABLE ROW LEVEL SECURITY;
ALTER TABLE active_thread_views ENABLE ROW LEVEL SECURITY;
CREATE POLICY chat_owner ON threads USING (owner_key = current_setting('resync.chat_owner',true));
CREATE POLICY chat_owner ON messages USING (owner_key = current_setting('resync.chat_owner',true));
CREATE POLICY chat_owner ON active_thread_views USING (owner_key = current_setting('resync.chat_owner',true));

-- Generic SQL action store requires a text PK (Visitor.Ledger hashes the
-- authenticated owner, mutation kind and client action id into this key).
CREATE TABLE IF NOT EXISTS _resync_actions (
  action_id text PRIMARY KEY,
  mutation_name text NOT NULL DEFAULT '',
  status text NOT NULL DEFAULT 'ok',
  processed_at timestamptz NOT NULL DEFAULT NOW(),
  error_message text
);
CREATE INDEX IF NOT EXISTS chat_action_age ON _resync_actions (processed_at);

/*
@query get_thread
SELECT id, title, EXTRACT(EPOCH FROM created_at) * 1000 AS created_at, EXTRACT(EPOCH FROM updated_at) * 1000 AS updated_at FROM threads WHERE id = $1 AND owner_key = current_setting('resync.chat_owner');
*/

/*
@query get_messages
SELECT id, thread_id, role, content, EXTRACT(EPOCH FROM created_at) * 1000 AS created_at FROM messages WHERE thread_id = $1 AND owner_key = current_setting('resync.chat_owner') ORDER BY created_at;
*/

/*
@mutation create_thread
INSERT INTO threads (id, title) VALUES ($1::uuid, $2);
*/

/*
@mutation add_message
INSERT INTO messages (id, thread_id, role, content)
VALUES ($1::uuid, $2::uuid, $3, $4);
*/

/*
@mutation update_message_content
UPDATE messages SET content = $2 WHERE id = $1::uuid AND owner_key = current_setting('resync.chat_owner');
*/

/*
@query get_threads
SELECT id, title, EXTRACT(EPOCH FROM updated_at) * 1000 AS updated_at FROM threads WHERE owner_key = current_setting('resync.chat_owner') ORDER BY updated_at DESC;
*/

/*
@mutation record_thread_view
INSERT INTO active_thread_views (thread_id) VALUES ($1::uuid) ON CONFLICT (owner_key, thread_id) DO UPDATE SET viewed_at = NOW();
*/

/*
@mutation delete_thread
DELETE FROM threads WHERE id = $1::uuid AND owner_key = current_setting('resync.chat_owner');
*/

/*
@mutation delete_all_threads
DELETE FROM threads WHERE owner_key = current_setting('resync.chat_owner');
*/

-- Generic @broadcast_to_views fans out to every row. Chat instead routes
-- both thread and message patches by the stored owner, including on DELETE
-- and during maintenance. Never put owner_key in the wire data.
CREATE OR REPLACE FUNCTION chat_channel(owner_id text, thread_uuid uuid)
RETURNS text LANGUAGE sql IMMUTABLE STRICT AS $$
  SELECT left(owner_id, 26) || '_' || thread_uuid::text
$$;

CREATE OR REPLACE FUNCTION chat_notify_thread() RETURNS trigger LANGUAGE plpgsql AS $$
DECLARE
  item threads;
  target uuid;
  payload text;
BEGIN
  IF TG_OP = 'DELETE' THEN item := OLD; ELSE item := NEW; END IF;
  payload := json_build_object('type', 'patch', 'table', 'threads', 'eventId', gen_random_uuid()::text, 'id', item.id,
    'action', TG_OP, 'data', CASE WHEN TG_OP <> 'DELETE' THEN json_build_object(
      'id', item.id, 'title', item.title, 'updated_at', extract(epoch FROM item.updated_at) * 1000) END)::text;
  FOR target IN
    SELECT item.id UNION SELECT thread_id FROM active_thread_views WHERE owner_key = item.owner_key
  LOOP
    PERFORM pg_notify(chat_channel(item.owner_key, target), payload);
  END LOOP;
  RETURN NULL;
END;
$$;
CREATE TRIGGER chat_notify_thread AFTER INSERT OR UPDATE OR DELETE ON threads
FOR EACH ROW EXECUTE FUNCTION chat_notify_thread();

CREATE OR REPLACE FUNCTION chat_notify_message() RETURNS trigger LANGUAGE plpgsql AS $$
DECLARE
  item messages;
  payload text;
BEGIN
  IF TG_OP = 'DELETE' THEN item := OLD; ELSE item := NEW; END IF;
  payload := json_build_object('type', 'patch', 'table', 'messages', 'eventId', gen_random_uuid()::text, 'id', item.id,
    'action', TG_OP, 'data', CASE WHEN TG_OP <> 'DELETE' THEN json_build_object(
      'id', item.id, 'thread_id', item.thread_id, 'role', item.role, 'content', item.content,
      'created_at', extract(epoch FROM item.created_at) * 1000) END)::text;
  PERFORM pg_notify(chat_channel(item.owner_key, item.thread_id), payload);
  RETURN NULL;
END;
$$;
CREATE TRIGGER chat_notify_message AFTER INSERT OR UPDATE OR DELETE ON messages
FOR EACH ROW EXECUTE FUNCTION chat_notify_message();

-- Run SELECT chat_expire() every minute from a scheduler even when the
-- application container is asleep. This schema assumes a dedicated chat DB.
CREATE OR REPLACE FUNCTION chat_expire() RETURNS void LANGUAGE plpgsql
SECURITY DEFINER SET search_path = pg_catalog, public, pg_temp AS $$
DECLARE cutoff timestamptz := NOW() - interval '24 hours';
BEGIN
  DELETE FROM active_thread_views WHERE viewed_at < cutoff;
  DELETE FROM threads WHERE created_at < cutoff;
  DELETE FROM _resync_actions WHERE processed_at < cutoff;
END;
$$;
REVOKE EXECUTE ON FUNCTION chat_expire() FROM PUBLIC;
