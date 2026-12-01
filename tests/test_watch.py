import dcc_mcp_liquigen.watch as watch_module


def test_watch_rebinds_after_liquigen_restarts(monkeypatch):
    instances = iter([None, (100, 0x10, "C:/LiquiGen.exe"), None, (200, 0x20, "C:/LiquiGen.exe")])
    started: list[tuple[int, int]] = []
    stopped: list[int] = []
    alive_checks = {100: iter([True, False]), 200: iter([False])}

    def fake_start(*, dcc_pid, dcc_window_handle, **_kwargs):
        started.append((dcc_pid, dcc_window_handle))

    monkeypatch.setattr(watch_module, "start_server", fake_start)
    monkeypatch.setattr(watch_module, "stop_server", lambda: stopped.append(len(started)))
    monkeypatch.setattr(watch_module, "process_is_alive", lambda pid: next(alive_checks[pid]))
    monkeypatch.setattr(watch_module.time, "sleep", lambda _seconds: None)

    remaining = {"finds": 4}

    def finder():
        remaining["finds"] -= 1
        return next(instances)

    watch_module.watch(
        finder=finder, should_stop=lambda: remaining["finds"] <= 0 and len(started) == 2
    )

    assert started == [(100, 0x10), (200, 0x20)]
    assert stopped == [1, 2]


def test_watch_survives_a_failed_bind(monkeypatch):
    calls = {"n": 0}

    def failing_start(**_kwargs):
        calls["n"] += 1
        raise RuntimeError("window vanished")

    monkeypatch.setattr(watch_module, "start_server", failing_start)
    monkeypatch.setattr(watch_module, "stop_server", lambda: None)
    monkeypatch.setattr(watch_module.time, "sleep", lambda _seconds: None)

    watch_module.watch(
        finder=lambda: (1, 2, "C:/LiquiGen.exe"),
        should_stop=lambda: calls["n"] >= 2,
    )

    assert calls["n"] == 2
