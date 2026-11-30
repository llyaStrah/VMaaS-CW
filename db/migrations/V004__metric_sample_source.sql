-- Each metric sample records where its value came from: 'prometheus' for real
-- scrapes, 'synthetic' for the demo fallback. Rows written before this column
-- existed are marked 'unknown' instead of being attributed to either source.
ALTER TABLE metric_samples ADD COLUMN IF NOT EXISTS source VARCHAR(24) NOT NULL DEFAULT 'unknown';
