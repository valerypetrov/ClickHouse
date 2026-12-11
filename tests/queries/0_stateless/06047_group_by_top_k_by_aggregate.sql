-- `GROUP BY keys ORDER BY min(x) LIMIT n` filters the rows of the read by a bound that `n` groups seen so far do not exceed
-- (`enable_group_by_top_k_by_aggregate_dynamic_filtering`).

SET enable_group_by_top_k_by_aggregate_dynamic_filtering = 1;
-- The randomized settings that would disable the optimization or change what the assertions observe.
SET query_plan_enable_optimizations = 1;
SET query_plan_max_limit_for_top_k_optimization = 1000;
SET serialize_query_plan = 0;
SET enable_parallel_replicas = 0;
SET max_rows_to_group_by = 0;
SET optimize_aggregation_in_order = 0;
SET use_query_condition_cache = 0;
SET max_threads = 1;
SET max_block_size = 1024;
SET use_skip_indexes_on_data_read = 1;
-- The primary key pruning reads granule bounds of a key column that ascends.
SET force_primary_key_reverse_order = 0;
SET log_queries = 1;

DROP TABLE IF EXISTS t_top_k_agg;
DROP TABLE IF EXISTS t_top_k_agg_pk;
DROP TABLE IF EXISTS t_top_k_agg_replacing;

-- Every value of `t` is distinct, so the groups of the result are known.
CREATE TABLE t_top_k_agg (k UInt32, s String, t Int64, tt Int64, ts UInt64, n Nullable(Int64), f Float64)
ENGINE = MergeTree ORDER BY k SETTINGS index_granularity = 128;
INSERT INTO t_top_k_agg
SELECT number % 1000, repeat(toString(number % 1000), 20), (number * 7919) % 100000 - 50000, intDiv((number * 7919) % 100000, 97),
    1700000000000000 + (number * 7919) % 100000, if(number % 5 = 0, NULL, number), number / 3
FROM numbers(100000);

SELECT 'min';
SELECT k, min(t) AS v FROM t_top_k_agg GROUP BY k ORDER BY v LIMIT 5;

SELECT 'max descending';
SELECT k, max(t) AS v FROM t_top_k_agg GROUP BY k ORDER BY v DESC LIMIT 5;

SELECT 'offset';
SELECT k, min(t) AS v FROM t_top_k_agg GROUP BY k ORDER BY v LIMIT 3 OFFSET 4;

SELECT 'argMin';
SELECT k % 100 AS g, min(t) AS v, argMin(k, t) FROM t_top_k_agg GROUP BY g ORDER BY v LIMIT 3;

SELECT 'expression';
SELECT k, min(fromUnixTimestamp64Micro(ts, 'UTC')) AS v FROM t_top_k_agg GROUP BY k ORDER BY v LIMIT 3;

SELECT 'where';
SELECT k, min(t) AS v FROM t_top_k_agg WHERE s LIKE '7%' GROUP BY k ORDER BY v LIMIT 3;

SELECT 'two keys';
SELECT k % 7 AS a, substring(s, 1, 2) AS b, min(t) AS v FROM t_top_k_agg GROUP BY a, b ORDER BY v LIMIT 3;

SELECT 'ties: the values are known';
SELECT v, count() FROM (SELECT k, min(tt) AS v FROM t_top_k_agg GROUP BY k ORDER BY v LIMIT 150) GROUP BY v ORDER BY v;
SELECT
    (SELECT groupArray(v) FROM (SELECT k, min(tt) AS v FROM t_top_k_agg GROUP BY k ORDER BY v LIMIT 150))
    = (SELECT groupArray(v) FROM (SELECT k, min(tt) AS v FROM t_top_k_agg GROUP BY k ORDER BY v LIMIT 150)
       SETTINGS enable_group_by_top_k_by_aggregate_dynamic_filtering = 0);

SELECT 'empty';
SELECT k, min(t) AS v FROM t_top_k_agg WHERE k > 5000 GROUP BY k ORDER BY v LIMIT 3;

