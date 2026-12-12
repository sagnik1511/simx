#!/bin/sh
set -eu

cluster=$(mktemp -d /tmp/simx-pg-test.XXXXXX)
trap 'status=$?; pg_ctl -D "$cluster/db" -m fast -w stop >/dev/null 2>&1 || true; rm -rf "$cluster"; exit "$status"' EXIT
initdb -D "$cluster/db" -A trust --no-locale --encoding=UTF8 >/dev/null
pg_ctl -D "$cluster/db" -l "$cluster/server.log" -o "-k $cluster -c listen_addresses=''" -w start >/dev/null

for database in simx_refdata simx_backoffice simx_marketdata; do
  createdb --host "$cluster" "$database"
done

export SIMX_HISTORY_DSN="host=$cluster dbname=postgres"
"$1" -m services.history --init
"$1" -B tests/partition_services.py
