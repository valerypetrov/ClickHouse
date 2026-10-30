-- Tags: no-random-settings, no-random-merge-tree-settings, no-parallel-replicas, no-replicated-database
-- A partial index whose definition reads no setting and no time zone is used in any session; results never change.

SET allow_experimental_partial_skip_indexes = 1;
SET use_query_condition_cache = 0;
SET use_statistics_for_part_pruning = 0;
SET use_skip_indexes_on_data_read = 0;

DROP TABLE IF EXISTS t_plain;
DROP TABLE IF EXISTS t_writer;
DROP TABLE IF EXISTS t_dep;
DROP TABLE IF EXISTS t_dep_expr;
DROP TABLE IF EXISTS t_dep_cmp;
DROP TABLE IF EXISTS t_set_tz;
DROP TABLE IF EXISTS t_bound;
DROP TABLE IF EXISTS t_num_str;
DROP TABLE IF EXISTS t_case;

SELECT 'plain condition, other session settings';
CREATE TABLE t_plain (flag UInt8, s String, n Nullable(UInt8), x UInt32,
    INDEX i x TYPE minmax GRANULARITY 1 WHERE flag = 1,
    INDEX j x TYPE minmax GRANULARITY 1 WHERE s IN ('a', 'b') AND isNotNull(n))
ENGINE = MergeTree ORDER BY tuple() SETTINGS index_granularity = 10;
INSERT INTO t_plain SELECT number % 2, if(number % 3 = 0, 'a', 'c'), if(number % 5 = 0, NULL, 1), intDiv(number, 10) FROM numbers(1000);
SELECT trimLeft(explain) AS e FROM (EXPLAIN indexes = 1 SELECT count() FROM t_plain WHERE flag = 1 AND x = 5 SETTINGS session_timezone = 'Asia/Tokyo')
WHERE e LIKE 'Name:%' OR e LIKE 'Granules:%';
SELECT trimLeft(explain) AS e FROM (EXPLAIN indexes = 1 SELECT count() FROM t_plain WHERE flag = 1 AND x = 5 SETTINGS function_json_value_return_type_allow_complex = 1)
WHERE e LIKE 'Name:%' OR e LIKE 'Granules:%';
SELECT count() FROM t_plain WHERE flag = 1 AND x = 5 SETTINGS use_skip_indexes = 0;
SELECT count() FROM t_plain WHERE flag = 1 AND x = 5 SETTINGS force_data_skipping_indices = 'i', max_rows_to_read = 10;
SELECT count() FROM t_plain WHERE flag = 1 AND x = 5 SETTINGS force_data_skipping_indices = 'i', max_rows_to_read = 10, session_timezone = 'Asia/Tokyo';
SELECT count() FROM t_plain WHERE flag = 1 AND x = 5 SETTINGS force_data_skipping_indices = 'i', max_rows_to_read = 10, session_timezone = 'Pacific/Kiritimati';
SELECT count() FROM t_plain WHERE flag = 1 AND x = 5 SETTINGS force_data_skipping_indices = 'i', max_rows_to_read = 10, function_json_value_return_type_allow_complex = 1;
SELECT count() FROM t_plain WHERE flag = 1 AND x = 5 SETTINGS force_data_skipping_indices = 'i', max_rows_to_read = 10, output_format_decimal_trailing_zeros = 1;
SELECT count() FROM t_plain WHERE flag = 1 AND x = 5 SETTINGS force_data_skipping_indices = 'i', max_rows_to_read = 10, short_circuit_function_evaluation = 'disable';
SELECT count() FROM t_plain WHERE s IN ('a', 'b') AND isNotNull(n) AND x = 5 SETTINGS use_skip_indexes = 0;
SELECT count() FROM t_plain WHERE s IN ('a', 'b') AND isNotNull(n) AND x = 5 SETTINGS force_data_skipping_indices = 'j', max_rows_to_read = 10;
SELECT count() FROM t_plain WHERE s IN ('a', 'b') AND isNotNull(n) AND x = 5 SETTINGS force_data_skipping_indices = 'j', max_rows_to_read = 10, session_timezone = 'Pacific/Kiritimati';

