"""Run LiquiGen's Export All on the live project and wait until it has finished."""

from __future__ import annotations

import os
import time
from pathlib import Path
from typing import Callable, Optional

from .host_commands import (
    LiquiGenHostCommandError,
    get_dialog,
    get_live_state,
    invoke_host_command,
    set_live_node_parameter,
)
from .project import allowed_roots_from_env

EXPORT_FINISHED_MARKER = "Export took"
MAX_TRACKED_FILES = 100_000

FileState = dict[str, tuple[int, int]]


def liquigen_log_path() -> Optional[Path]:
    """Newest LiquiGen log file (%LOCALAPPDATA%/JangaFX/liquigen/logs)."""

    local = os.environ.get("LOCALAPPDATA", "").strip()
    if not local:
        return None
    logs = Path(local) / "JangaFX" / "liquigen" / "logs"
    try:
        candidates = sorted(logs.glob("*.log"), key=lambda item: item.stat().st_mtime)
    except OSError:
        return None
    return candidates[-1] if candidates else None


def _file_state(directory: Path) -> FileState:
    state: FileState = {}
    if not directory.is_dir():
        return state
    for item in directory.rglob("*"):
        if item.is_file():
            stat = item.stat()
            state[item.relative_to(directory).as_posix()] = (stat.st_size, stat.st_mtime_ns)
            if len(state) > MAX_TRACKED_FILES:
                raise LiquiGenHostCommandError("export directory has too many files to track")
    return state


def _fresh(before: FileState, after: FileState) -> list[str]:
    return sorted(name for name, value in after.items() if before.get(name) != value)


def _within_allowed_roots(path: Path) -> bool:
    candidate = os.path.normcase(str(path))
    for root in allowed_roots_from_env():
        normalized = os.path.normcase(str(root))
        try:
            if os.path.commonpath((candidate, normalized)) == normalized:
                return True
        except ValueError:
            continue
    return False


def export_and_wait(
    node: Optional[int] = None,
    directory: Optional[str] = None,
    timeout_seconds: float = 600.0,
    stable_seconds: float = 3.0,
    poll_seconds: float = 0.5,
    *,
    clock: Callable[[], float] = time.monotonic,
    sleep: Callable[[float], None] = time.sleep,
) -> dict[str, object]:
    """Optionally point an export node at ``directory``, export, and wait.

    Completion is LiquiGen's own "Export took" log line written after the
    request, or (if the log is unavailable) fresh files that stopped changing
    for ``stable_seconds``. An in-app error dialog fails the call with its text.
    """

    if (node is None) != (directory is None):
        raise LiquiGenHostCommandError("node and directory must be given together")
    if node is not None and directory is not None:
        target = Path(directory).expanduser().resolve()
        if not _within_allowed_roots(target):
            raise LiquiGenHostCommandError("directory is outside configured allowed roots")
        target.mkdir(parents=True, exist_ok=True)
        set_live_node_parameter(node, "directory", target.as_posix())

    state = get_live_state()["context"]
    export_nodes = state.get("export_nodes", []) if isinstance(state, dict) else []
    directories = sorted(
        {
            str(item["directory"])
            for item in export_nodes
            if isinstance(item, dict)
            and isinstance(item.get("directory"), str)
            and item["directory"]
        }
    )
    if not directories:
        raise LiquiGenHostCommandError(
            "no export node has a directory; pass node and directory to set one"
        )
    paths = [Path(item) for item in directories]
    before = {str(path): _file_state(path) for path in paths}
    log = liquigen_log_path()
    log_offset = log.stat().st_size if log is not None else 0

    started = clock()
    invoke_host_command("export_all", timeout_ms=15000)
    deadline = started + float(timeout_seconds)
    finished_line: Optional[str] = None
    last_change = clock()
    previous: dict[str, FileState] = {}
    while clock() < deadline:
        sleep(poll_seconds)
        dialog = get_dialog()["context"]
        if isinstance(dialog, dict) and dialog.get("open"):
            raise LiquiGenHostCommandError(
                f"LiquiGen reported: {dialog.get('title')}: {dialog.get('message')}"
            )
        current = {str(path): _file_state(path) for path in paths}
        if current != previous:
            previous = current
            last_change = clock()
        if log is not None and finished_line is None:
            try:
                with log.open("rb") as reader:
                    reader.seek(log_offset)
                    tail = reader.read().decode("utf-8", errors="replace")
            except OSError:
                tail = ""
            for line in tail.splitlines():
                if EXPORT_FINISHED_MARKER in line:
                    finished_line = line.strip()
        fresh = {name: _fresh(before[name], current[name]) for name in current}
        has_fresh = any(fresh.values())
        quiet = clock() - last_change
        settled = quiet >= stable_seconds
        # Without the log line (log missing or rotated), accept a long quiet period.
        long_quiet = quiet >= max(4.0 * stable_seconds, 15.0)
        if has_fresh and settled and (finished_line is not None or log is None or long_quiet):
            return {
                "success": True,
                "context": {
                    "interface": "liquigen.host.live.export.v1",
                    "directories": {
                        name: {"fresh_file_count": len(files), "fresh_files": files[:50]}
                        for name, files in fresh.items()
                    },
                    "seconds": round(clock() - started, 3),
                    "liquigen_log": finished_line,
                    "completion_boundary": "LiquiGen logged export completion and files settled",
                },
            }
    raise LiquiGenHostCommandError("export did not finish before timeout_seconds")


__all__ = ["export_and_wait", "liquigen_log_path"]
