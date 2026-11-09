-- Tags: no-fasttest
-- Tag no-fasttest: PromQL needs ANTLR4, which is disabled in the fast-test build.

-- Tests the PromQL function `info`. Every expected result was produced by Prometheus v3.5.0
-- (with --enable-feature=promql-experimental-functions) on the same samples.

SET enable_time_series_table = 1;
SET session_timezone = 'UTC';
-- A fuzzed rerun inherits log_comment and can hide the original error text.
SET ast_fuzzer_runs = 0;

SELECT '-- info metrics joined on instance and job, data label matchers, custom __name__ (promql/info_test.go)';
DROP TABLE IF EXISTS ts_a;
CREATE TABLE ts_a ENGINE = TimeSeries;
INSERT INTO ts_a (metric_name, tags, samples) VALUES
    ('metric', map('instance', 'a', 'job', '1', 'label', 'value'), [(toDateTime64(0, 3), 0), (toDateTime64(300, 3), 1), (toDateTime64(600, 3), 2)]),
    ('metric_not_matching_target_info', map('instance', 'a', 'job', '2', 'label', 'value'), [(toDateTime64(0, 3), 0), (toDateTime64(300, 3), 1), (toDateTime64(600, 3), 2)]),
    ('metric_with_overlapping_label', map('data', 'base', 'instance', 'a', 'job', '1', 'label', 'value'), [(toDateTime64(0, 3), 0), (toDateTime64(300, 3), 1), (toDateTime64(600, 3), 2)]),
    ('target_info', map('another_data', 'another info', 'data', 'info', 'instance', 'a', 'job', '1'), [(toDateTime64(0, 3), 1), (toDateTime64(300, 3), 1), (toDateTime64(600, 3), 1)]),
    ('build_info', map('build_data', 'build', 'instance', 'a', 'job', '1'), [(toDateTime64(0, 3), 1), (toDateTime64(300, 3), 1), (toDateTime64(600, 3), 1)]),
    ('conflicting_meta', map('build_data', 'other', 'instance', 'a', 'job', '1'), [(toDateTime64(0, 3), 1), (toDateTime64(300, 3), 1), (toDateTime64(600, 3), 1)]),
    ('nolabels', map('x', 'y'), [(toDateTime64(0, 3), 0), (toDateTime64(300, 3), 1), (toDateTime64(600, 3), 2)]),
    ('metric_withdata', map('instance', 'a', 'job', '1'), [(toDateTime64(0, 3), 5), (toDateTime64(300, 3), 5), (toDateTime64(600, 3), 5)]),
    ('metric_withdata', map('data', 'info', 'instance', 'a', 'job', '1'), [(toDateTime64(0, 3), 6), (toDateTime64(300, 3), 6), (toDateTime64(600, 3), 6)]);