SELECT 'plain condition, parts written in other time zones';
SET session_timezone = 'Pacific/Kiritimati';
CREATE TABLE t_writer (flag UInt8, x UInt32, INDEX i x TYPE minmax GRANULARITY 1 WHERE flag = 1) ENGINE = MergeTree ORDER BY tuple() SETTINGS index_granularity = 10;
INSERT INTO t_writer SELECT number % 2, intDiv(number, 10) FROM numbers(500);
SET session_timezone = 'America/Los_Angeles';
INSERT INTO t_writer SELECT number % 2, intDiv(number, 10) FROM numbers(500, 500);
SET session_timezone = '';
SELECT count() FROM t_writer WHERE flag = 1 AND x = 5 SETTINGS force_data_skipping_indices = 'i', max_rows_to_read = 10, session_timezone = 'Pacific/Kiritimati';
SELECT count() FROM t_writer WHERE flag = 1 AND x = 5 SETTINGS force_data_skipping_indices = 'i', max_rows_to_read = 10;
-- Merges and mutations run in the time zone of the server, whichever session asks for them.
SET session_timezone = 'Asia/Tokyo';
OPTIMIZE TABLE t_writer FINAL;
SET session_timezone = '';
SELECT count() FROM t_writer WHERE flag = 1 AND x = 5 SETTINGS force_data_skipping_indices = 'i', max_rows_to_read = 10, session_timezone = 'Pacific/Kiritimati';
SELECT count() FROM t_writer WHERE flag = 1 AND x = 5 SETTINGS force_data_skipping_indices = 'i', max_rows_to_read = 10, session_timezone = 'Asia/Tokyo';
SET session_timezone = 'Asia/Tokyo';
ALTER TABLE t_writer UPDATE x = x + 0 WHERE 1 SETTINGS mutations_sync = 2;
SET session_timezone = '';
SELECT count() FROM t_writer WHERE flag = 1 AND x = 5 SETTINGS force_data_skipping_indices = 'i', max_rows_to_read = 10, session_timezone = 'Pacific/Kiritimati';
SET session_timezone = 'America/Los_Angeles';
ALTER TABLE t_writer MATERIALIZE INDEX i SETTINGS mutations_sync = 2;
SET session_timezone = '';
SELECT count() FROM t_writer WHERE flag = 1 AND x = 5 SETTINGS force_data_skipping_indices = 'i', max_rows_to_read = 10, session_timezone = 'Pacific/Kiritimati';
SELECT count() FROM t_writer WHERE flag = 1 AND x = 5 SETTINGS force_data_skipping_indices = 'i', max_rows_to_read = 10, session_timezone = 'America/Los_Angeles';
SELECT count() FROM t_writer WHERE flag = 1 AND x = 5 SETTINGS force_data_skipping_indices = 'i', max_rows_to_read = 10;
SELECT count() FROM t_writer WHERE flag = 1 AND x = 5 SETTINGS use_skip_indexes = 0;

SELECT 'condition on a DateTime without its own time zone keeps the checks';
SET optimize_time_filter_with_preimage = 0;
CREATE TABLE t_dep (ts DateTime, x UInt32, INDEX i x TYPE minmax GRANULARITY 1 WHERE toDate(ts) = toDate('2023-06-07')) ENGINE = MergeTree ORDER BY tuple() SETTINGS index_granularity = 10;
INSERT INTO t_dep SELECT 1685923200 + number * 3600, intDiv(number, 10) FROM numbers(960);
SELECT count() FROM t_dep WHERE toDate(ts) = toDate('2023-06-07') AND x < 96 SETTINGS force_data_skipping_indices = 'i';
SELECT count() FROM t_dep WHERE toDate(ts) = toDate('2023-06-07') AND x < 96 SETTINGS force_data_skipping_indices = 'i', session_timezone = 'Pacific/Kiritimati'; -- { serverError INDEX_NOT_USED }
SELECT count() FROM t_dep WHERE toDate(ts) = toDate('2023-06-07') AND x < 96 SETTINGS use_skip_indexes = 0, session_timezone = 'Pacific/Kiritimati';
SELECT count() FROM t_dep WHERE toDate(ts) = toDate('2023-06-07') AND x < 96 SETTINGS use_skip_indexes = 1, session_timezone = 'Pacific/Kiritimati';
SELECT count() FROM t_dep WHERE toDate(ts) = toDate('2023-06-07') AND x < 96 SETTINGS use_skip_indexes = 1, use_skip_indexes_on_data_read = 1, session_timezone = 'Pacific/Kiritimati';
SET optimize_time_filter_with_preimage = 1;

