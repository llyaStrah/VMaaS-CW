-- Administrative management of projects, members, quotas and catalog.
-- projects, images and flavors gain updated_at, which the admin PATCH
-- endpoints maintain the same way orders already do.

ALTER TABLE projects ADD COLUMN IF NOT EXISTS updated_at TIMESTAMPTZ NOT NULL DEFAULT now();
ALTER TABLE images   ADD COLUMN IF NOT EXISTS updated_at TIMESTAMPTZ NOT NULL DEFAULT now();
ALTER TABLE flavors  ADD COLUMN IF NOT EXISTS updated_at TIMESTAMPTZ NOT NULL DEFAULT now();

-- The audit screen filters by action and orders by time, so this is the one
-- index the admin endpoints actually need; catalog and membership lookups are
-- already covered by their primary keys.
CREATE INDEX IF NOT EXISTS idx_audit_action_time ON audit_log(action, occurred_at DESC);

-- Project names are compared case-insensitively by the admin endpoints.
CREATE UNIQUE INDEX IF NOT EXISTS ux_projects_lower_name ON projects(lower(name));