SELECT 'info(metric, {data=~".+"}) from 0 to 600 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_a, 'info(metric, {data=~".+"})', 0, 600, 300) ORDER BY tags;
SELECT 'info(metric) from 0 to 600 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_a, 'info(metric)', 0, 600, 300) ORDER BY tags;
SELECT 'info(metric_not_matching_target_info) from 0 to 600 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_a, 'info(metric_not_matching_target_info)', 0, 600, 300) ORDER BY tags;
SELECT 'info(metric, {non_existent=~".+"}) from 0 to 600 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_a, 'info(metric, {non_existent=~".+"})', 0, 600, 300) ORDER BY tags;
SELECT 'info(metric, {data=~".+", non_existent=~".*"}) from 0 to 600 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_a, 'info(metric, {data=~".+", non_existent=~".*"})', 0, 600, 300) ORDER BY tags;
SELECT 'info(metric_with_overlapping_label) from 0 to 600 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_a, 'info(metric_with_overlapping_label)', 0, 600, 300) ORDER BY tags;
SELECT 'info(metric, {__name__="target_info"}) from 0 to 600 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_a, 'info(metric, {__name__="target_info"})', 0, 600, 300) ORDER BY tags;
SELECT 'info(metric, {__name__="non_existent"}) from 0 to 600 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_a, 'info(metric, {__name__="non_existent"})', 0, 600, 300) ORDER BY tags;
SELECT 'info(metric, {__name__="non_existent", data=~".+"}) from 0 to 600 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_a, 'info(metric, {__name__="non_existent", data=~".+"})', 0, 600, 300) ORDER BY tags;
SELECT 'info(metric, {__name__="build_info"}) from 0 to 600 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_a, 'info(metric, {__name__="build_info"})', 0, 600, 300) ORDER BY tags;
SELECT 'info(metric, {__name__=~".+_info"}) from 0 to 600 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_a, 'info(metric, {__name__=~".+_info"})', 0, 600, 300) ORDER BY tags;
SELECT 'info(build_info, {__name__=~".+_info", build_data=~".+"}) from 0 to 600 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_a, 'info(build_info, {__name__=~".+_info", build_data=~".+"})', 0, 600, 300) ORDER BY tags;
SELECT 'info(nolabels) from 0 to 600 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_a, 'info(nolabels)', 0, 600, 300) ORDER BY tags;
SELECT 'info(nolabels, {__name__="build_info"}) from 0 to 600 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_a, 'info(nolabels, {__name__="build_info"})', 0, 600, 300) ORDER BY tags;
SELECT 'info(metric_withdata) from 0 to 600 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_a, 'info(metric_withdata)', 0, 600, 300) ORDER BY tags; -- { serverError CANNOT_EXECUTE_PROMQL_QUERY }
SELECT 'info(metric_withdata, {data=~".+"}) from 0 to 600 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_a, 'info(metric_withdata, {data=~".+"})', 0, 600, 300) ORDER BY tags;
SELECT 'info(metric, {__name__=~"build_info|conflicting_meta"}) from 0 to 600 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_a, 'info(metric, {__name__=~"build_info|conflicting_meta"})', 0, 600, 300) ORDER BY tags; -- { serverError FUNCTION_THROW_IF_VALUE_IS_NON_ZERO }
SELECT 'info(metric, {__name__="build_info", __name__="target_info"}) from 0 to 600 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_a, 'info(metric, {__name__="build_info", __name__="target_info"})', 0, 600, 300) ORDER BY tags; -- { serverError FUNCTION_THROW_IF_VALUE_IS_NON_ZERO }
SELECT 'info(metric, {data=~".*"} offset 5m) from 0 to 600 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_a, 'info(metric, {data=~".*"} offset 5m)', 0, 600, 300) ORDER BY tags;
SELECT 'info(metric, {"build_info"}) from 0 to 600 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_a, 'info(metric, {"build_info"})', 0, 600, 300) ORDER BY tags;
SELECT 'info(metric_with_overlapping_label, {data=~".+"}) from 0 to 600 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_a, 'info(metric_with_overlapping_label, {data=~".+"})', 0, 600, 300) ORDER BY tags;
SELECT 'info({__name__=~"metric|metric_not_matching_target_info"}) from 0 to 600 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_a, 'info({__name__=~"metric|metric_not_matching_target_info"})', 0, 600, 300) ORDER BY tags;
SELECT 'info(target_info) from 0 to 600 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_a, 'info(target_info)', 0, 600, 300) ORDER BY tags;
SELECT 'info(target_info, {data=~".+"}) from 0 to 600 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_a, 'info(target_info, {data=~".+"})', 0, 600, 300) ORDER BY tags;
SELECT 'info(metric * 2) from 0 to 600 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_a, 'info(metric * 2)', 0, 600, 300) ORDER BY tags;
SELECT 'info(metric) at 300';
SELECT tags, value FROM prometheusQuery(ts_a, 'info(metric)', 300) ORDER BY tags;
SELECT 'info(metric, {data=~".+"}) at 300';
SELECT tags, value FROM prometheusQuery(ts_a, 'info(metric, {data=~".+"})', 300) ORDER BY tags;
DROP TABLE ts_a;

SELECT '-- the latest of two info series with the same identifying labels wins (promql/info_test.go)';
DROP TABLE IF EXISTS ts_b;
CREATE TABLE ts_b ENGINE = TimeSeries;
INSERT INTO ts_b (metric_name, tags, samples) VALUES
    ('metric', map('instance', 'a', 'job', '1', 'label', 'value'), [(toDateTime64(0, 3), 0), (toDateTime64(300, 3), 1), (toDateTime64(600, 3), 2)]),
    ('target_info', map('another_data', 'another info', 'data', 'info', 'instance', 'a', 'job', '1'), [(toDateTime64(0, 3), 1), (toDateTime64(300, 3), 1)]),
    ('target_info', map('another_data', 'another info', 'data', 'updated info', 'instance', 'a', 'job', '1'), [(toDateTime64(600, 3), 1)]);
SELECT 'info(metric) from 0 to 600 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_b, 'info(metric)', 0, 600, 300) ORDER BY tags;
DROP TABLE ts_b;

SELECT '-- an info series ended by a stale marker is replaced by a new one (promql/info_test.go)';
DROP TABLE IF EXISTS ts_c;
CREATE TABLE ts_c ENGINE = TimeSeries;
INSERT INTO ts_c (metric_name, tags, samples) VALUES
    ('metric', map('instance', 'a', 'job', '1', 'label', 'value'), [(toDateTime64(0, 3), 0), (toDateTime64(300, 3), 1), (toDateTime64(600, 3), 2)]),
    ('target_info', map('data', 'info', 'instance', 'a', 'job', '1'), [(toDateTime64(0, 3), 1), (toDateTime64(300, 3), 1), (toDateTime64(600, 3), reinterpretAsFloat64(toUInt64(9218868437227405314)))]),
    ('target_info', map('data', 'updated info', 'instance', 'a', 'job', '1'), [(toDateTime64(600, 3), 1)]);
