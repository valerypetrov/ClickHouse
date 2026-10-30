#!/usr/bin/env bash
# Tags: no-random-settings, no-random-merge-tree-settings
# A partial index whose definition reads no session state stays readable when the server restarts with other settings.

CURDIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
# shellcheck source=../shell_config.sh
. "$CURDIR"/../shell_config.sh

dir="${CLICKHOUSE_TMP}/${CLICKHOUSE_TEST_UNIQUE_NAME}"
rm -rf "$dir"
mkdir -p "$dir"

# `greatest` is not known to read no session state, so the index of `t_dep` keeps the checks.
$CLICKHOUSE_LOCAL --path "$dir" -q "
SET allow_experimental_partial_skip_indexes = 1;
CREATE DATABASE d;
CREATE TABLE d.t_plain (flag UInt8, x UInt32, INDEX i x TYPE minmax GRANULARITY 1 WHERE flag = 1) ENGINE = MergeTree ORDER BY tuple() SETTINGS index_granularity = 10;
CREATE TABLE d.t_dep (flag UInt8, x UInt32, INDEX i x TYPE minmax GRANULARITY 1 WHERE greatest(flag, 0) = 1) ENGINE = MergeTree ORDER BY tuple() SETTINGS index_granularity = 10;
INSERT INTO d.t_plain SELECT number % 2, intDiv(number, 10) FROM numbers(1000);
INSERT INTO d.t_dep SELECT number % 2, intDiv(number, 10) FROM numbers(1000);
"

# Prints the count, or TOO_MANY_ROWS when the index of the part cannot be read.
read_index()
{
    local table=$1 condition=$2
    shift 2
    $CLICKHOUSE_LOCAL --path "$dir" "$@" -q "
        SELECT count() FROM d.$table WHERE $condition AND x = 5
        SETTINGS force_data_skipping_indices = 'i', max_rows_to_read = 10, use_skip_indexes_on_data_read = 0, use_query_condition_cache = 0
    " 2>&1 | grep -o -m1 -E '^[0-9]+$|TOO_MANY_ROWS'
}

echo 'written and read with the same settings'
read_index t_plain 'flag = 1'
read_index t_dep 'greatest(flag, 0) = 1'

echo 'read after a restart with another setting'
read_index t_plain 'flag = 1' --least_greatest_legacy_null_behavior=1
read_index t_dep 'greatest(flag, 0) = 1' --least_greatest_legacy_null_behavior=1
$CLICKHOUSE_LOCAL --path "$dir" --least_greatest_legacy_null_behavior=1 -q "
SELECT count() FROM d.t_dep WHERE greatest(flag, 0) = 1 AND x = 5 SETTINGS use_skip_indexes = 0;
SELECT count() FROM d.t_dep WHERE greatest(flag, 0) = 1 AND x = 5 SETTINGS use_skip_indexes = 1, use_skip_indexes_on_data_read = 0;
ALTER TABLE d.t_plain MATERIALIZE INDEX i SETTINGS mutations_sync = 2;
ALTER TABLE d.t_dep MATERIALIZE INDEX i SETTINGS mutations_sync = 2;
"

echo 'rewritten with that setting, read after a restart with the defaults'
read_index t_plain 'flag = 1'
read_index t_dep 'greatest(flag, 0) = 1'

rm -rf "$dir"