SELECT 'the same results without the optimization';
SELECT
    (SELECT groupArray((k, v)) FROM (SELECT k, min(t) AS v FROM t_top_k_agg GROUP BY k ORDER BY v LIMIT 7 OFFSET 2))
    = (SELECT groupArray((k, v)) FROM (SELECT k, min(t) AS v FROM t_top_k_agg GROUP BY k ORDER BY v LIMIT 7 OFFSET 2)
       SETTINGS enable_group_by_top_k_by_aggregate_dynamic_filtering = 0);

SELECT 'plan';
SELECT count() > 0 FROM (EXPLAIN actions = 1 SELECT k, min(t) AS v FROM t_top_k_agg GROUP BY k ORDER BY v LIMIT 5)
WHERE explain LIKE '%TopKByAggregateBound%';
SELECT count() > 0 FROM (EXPLAIN actions = 1 SELECT k, min(t) AS v FROM t_top_k_agg GROUP BY k ORDER BY v LIMIT 5)
WHERE explain LIKE '%Prewhere filter column:%\_\_topKFilter(t)%';
SELECT count() > 0 FROM (EXPLAIN actions = 1 SELECT k, min(fromUnixTimestamp64Micro(ts)) AS v FROM t_top_k_agg GROUP BY k ORDER BY v LIMIT 5)
WHERE explain LIKE '%Prewhere filter column:%\_\_topKFilter(fromUnixTimestamp64Micro(%';

SELECT 'not applied';
SELECT 'count', count() FROM (EXPLAIN SELECT k, min(t) AS v, count() FROM t_top_k_agg GROUP BY k ORDER BY v LIMIT 5) WHERE explain LIKE '%TopKByAggregateBound%';
SELECT 'max ascending', count() FROM (EXPLAIN SELECT k, max(t) AS v FROM t_top_k_agg GROUP BY k ORDER BY v LIMIT 5) WHERE explain LIKE '%TopKByAggregateBound%';
SELECT 'another min', count() FROM (EXPLAIN SELECT k, min(t) AS v, min(tt) FROM t_top_k_agg GROUP BY k ORDER BY v LIMIT 5) WHERE explain LIKE '%TopKByAggregateBound%';
SELECT 'HAVING', count() FROM (EXPLAIN SELECT k, min(t) AS v FROM t_top_k_agg GROUP BY k HAVING v % 2 = 0 ORDER BY v LIMIT 5) WHERE explain LIKE '%TopKByAggregateBound%';
SELECT 'WITH TOTALS', count() FROM (EXPLAIN SELECT k, min(t) AS v FROM t_top_k_agg GROUP BY k WITH TOTALS ORDER BY v LIMIT 5) WHERE explain LIKE '%TopKByAggregateBound%';
SELECT 'ROLLUP', count() FROM (EXPLAIN SELECT k, min(t) AS v FROM t_top_k_agg GROUP BY ROLLUP(k) ORDER BY v LIMIT 5) WHERE explain LIKE '%TopKByAggregateBound%';
SELECT 'second sort column', count() FROM (EXPLAIN SELECT k, min(t) AS v FROM t_top_k_agg GROUP BY k ORDER BY v, k LIMIT 5) WHERE explain LIKE '%TopKByAggregateBound%';
SELECT 'WITH TIES', count() FROM (EXPLAIN SELECT k, min(t) AS v FROM t_top_k_agg GROUP BY k ORDER BY v LIMIT 5 WITH TIES) WHERE explain LIKE '%TopKByAggregateBound%';
SELECT 'LIMIT BY', count() FROM (EXPLAIN SELECT k, min(t) AS v FROM t_top_k_agg GROUP BY k ORDER BY v LIMIT 1 BY k LIMIT 5) WHERE explain LIKE '%TopKByAggregateBound%';
SELECT 'Nullable', count() FROM (EXPLAIN SELECT k, min(n) AS v FROM t_top_k_agg GROUP BY k ORDER BY v LIMIT 5) WHERE explain LIKE '%TopKByAggregateBound%';
SELECT 'Float64', count() FROM (EXPLAIN SELECT k, min(f) AS v FROM t_top_k_agg GROUP BY k ORDER BY v LIMIT 5) WHERE explain LIKE '%TopKByAggregateBound%';
SELECT 'Float64 key', count() FROM (EXPLAIN SELECT f, min(t) AS v FROM t_top_k_agg GROUP BY f ORDER BY v LIMIT 5) WHERE explain LIKE '%TopKByAggregateBound%';
SELECT 'Nullable argMin', count() FROM (EXPLAIN SELECT k, min(t) AS v, argMin(n, t) FROM t_top_k_agg GROUP BY k ORDER BY v LIMIT 5) WHERE explain LIKE '%TopKByAggregateBound%';
SELECT 'may throw', count() FROM (EXPLAIN SELECT k, min(intDiv(t, k)) AS v FROM t_top_k_agg WHERE k != 0 GROUP BY k ORDER BY v LIMIT 5) WHERE explain LIKE '%TopKByAggregateBound%';
SELECT 'disabled', count() FROM (EXPLAIN SELECT k, min(t) AS v FROM t_top_k_agg GROUP BY k ORDER BY v LIMIT 5 SETTINGS enable_group_by_top_k_by_aggregate_dynamic_filtering = 0) WHERE explain LIKE '%TopKByAggregateBound%';

