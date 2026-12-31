BEGIN;

CREATE TABLE refresh_tokens (
    digest bytea PRIMARY KEY,
    user_id uuid NOT NULL REFERENCES users(id) ON DELETE CASCADE,
    expires_at timestamptz NOT NULL,
    revoked_at timestamptz
);

-- Only successful resource creation responses are replayable. Never store auth responses.
CREATE TABLE creation_receipts (
    user_id uuid NOT NULL REFERENCES users(id) ON DELETE CASCADE,
    request_key uuid NOT NULL,
    operation_id text NOT NULL,
    request_digest bytea NOT NULL,
    response_status integer NOT NULL CHECK (response_status IN (201, 202)),
    response_body jsonb NOT NULL,
    created_at timestamptz NOT NULL DEFAULT now(),
    PRIMARY KEY (user_id, request_key)
);

ALTER TABLE asset_versions
    ADD COLUMN triangle_count bigint CHECK (triangle_count >= 0),
    ADD COLUMN failure_code text,
    ADD COLUMN index_status text NOT NULL DEFAULT 'missing_previews'
        CHECK (index_status IN ('missing_previews', 'queued', 'processing', 'ready', 'failed')),
    ADD CONSTRAINT index_requires_ready CHECK (status = 'ready' OR index_status = 'missing_previews'),
    ADD CONSTRAINT ready_metadata CHECK (
        status <> 'ready' OR (triangle_count IS NOT NULL AND storage_key IS NOT NULL
            AND byte_size IS NOT NULL AND byte_size > 0
            AND content_sha256 IS NOT NULL AND content_sha256 ~ '^[0-9a-f]{64}$')
    ) NOT VALID,
    ADD CONSTRAINT version_failure CHECK ((status = 'failed') = (failure_code IS NOT NULL)) NOT VALID;

ALTER TABLE annotations
    ADD COLUMN revision integer NOT NULL DEFAULT 1 CHECK (revision > 0),
    ALTER COLUMN barycentric TYPE double precision[] USING barycentric::double precision[],
    ADD CONSTRAINT valid_anchor CHECK (
        cardinality(barycentric) = 3 AND array_ndims(barycentric) = 1
        AND array_lower(barycentric, 1) = 1
        AND barycentric[1] IS NOT NULL AND barycentric[2] IS NOT NULL AND barycentric[3] IS NOT NULL
        AND 0 <= ALL(barycentric) AND 1 >= ALL(barycentric)
        AND abs(barycentric[1] + barycentric[2] + barycentric[3] - 1) <= 0.00001
    ) NOT VALID,
    ADD CONSTRAINT valid_note CHECK (length(body) BETWEEN 1 AND 4000 AND body ~ '[^[:space:]]') NOT VALID;

CREATE TABLE review_sessions (
    id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
    asset_version_id uuid NOT NULL REFERENCES asset_versions(id) ON DELETE CASCADE,
    host_id uuid NOT NULL REFERENCES users(id),
    created_at timestamptz NOT NULL DEFAULT now(),
    expires_at timestamptz NOT NULL,
    closed_at timestamptz,
    CHECK (expires_at > created_at)
);

CREATE TABLE asset_previews (
    asset_version_id uuid NOT NULL REFERENCES asset_versions(id) ON DELETE CASCADE,
    view_name text NOT NULL CHECK (view_name IN ('front', 'back', 'left', 'right', 'angled')),
    storage_key text NOT NULL,
    PRIMARY KEY (asset_version_id, view_name)
);

-- Compare vectors only within one space. Dimension changes require a new space id.
CREATE TABLE embedding_spaces (
    id text PRIMARY KEY CHECK (id ~ '^[a-zA-Z0-9._/-]{1,128}$'),
    dimension integer NOT NULL CHECK (dimension BETWEEN 1 AND 16000),
    UNIQUE (id, dimension)
);

CREATE TABLE asset_embeddings (
    asset_version_id uuid NOT NULL REFERENCES asset_versions(id) ON DELETE CASCADE,
    space_id text NOT NULL,
    dimension integer NOT NULL,
    embedding vector NOT NULL,
    PRIMARY KEY (asset_version_id, space_id),
    FOREIGN KEY (space_id, dimension) REFERENCES embedding_spaces(id, dimension),
    CHECK (vector_dims(embedding) = dimension AND abs(vector_norm(embedding) - 1) <= 0.00001)
);

-- Reindexing consumes five previews of an existing version. Generation creates a new asset.
CREATE TABLE ai_jobs (
    id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
    project_id uuid NOT NULL REFERENCES projects(id) ON DELETE CASCADE,
    user_id uuid NOT NULL REFERENCES users(id),
    kind text NOT NULL CHECK (kind IN ('index', 'generate')),
    source_version_id uuid REFERENCES asset_versions(id) ON DELETE CASCADE,
    input_storage_key text,
    asset_name text,
    result_version_id uuid REFERENCES asset_versions(id),
    status text NOT NULL DEFAULT 'queued'
        CHECK (status IN ('queued', 'running', 'postprocessing', 'done', 'failed', 'cancelled')),
    progress double precision CHECK (progress BETWEEN 0 AND 1),
    failure_code text,
    attempts integer NOT NULL DEFAULT 0 CHECK (attempts >= 0),
    created_at timestamptz NOT NULL DEFAULT now(),
    updated_at timestamptz NOT NULL DEFAULT now(),
    CHECK ((status = 'failed') = (failure_code IS NOT NULL)),
    CHECK (status <> 'done' OR progress IS NULL OR progress = 1),
    CHECK ((kind = 'generate' AND status = 'done') = (result_version_id IS NOT NULL)),
    CHECK (
        (kind = 'index' AND source_version_id IS NOT NULL AND input_storage_key IS NULL
            AND asset_name IS NULL AND status <> 'postprocessing')
        OR (kind = 'generate' AND source_version_id IS NULL AND input_storage_key IS NOT NULL
            AND asset_name IS NOT NULL)
    )
);
CREATE INDEX ai_jobs_claim_idx ON ai_jobs (created_at, id) WHERE status = 'queued';
CREATE UNIQUE INDEX one_active_index_job ON ai_jobs (source_version_id)
    WHERE kind = 'index' AND status IN ('queued', 'running');

COMMIT;