SELECT 'indexed expression that reads the time zone';
SET session_timezone = 'UTC';
CREATE TABLE t_dep_expr (flag UInt8, s String, INDEX i toUnixTimestamp(toDateTime(s)) TYPE minmax GRANULARITY 1 WHERE flag = 1) ENGINE = MergeTree ORDER BY tuple() SETTINGS index_granularity = 10;
INSERT INTO t_dep_expr SELECT 1, toString(toDateTime(1699999200 + number * 3600, 'UTC')) FROM numbers(1000);
SET session_timezone = 'Pacific/Kiritimati';
SELECT count() FROM t_dep_expr WHERE flag = 1 AND toUnixTimestamp(toDateTime(s)) = 1700359200 SETTINGS use_skip_indexes = 0;
SELECT count() FROM t_dep_expr WHERE flag = 1 AND toUnixTimestamp(toDateTime(s)) = 1700359200 SETTINGS use_skip_indexes = 1;
SELECT count() FROM t_dep_expr WHERE flag = 1 AND toUnixTimestamp(toDateTime(s)) = 1700359200 SETTINGS use_skip_indexes = 1, use_skip_indexes_on_data_read = 1;
SET session_timezone = '';

SELECT 'string compared with a DateTime keeps the checks';
CREATE TABLE t_dep_cmp (d DateTime, x UInt32, INDEX i x TYPE minmax GRANULARITY 1 WHERE d >= '2023-11-16 00:00:00') ENGINE = MergeTree ORDER BY tuple() SETTINGS index_granularity = 10;
-- Two days away from the bound on either side, so the counts are the same in any time zone.
INSERT INTO t_dep_cmp SELECT 1700092800 + if(number < 500, -2, 2) * 86400 + number, number FROM numbers(1000);
SELECT count() FROM t_dep_cmp WHERE d >= '2023-11-16 00:00:00' AND x < 600 SETTINGS force_data_skipping_indices = 'i', max_rows_to_read = 100;
SELECT count() FROM t_dep_cmp WHERE d >= '2023-11-16 00:00:00' AND x < 600 SETTINGS force_data_skipping_indices = 'i', cast_string_to_date_time_mode = 'basic'; -- { serverError INDEX_NOT_USED }
SELECT count() FROM t_dep_cmp WHERE d >= '2023-11-16 00:00:00' AND x < 600 SETTINGS force_data_skipping_indices = 'i', session_timezone = 'Pacific/Kiritimati'; -- { serverError INDEX_NOT_USED }
SELECT count() FROM t_dep_cmp WHERE d >= '2023-11-16 00:00:00' AND x < 600 SETTINGS use_skip_indexes = 0, session_timezone = 'Pacific/Kiritimati';
SELECT count() FROM t_dep_cmp WHERE d >= '2023-11-16 00:00:00' AND x < 600 SETTINGS use_skip_indexes = 1, session_timezone = 'Pacific/Kiritimati';

SELECT 'IN set folded in the time zone of the definition';
SET session_timezone = 'Pacific/Kiritimati';
CREATE TABLE t_set_tz (s String, x UInt32, INDEX i x TYPE minmax GRANULARITY 1 WHERE s IN (toString(toDateTime(0)))) ENGINE = MergeTree ORDER BY tuple() SETTINGS index_granularity = 10;
SET session_timezone = '';
INSERT INTO t_set_tz SELECT if(number < 500, toString(toDateTime(0, 'Pacific/Kiritimati')), toString(toDateTime(0))), number FROM numbers(1000);
DETACH TABLE t_set_tz;
ATTACH TABLE t_set_tz;
SELECT count() FROM t_set_tz WHERE s IN (toString(toDateTime(0))) AND x = 700 SETTINGS use_skip_indexes = 0;
SELECT count() FROM t_set_tz WHERE s IN (toString(toDateTime(0))) AND x = 700 SETTINGS use_skip_indexes = 1;
SELECT count() FROM t_set_tz WHERE s IN (toString(toDateTime(0))) AND x = 700 SETTINGS use_skip_indexes = 1, use_skip_indexes_on_data_read = 1;

SELECT 'DateTime column bound to the time zone of the definition';
SET session_timezone = 'Pacific/Kiritimati';
CREATE TABLE t_bound (ts DateTime, x UInt8, INDEX i x TYPE minmax GRANULARITY 1 WHERE toHour(ts) = 3) ENGINE = MergeTree ORDER BY tuple() SETTINGS index_granularity = 10;
SET session_timezone = '';
INSERT INTO t_bound SELECT 1685923200 + number * 3600, 1 FROM numbers(960);
DETACH TABLE t_bound;
ATTACH TABLE t_bound;
SELECT count() FROM t_bound WHERE toHour(ts) = 3 AND x = 1 SETTINGS use_skip_indexes = 0;
SELECT count() FROM t_bound WHERE toHour(ts) = 3 AND x = 1 SETTINGS use_skip_indexes = 1;
SELECT count() FROM t_bound WHERE toHour(ts) = 3 AND x = 1 SETTINGS use_skip_indexes = 1, use_skip_indexes_on_data_read = 1;