SELECT 'info(metric) from 0 to 600 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_c, 'info(metric)', 0, 600, 300) ORDER BY tags;
DROP TABLE ts_c;

SELECT '-- lookback, @ and offset (promql/info_test.go)';
DROP TABLE IF EXISTS ts_d;
CREATE TABLE ts_d ENGINE = TimeSeries;
INSERT INTO ts_d (metric_name, tags, samples) VALUES
    ('metric', map('instance', 'a', 'job', '1', 'label', 'value'), [(toDateTime64(0, 3), 0), (toDateTime64(120, 3), 2), (toDateTime64(180, 3), 3), (toDateTime64(240, 3), 4)]),
    ('target_info', map('data', 'info', 'instance', 'a', 'job', '1'), [(toDateTime64(0, 3), 1), (toDateTime64(120, 3), 1), (toDateTime64(180, 3), 1), (toDateTime64(240, 3), 1)]);
SELECT 'info(metric) from 60 to 240 step 60';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_d, 'info(metric)', 60, 240, 60) ORDER BY tags;
SELECT 'info(metric @ 60) from 60 to 240 step 60';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_d, 'info(metric @ 60)', 60, 240, 60) ORDER BY tags;
SELECT 'info(metric offset 1m) from 60 to 240 step 60';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_d, 'info(metric offset 1m)', 60, 240, 60) ORDER BY tags;
DROP TABLE ts_d;

SELECT '-- two info series with the same identifying labels at the same time';
DROP TABLE IF EXISTS ts_e;
CREATE TABLE ts_e ENGINE = TimeSeries;
INSERT INTO ts_e (metric_name, tags, samples) VALUES
    ('metric', map('instance', 'a', 'job', '1'), [(toDateTime64(0, 3), 1), (toDateTime64(300, 3), 1), (toDateTime64(600, 3), 1)]),
    ('metric2', map('instance', 'a', 'job', '1'), [(toDateTime64(0, 3), 7)]),
    ('target_info', map('instance', 'a', 'job', '1', 'v', 'x'), [(toDateTime64(0, 3), 1), (toDateTime64(600, 3), 1)]),
    ('target_info', map('instance', 'a', 'job', '1', 'v', 'y'), [(toDateTime64(600, 3), 1)]),
    ('other', map('instance', 'c', 'job', '3'), [(toDateTime64(0, 3), 1), (toDateTime64(300, 3), 1), (toDateTime64(600, 3), 1)]);
SELECT 'info(metric) from 0 to 600 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_e, 'info(metric)', 0, 600, 300) ORDER BY tags; -- { serverError CANNOT_EXECUTE_PROMQL_QUERY }
SELECT 'info(metric2) from 0 to 600 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_e, 'info(metric2)', 0, 600, 300) ORDER BY tags;
SELECT 'info(other) from 0 to 600 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_e, 'info(other)', 0, 600, 300) ORDER BY tags;
DROP TABLE ts_e;

SELECT '-- a label selector without a matcher that doesn't match the empty string';
DROP TABLE IF EXISTS ts_f;
CREATE TABLE ts_f ENGINE = TimeSeries;
INSERT INTO ts_f (metric_name, tags, samples) VALUES
    ('metric', map('instance', 'a', 'job', '1'), [(toDateTime64(0, 3), 1), (toDateTime64(300, 3), 1), (toDateTime64(600, 3), 1)]),
    ('target_info', map('data', 'info', 'instance', 'a', 'job', '1'), [(toDateTime64(0, 3), 1), (toDateTime64(300, 3), 1), (toDateTime64(600, 3), 1)]);
SELECT 'info(metric, {__name__!="metric"}) from 0 to 600 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_f, 'info(metric, {__name__!="metric"})', 0, 600, 300) ORDER BY tags;
SELECT 'info(metric, {__name__!="metric", data=~".*"}) from 0 to 600 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_f, 'info(metric, {__name__!="metric", data=~".*"})', 0, 600, 300) ORDER BY tags;
DROP TABLE ts_f;

SELECT '-- an info series appearing and disappearing within the range, a base series with only one identifying label';
DROP TABLE IF EXISTS ts_g;
CREATE TABLE ts_g ENGINE = TimeSeries;
INSERT INTO ts_g (metric_name, tags, samples) VALUES
    ('metric', map('instance', 'a', 'job', '1'), [(toDateTime64(0, 3), 0), (toDateTime64(300, 3), 1), (toDateTime64(600, 3), 2)]),
    ('target_info', map('data', 'mid', 'instance', 'a', 'job', '1'), [(toDateTime64(300, 3), 1)]),
    ('job_only', map('job', '1'), [(toDateTime64(0, 3), 3), (toDateTime64(300, 3), 3), (toDateTime64(600, 3), 3)]),
    ('target_info', map('data', 'job only', 'job', '1'), [(toDateTime64(0, 3), 1), (toDateTime64(300, 3), 1), (toDateTime64(600, 3), 1)]);
