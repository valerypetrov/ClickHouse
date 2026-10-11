-- Detached parts 1_1_1_0 and 12_2_2_0 tell `_` (any one character) from `\_` (a literal underscore).
DROP TABLE IF EXISTS t_04150;
CREATE TABLE t_04150 (n UInt64) ENGINE = MergeTree PARTITION BY n ORDER BY n;
INSERT INTO t_04150 VALUES (1);
INSERT INTO t_04150 VALUES (12);
INSERT INTO t_04150 VALUES (3);
INSERT INTO t_04150 VALUES (4);
INSERT INTO t_04150 VALUES (99);
ALTER TABLE t_04150 DETACH PARTITION 1;
ALTER TABLE t_04150 DETACH PARTITION 12;
ALTER TABLE t_04150 DETACH PARTITION 3;
ALTER TABLE t_04150 DETACH PARTITION 4;
SELECT name FROM system.detached_parts WHERE database = currentDatabase() AND table = 't_04150' ORDER BY name;

-- LIKE keeps the permission gate and rejects non-String query parameters.
ALTER TABLE t_04150 DROP DETACHED PART LIKE '%' SETTINGS allow_drop_detached = 0; -- { serverError SUPPORT_IS_DISABLED }
SET param_pattern = '2024-01-01';
ALTER TABLE t_04150 DROP DETACHED PART LIKE {pattern:Date} SETTINGS allow_drop_detached = 1; -- { serverError BAD_ARGUMENTS }

-- A malformed escape fails before anything is dropped.
ALTER TABLE t_04150 DROP DETACHED PART LIKE '1\\' SETTINGS allow_drop_detached = 1; -- { serverError CANNOT_PARSE_ESCAPE_SEQUENCE }

-- No match and an empty pattern are no-ops; a String parameter works.
SET param_pattern = 'missing_%';
ALTER TABLE t_04150 DROP DETACHED PART LIKE {pattern:String} SETTINGS allow_drop_detached = 1;
ALTER TABLE t_04150 DROP DETACHED PART LIKE '' SETTINGS allow_drop_detached = 1;
SELECT count() FROM system.detached_parts WHERE database = currentDatabase() AND table = 't_04150';

-- `\_` is a literal underscore: drops 1_1_1_0 but not 12_2_2_0.
ALTER TABLE t_04150 DROP DETACHED PART LIKE '1\\_%' SETTINGS allow_drop_detached = 1;
SELECT name FROM system.detached_parts WHERE database = currentDatabase() AND table = 't_04150' ORDER BY name;

-- `_` matches one character: drops 12_2_2_0.
ALTER TABLE t_04150 DROP DETACHED PART LIKE '1_%' SETTINGS allow_drop_detached = 1;
SELECT name FROM system.detached_parts WHERE database = currentDatabase() AND table = 't_04150' ORDER BY name;

-- The exact-name form still works.
ALTER TABLE t_04150 DROP DETACHED PART '3_3_3_0' SETTINGS allow_drop_detached = 1;
SELECT name FROM system.detached_parts WHERE database = currentDatabase() AND table = 't_04150' ORDER BY name;

-- LIKE '%' drops every detached part and leaves active data alone.
ALTER TABLE t_04150 DROP DETACHED PART LIKE '%' SETTINGS allow_drop_detached = 1;
SELECT count() FROM system.detached_parts WHERE database = currentDatabase() AND table = 't_04150';
SELECT n FROM t_04150;

DROP TABLE t_04150;
