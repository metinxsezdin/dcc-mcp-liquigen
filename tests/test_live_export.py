from pathlib import Path

import pytest

import dcc_mcp_liquigen.live_export as live_export
from dcc_mcp_liquigen.host_commands import LiquiGenHostCommandError


class FakeClock:
    def __init__(self) -> None:
        self.now = 0.0

    def __call__(self) -> float:
        return self.now

    def sleep(self, seconds: float) -> None:
        self.now += seconds


def _install(monkeypatch, tmp_path: Path, export_dir: Path, *, dialog=None, on_export=None):
    log = tmp_path / "logs" / "today.log"
    log.parent.mkdir()
    log.write_text("[INFO] started\n", encoding="utf-8")
    monkeypatch.setenv("LOCALAPPDATA", str(tmp_path / "local"))
    monkeypatch.setattr(live_export, "liquigen_log_path", lambda: log)
    monkeypatch.setattr(live_export, "allowed_roots_from_env", lambda: (tmp_path,))
    monkeypatch.setattr(
        live_export,
        "get_live_state",
        lambda: {"context": {"export_nodes": [{"index": 9, "directory": str(export_dir)}]}},
    )
    monkeypatch.setattr(
        live_export,
        "get_dialog",
        lambda: {"context": dialog or {"open": False}},
    )
    set_calls = []
    monkeypatch.setattr(
        live_export,
        "set_live_node_parameter",
        lambda node, field, value: set_calls.append((node, field, value)),
    )

    def fake_export(command, timeout_ms):
        assert command == "export_all"
        if on_export:
            on_export(log)
        return {"status": "consumed"}

    monkeypatch.setattr(live_export, "invoke_host_command", fake_export)
    return set_calls


def test_export_waits_for_liquigen_log_and_reports_fresh_files(monkeypatch, tmp_path):
    export_dir = tmp_path / "out"

    def on_export(log: Path) -> None:
        export_dir.mkdir(exist_ok=True)
        (export_dir / "frame_0.png").write_bytes(b"png")
        with log.open("a", encoding="utf-8") as writer:
            writer.write("[INFO : /exporter.odin:438] Export took 1.5 seconds\n")

    set_calls = _install(monkeypatch, tmp_path, export_dir, on_export=on_export)
    clock = FakeClock()

    result = live_export.export_and_wait(
        9, str(export_dir), stable_seconds=1.0, clock=clock, sleep=clock.sleep
    )

    context = result["context"]
    assert set_calls == [(9, "directory", export_dir.resolve().as_posix())]
    assert context["directories"][str(export_dir)]["fresh_files"] == ["frame_0.png"]
    assert "Export took" in context["liquigen_log"]


def test_export_fails_with_the_liquigen_error_dialog(monkeypatch, tmp_path):
    export_dir = tmp_path / "out"
    export_dir.mkdir()
    _install(
        monkeypatch,
        tmp_path,
        export_dir,
        dialog={"open": True, "title": "Cannot Export", "message": "Node has no directory set"},
    )
    clock = FakeClock()

    with pytest.raises(LiquiGenHostCommandError, match="Cannot Export"):
        live_export.export_and_wait(clock=clock, sleep=clock.sleep)


def test_directory_must_stay_inside_allowed_roots(monkeypatch, tmp_path):
    _install(monkeypatch, tmp_path, tmp_path / "out")
    with pytest.raises(LiquiGenHostCommandError, match="allowed roots"):
        live_export.export_and_wait(9, "C:/Windows/Temp/elsewhere")


def test_render_preview_parks_other_exporters_and_restores_everything(monkeypatch, tmp_path):
    nodes = [
        {"index": 0, "struct": "Node_Simulation"},
        {"index": 8, "struct": "Node_Export_Image"},
        {"index": 15, "struct": "Node_Export_Mesh"},
    ]
    fields = {
        8: {
            "directory": "",
            "image_mode": "Video",
            "first_frame": 0.0,
            "unbounded_num_frames": 64.0,
            "file_type": "MP4",
        },
        15: {"directory": "", "filename": "", "first_frame": 0.0, "num_frames": 64.0},
    }
    calls: list[tuple[int, str, object]] = []
    monkeypatch.setattr(live_export, "allowed_roots_from_env", lambda: (tmp_path,))
    monkeypatch.setattr(live_export, "list_live_nodes", lambda: {"context": {"nodes": nodes}})
    monkeypatch.setattr(
        live_export,
        "get_live_node_parameters",
        lambda node: {
            "context": {"fields": [{"name": k, "value": v} for k, v in fields[node].items()]}
        },
    )
    monkeypatch.setattr(
        live_export,
        "set_live_node_parameter",
        lambda node, field, value: calls.append((node, field, value)),
    )

    def fake_export(node, directory, timeout_seconds):
        assert node == 8
        side = [c for c in calls if c[0] == 15 and c[1] == "directory"]
        assert side and Path(side[0][2]).is_dir()
        assert (15, "num_frames", 1.0) in calls and (15, "first_frame", 40.0) in calls
        (Path(directory) / "shot_0.png").write_bytes(b"png")
        return {"success": True, "context": {"seconds": 1.0}}

    monkeypatch.setattr(live_export, "export_and_wait", fake_export)

    result = live_export.render_preview(frame=40)

    image = Path(result["context"]["image"])
    assert image.name == "shot_0.png" and image.is_file()
    assert not (image.parent / "_other_exporters").exists()
    restored = calls[-9:]
    assert (15, "num_frames", "64.0") in restored and (15, "filename", "") in restored
    assert (8, "image_mode", "Video") in restored and (8, "file_type", "MP4") in restored