SELECT 'string compared with a number keeps the checks';
-- Row 55 holds the double just below 0.1: only the fast float parser reads the literal as that value.
CREATE TABLE t_num_str (f Float64, x UInt32, INDEX i x TYPE minmax GRANULARITY 1 WHERE f = '0.1000000000000000055511151231257827021181583404541015625') ENGINE = MergeTree ORDER BY tuple() SETTINGS index_granularity = 10;
INSERT INTO t_num_str SELECT if(number = 55, reinterpretAsFloat64(toUInt64(4591870180066957721)), 0), intDiv(number, 10) FROM numbers(1000);
SELECT count() FROM t_num_str WHERE f = '0.1000000000000000055511151231257827021181583404541015625' AND x = 5 SETTINGS use_skip_indexes = 0, precise_float_parsing = 0;
SELECT count() FROM t_num_str WHERE f = '0.1000000000000000055511151231257827021181583404541015625' AND x = 5 SETTINGS use_skip_indexes = 1, precise_float_parsing = 0;
SELECT count() FROM t_num_str WHERE f = '0.1000000000000000055511151231257827021181583404541015625' AND x = 5 SETTINGS use_skip_indexes = 1, use_skip_indexes_on_data_read = 1, precise_float_parsing = 0;
SELECT count() FROM t_num_str WHERE f = '0.1000000000000000055511151231257827021181583404541015625' AND x = 5 SETTINGS force_data_skipping_indices = 'i', precise_float_parsing = 0; -- { serverError INDEX_NOT_USED }
SELECT count() FROM t_num_str WHERE f = '0.1000000000000000055511151231257827021181583404541015625' AND x = 5 SETTINGS force_data_skipping_indices = 'i', max_rows_to_read = 10;

SELECT 'case conversion reads no session state';
CREATE TABLE t_case (flag UInt8, s String, x UInt32,
    INDEX i lower(s) TYPE minmax GRANULARITY 1 WHERE flag = 1,
    INDEX j x TYPE minmax GRANULARITY 1 WHERE upper(s) = 'K005')
ENGINE = MergeTree ORDER BY tuple() SETTINGS index_granularity = 10;
SET session_timezone = 'Pacific/Kiritimati';
INSERT INTO t_case SELECT number % 2, concat('K', leftPad(toString(intDiv(number, 10)), 3, '0')), intDiv(number, 10) FROM numbers(1000);
SET session_timezone = '';
SELECT count() FROM t_case WHERE flag = 1 AND lower(s) = 'k005' SETTINGS use_skip_indexes = 0;
SELECT count() FROM t_case WHERE flag = 1 AND lower(s) = 'k005' SETTINGS force_data_skipping_indices = 'i', max_rows_to_read = 10;
SELECT count() FROM t_case WHERE flag = 1 AND lower(s) = 'k005' SETTINGS force_data_skipping_indices = 'i', max_rows_to_read = 10, session_timezone = 'Asia/Tokyo';
SELECT count() FROM t_case WHERE flag = 1 AND lower(s) = 'k005' SETTINGS force_data_skipping_indices = 'i', max_rows_to_read = 10, function_json_value_return_type_allow_complex = 1;
SELECT count() FROM t_case WHERE upper(s) = 'K005' AND x = 5 SETTINGS use_skip_indexes = 0;
SELECT count() FROM t_case WHERE upper(s) = 'K005' AND x = 5 SETTINGS force_data_skipping_indices = 'j', max_rows_to_read = 10;
SELECT count() FROM t_case WHERE upper(s) = 'K005' AND x = 5 SETTINGS force_data_skipping_indices = 'j', max_rows_to_read = 10, session_timezone = 'Asia/Tokyo';

DROP TABLE t_plain;
DROP TABLE t_writer;
DROP TABLE t_dep;
DROP TABLE t_dep_expr;
DROP TABLE t_dep_cmp;
DROP TABLE t_set_tz;
DROP TABLE t_bound;
DROP TABLE t_num_str;
DROP TABLE t_case;