SELECT 'a filter that may throw is evaluated after the WHERE';
SELECT k, min(intDiv(t, k)) AS v FROM t_top_k_agg WHERE k != 0 GROUP BY k ORDER BY v LIMIT 3;

-- `FINAL` keeps the latest version of a row, which the bound must not drop.
CREATE TABLE t_top_k_agg_replacing (k UInt32, g UInt32, t Int64, v UInt32) ENGINE = ReplacingMergeTree(v) ORDER BY k;
SYSTEM STOP MERGES t_top_k_agg_replacing;
INSERT INTO t_top_k_agg_replacing SELECT number, number % 10, number, 1 FROM numbers(1000);
INSERT INTO t_top_k_agg_replacing SELECT number, number % 10, 1000 + number, 2 FROM numbers(1000);
SELECT 'FINAL';
SELECT g, min(t) AS m FROM t_top_k_agg_replacing FINAL GROUP BY g ORDER BY m LIMIT 3;
SELECT count() FROM (EXPLAIN SELECT g, min(t) AS m FROM t_top_k_agg_replacing FINAL GROUP BY g ORDER BY m LIMIT 3) WHERE explain LIKE '%TopKByAggregateBound%';

SELECT 'lightweight delete';
DELETE FROM t_top_k_agg WHERE k IN (SELECT k FROM t_top_k_agg GROUP BY k ORDER BY min(t) LIMIT 2);
SELECT k, min(t) AS v FROM t_top_k_agg GROUP BY k ORDER BY v LIMIT 3;

-- With `t` in the primary key after `k`, the granules of a `k` whose rows lie beyond the bound are skipped.
CREATE TABLE t_top_k_agg_pk (k UInt32, t Int64, s String) ENGINE = MergeTree ORDER BY (k, t) SETTINGS index_granularity = 128;
INSERT INTO t_top_k_agg_pk SELECT number % 100, (number * 7919) % 100000, repeat('x', 50) FROM numbers(100000);
SELECT 'primary key';
SELECT k, min(t) AS v FROM t_top_k_agg_pk GROUP BY k ORDER BY v LIMIT 3 SETTINGS log_comment = '06047_pk_on';
SELECT k, min(t) AS v FROM t_top_k_agg_pk GROUP BY k ORDER BY v LIMIT 3
SETTINGS log_comment = '06047_pk_off', enable_group_by_top_k_by_aggregate_dynamic_filtering = 0;

SYSTEM FLUSH LOGS query_log;
SELECT 'fewer rows are read';
SELECT
    (SELECT sum(read_rows) FROM system.query_log WHERE current_database = currentDatabase() AND type = 'QueryFinish' AND log_comment = '06047_pk_on')
    < (SELECT sum(read_rows) FROM system.query_log WHERE current_database = currentDatabase() AND type = 'QueryFinish' AND log_comment = '06047_pk_off');

DROP TABLE t_top_k_agg;
DROP TABLE t_top_k_agg_pk;
DROP TABLE t_top_k_agg_replacing;