SELECT 'info(metric) from 0 to 600 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_g, 'info(metric)', 0, 600, 300) ORDER BY tags;
SELECT 'info(job_only) from 0 to 600 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_g, 'info(job_only)', 0, 600, 300) ORDER BY tags;
SELECT 'info({__name__=~"metric|job_only"}) from 0 to 600 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_g, 'info({__name__=~"metric|job_only"})', 0, 600, 300) ORDER BY tags;
DROP TABLE ts_g;

SELECT '-- @ and offset limit the time range of the info series';
DROP TABLE IF EXISTS ts_h;
CREATE TABLE ts_h ENGINE = TimeSeries;
INSERT INTO ts_h (metric_name, tags, samples) VALUES
    ('metric', map('instance', 'a', 'job', '1'), [(toDateTime64(0, 3), 0), (toDateTime64(300, 3), 1), (toDateTime64(600, 3), 2), (toDateTime64(900, 3), 3)]),
    ('target_info', map('data', 'old', 'instance', 'a', 'job', '1'), [(toDateTime64(0, 3), 1)]),
    ('target_info', map('data', 'new', 'instance', 'a', 'job', '1'), [(toDateTime64(300, 3), 1), (toDateTime64(600, 3), 1), (toDateTime64(900, 3), 1)]);
SELECT 'info(metric @ 300) from 0 to 900 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_h, 'info(metric @ 300)', 0, 900, 300) ORDER BY tags;
SELECT 'info(metric @ 300) from 300 to 900 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_h, 'info(metric @ 300)', 300, 900, 300) ORDER BY tags;
SELECT 'info(metric offset 5m) from 300 to 900 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_h, 'info(metric offset 5m)', 300, 900, 300) ORDER BY tags;
SELECT 'info(metric @ 300, {data=~".+"}) from 300 to 900 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_h, 'info(metric @ 300, {data=~".+"})', 300, 900, 300) ORDER BY tags;
SELECT 'info(sum by (instance, job) (metric @ 300)) from 300 to 900 step 300';
SELECT tags, arrayMap(x -> (toUnixTimestamp64Milli(x.1), x.2), samples) FROM prometheusQueryRange(ts_h, 'info(sum by (instance, job) (metric @ 300))', 300, 900, 300) ORDER BY tags;
SELECT 'info(metric offset 5m) at 600';
SELECT tags, value FROM prometheusQuery(ts_h, 'info(metric offset 5m)', 600) ORDER BY tags;
SELECT 'info(metric offset 4m) at 600';
SELECT tags, value FROM prometheusQuery(ts_h, 'info(metric offset 4m)', 600) ORDER BY tags;
SELECT 'info(metric) at 600';
SELECT tags, value FROM prometheusQuery(ts_h, 'info(metric)', 600) ORDER BY tags;
DROP TABLE ts_h;

SELECT '-- invalid arguments';
CREATE TABLE ts_args ENGINE = TimeSeries;
SELECT * FROM prometheusQuery(ts_args, 'info()', 100); -- { serverError CANNOT_EXECUTE_PROMQL_QUERY }
SELECT * FROM prometheusQuery(ts_args, 'info(up, {a="b"}, {c="d"})', 100); -- { serverError CANNOT_EXECUTE_PROMQL_QUERY }
SELECT * FROM prometheusQuery(ts_args, 'info(up, 1)', 100); -- { serverError CANNOT_EXECUTE_PROMQL_QUERY }
SELECT * FROM prometheusQuery(ts_args, 'info(up, abs({a="b"}))', 100); -- { serverError CANNOT_EXECUTE_PROMQL_QUERY }
SELECT * FROM prometheusQuery(ts_args, 'info(up, rate(up[5m]))', 100); -- { serverError CANNOT_PARSE_PROMQL_QUERY }
SELECT * FROM prometheusQuery(ts_args, 'info(up, {a="b"} @ 100)', 100); -- { serverError CANNOT_EXECUTE_PROMQL_QUERY }
SELECT * FROM prometheusQuery(ts_args, 'info(up, target_info)', 100); -- { serverError CANNOT_PARSE_PROMQL_QUERY }
SELECT * FROM prometheusQuery(ts_args, 'info(1)', 100); -- { serverError CANNOT_EXECUTE_PROMQL_QUERY }
DROP TABLE ts_args;
