# DROP DETACHED PART LIKE over detached directory names that only appear on disk
# (reason prefixes, retry suffixes, malformed names, in-use attaching_/deleting_ entries).
# The fixture copies a detached part on the server's disk, so it is an integration test.

import pytest

from helpers.cluster import ClickHouseCluster

cluster = ClickHouseCluster(__file__)
node = cluster.add_instance("node")


@pytest.fixture(scope="module")
def started_cluster():
    try:
        cluster.start()
        yield cluster
    finally:
        cluster.shutdown()


def exec_root(cmd):
    return node.exec_in_container(["bash", "-c", cmd], privileged=True, user="root")


def detached_names():
    return node.query(
        "SELECT name FROM system.detached_parts"
        " WHERE database = 'default' AND table = 't' ORDER BY name"
    ).split()


def drop_like(pattern):
    node.query(
        f"ALTER TABLE t DROP DETACHED PART LIKE '{pattern}' SETTINGS allow_drop_detached = 1"
    )


def test_drop_detached_part_like(started_cluster):
    node.query("DROP TABLE IF EXISTS t SYNC")
    node.query("CREATE TABLE t (n UInt64) ENGINE = MergeTree ORDER BY n")
    node.query("INSERT INTO t VALUES (1)")
    node.query("ALTER TABLE t DETACH PART 'all_1_1_0'")
    node.query("INSERT INTO t VALUES (99)")

    detached_dir = node.query(
        "SELECT data_paths[1] FROM system.tables WHERE database = 'default' AND name = 't'"
    ).strip() + "detached"
    names = [
        "ignored_all_1_1_0",
        "ignored_all_1_1_0_try1",
        "ignoredx_all_1_1_0",
        "Ignored_all_1_1_0",
        "covered-by-broken_all_1_1_0",
        "attaching_all_1_1_0_try99",
        "deleting_all_1_1_0_try99",
        "ignored_malformed",
    ]
    for name in names:
        exec_root(f"cp -a {detached_dir}/all_1_1_0 {detached_dir}/{name}")

    # The pattern sees the whole name; `\_` is a literal underscore and matching is case-sensitive.
    drop_like("ignored\\\\_%")
    assert detached_names() == [
        "Ignored_all_1_1_0",
        "all_1_1_0",
        "attaching_all_1_1_0_try99",
        "covered-by-broken_all_1_1_0",
        "deleting_all_1_1_0_try99",
        "ignoredx_all_1_1_0",
    ]

    # Entries in use by another ATTACH or DROP are skipped even by '%'.
    drop_like("%")
    assert detached_names() == ["attaching_all_1_1_0_try99", "deleting_all_1_1_0_try99"]
    assert node.query("SELECT n FROM t") == "99\n"

    exec_root(f"rm -r {detached_dir}/attaching_all_1_1_0_try99 {detached_dir}/deleting_all_1_1_0_try99")
    node.query("DROP TABLE t SYNC")
