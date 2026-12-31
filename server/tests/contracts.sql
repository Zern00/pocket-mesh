-- Run only against the isolated database created by tools/check_migrations.sh.
BEGIN;
DO $$
DECLARE
    author uuid;
    project uuid;
    asset uuid;
    version uuid;
    weights double precision[];
BEGIN
    INSERT INTO users (email, password_hash, display_name) VALUES ('test@example.test', 'fixture', 'Test')
        RETURNING id INTO author;
    INSERT INTO projects (owner_id, name) VALUES (author, 'Studio') RETURNING id INTO project;
    INSERT INTO project_members VALUES (project, author, 'owner');
    INSERT INTO assets (project_id, name, created_by) VALUES (project, 'Triangle', author)
        RETURNING id INTO asset;
    INSERT INTO asset_versions (asset_id, version_number, created_by, status, storage_key,
                                byte_size, content_sha256, triangle_count)
        VALUES (asset, 1, author, 'ready', 'triangle.glb', 388, repeat('a', 64), 1)
        RETURNING id INTO version;
    INSERT INTO annotations (asset_version_id, author_id, node_index, primitive_index,
                             triangle_index, barycentric, body)
        VALUES (version, author, 0, 0, 0, ARRAY[0.2,0.3,0.5], 'Check the normal');
    FOREACH weights SLICE 1 IN ARRAY ARRAY[[0.1,0.1,0.1],[0.2,NULL,0.8],[-1,1,1]]::double precision[] LOOP
        BEGIN
            UPDATE annotations SET barycentric = weights WHERE asset_version_id = version;
            RAISE EXCEPTION 'Invalid anchor accepted';
        EXCEPTION WHEN check_violation THEN NULL;
        END;
    END LOOP;
    INSERT INTO review_sessions (asset_version_id, host_id, expires_at)
        VALUES (version, author, now() + interval '1 hour');
    INSERT INTO asset_previews SELECT version, view_name, view_name || '.png'
        FROM unnest(ARRAY['front','back','left','right','angled']) AS view_name;
    INSERT INTO ai_jobs (project_id, user_id, kind, source_version_id)
        VALUES (project, author, 'index', version);
    BEGIN
        INSERT INTO ai_jobs (project_id, user_id, kind, source_version_id)
            VALUES (project, author, 'index', version);
        RAISE EXCEPTION 'Duplicate index job accepted';
    EXCEPTION WHEN unique_violation THEN NULL;
    END;
    INSERT INTO embedding_spaces VALUES ('fixture/v1', 3);
    INSERT INTO asset_embeddings VALUES (version, 'fixture/v1', 3, '[0.6,0,0.8]');
    BEGIN
        UPDATE asset_embeddings SET embedding = '[1,0]' WHERE asset_version_id = version;
        RAISE EXCEPTION 'Wrong vector dimension accepted';
    EXCEPTION WHEN check_violation THEN NULL;
    END;
    BEGIN
        INSERT INTO ai_jobs (project_id, user_id, kind, status, asset_name, input_storage_key)
            VALUES (project, author, 'generate', 'done', 'Generated', 'photo.png');
        RAISE EXCEPTION 'Completed job without result accepted';
    EXCEPTION WHEN check_violation THEN NULL;
    END;
END $$;
ROLLBACK;
