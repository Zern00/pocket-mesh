#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."

# No host mounts or published ports. The database and its socket live only in this container.
cat server/migrations/*.sql server/tests/contracts.sql | docker run --rm -i \
    --network none --user postgres --entrypoint bash pgvector/pgvector:0.8.6-pg17-bookworm \
    -euc '
        db=$(mktemp -d)
        initdb -D "$db" --auth-local=trust --auth-host=reject >/dev/null
        pg_ctl -D "$db" -o "-k /tmp -h \"\"" -w start >/dev/null
        psql -h /tmp -d postgres -v ON_ERROR_STOP=1 -X
        pg_ctl -D "$db" -m fast -w stop >/dev/null
    '
