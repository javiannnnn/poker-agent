from poker_agent import _pk


def test_native_module_reports_version():
    assert _pk.version() == "0.1.0"
