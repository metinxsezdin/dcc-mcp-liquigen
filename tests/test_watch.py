import pytest

import dcc_mcp_liquigen.watch as watch_module


@pytest.fixture(autouse=True)
def quiet_windows(monkeypatch):
    monkeypatch.setattr(watch_module, "dismiss_fatal_errors", lambda: 0)
    monkeypatch.setattr(watch_module, "keep_offscreen", lambda hwnd: None)
    monkeypatch.setattr(watch_module.time, "sleep", lambda _seconds: None)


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

    watch_module.watch(
        finder=lambda: (1, 2, "C:/LiquiGen.exe"),
        should_stop=lambda: calls["n"] >= 2,
    )

    assert calls["n"] == 2


def test_watch_launches_liquigen_and_reopens_the_last_project(monkeypatch, tmp_path):
    project = tmp_path / "shot.liquigen"
    project.write_bytes(b"x")
    launched: list[str] = []
    reopened: list[str] = []
    found = {"after_launch": False}

    def finder():
        return (7, 0x70, "C:/LiquiGen.exe") if found["after_launch"] else None

    def fake_launch(executable):
        launched.append(executable)
        found["after_launch"] = True

    monkeypatch.setattr(watch_module, "launch_liquigen", fake_launch)
    monkeypatch.setattr(watch_module, "last_project", lambda: str(project))
    monkeypatch.setattr(watch_module, "_reopen", reopened.append)
    monkeypatch.setattr(watch_module, "start_server", lambda **_kwargs: None)
    monkeypatch.setattr(watch_module, "stop_server", lambda: None)
    monkeypatch.setattr(watch_module, "process_is_alive", lambda pid: False)

    watch_module.watch(
        executable="C:/LiquiGen.exe",
        finder=finder,
        should_stop=lambda: bool(reopened),
    )

    assert launched == ["C:/LiquiGen.exe"]
    assert reopened == [str(project)]


def test_last_project_round_trip(monkeypatch, tmp_path):
    monkeypatch.setenv("LOCALAPPDATA", str(tmp_path))
    project = tmp_path / "a.liquigen"
    project.write_bytes(b"x")
    watch_module.remember_project(str(project))
    assert watch_module.last_project() == str(project)
    project.unlink()
    assert watch_module.last_project() is None
