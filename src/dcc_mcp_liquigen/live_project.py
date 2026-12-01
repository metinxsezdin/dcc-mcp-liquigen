"""Create a new LiquiGen project in the running host from a preset or template."""

from __future__ import annotations

import os
from pathlib import Path

from .host_commands import (
    LiquiGenHostCommandError,
    _run_live_client,
    get_live_state,
    save_project_as,
)
from .project import allowed_roots_from_env, preset_roots_from_executable
from .runtime import runtime_from_env

DEFAULT_TEMPLATE = "Default_Medium_Splash"


def _within(path: Path, roots) -> bool:
    candidate = os.path.normcase(str(path))
    for root in roots:
        normalized = os.path.normcase(str(root))
        try:
            if os.path.commonpath((candidate, normalized)) == normalized:
                return True
        except ValueError:
            continue
    return False


def resolve_project_source(source: str, executable: str) -> Path:
    """Find ``source`` (a preset/template name or an allowed .liquigen path)."""

    preset_roots = preset_roots_from_executable(executable)
    roots = (*preset_roots, *allowed_roots_from_env())
    raw = Path(source).expanduser()
    if raw.suffix.casefold() == ".liquigen" or raw.is_absolute():
        candidate = raw.resolve()
        if candidate.is_file() and _within(candidate, roots):
            return candidate
        raise LiquiGenHostCommandError(
            "source project is not an installed preset or allowed project"
        )
    wanted = source.strip().casefold().replace(" ", "_")
    for root in preset_roots:
        for item in sorted(Path(root).glob("*.liquigen")):
            if item.stem.casefold() == wanted:
                return item.resolve()
    raise LiquiGenHostCommandError(
        f"no preset or template named {source!r}; use discover_presets to list them"
    )


def new_project(
    destination: str, source: str = DEFAULT_TEMPLATE, timeout_ms: int = 30000
) -> dict[str, object]:
    """Open a preset/template in LiquiGen and save it as a new, writable project."""

    binding = runtime_from_env()
    source_path = resolve_project_source(source, binding.executable)
    _run_live_client("open_project_path", ("--project-path", str(source_path)), timeout_ms)
    state = get_live_state()["context"]
    project = state.get("project") if isinstance(state, dict) else None
    opened = project.get("path") if isinstance(project, dict) else None
    if not opened or os.path.normcase(os.path.normpath(str(opened))) != os.path.normcase(
        str(source_path)
    ):
        raise LiquiGenHostCommandError("LiquiGen did not open the source project")
    saved = save_project_as(destination, timeout_ms=timeout_ms)
    context = saved["context"]
    assert isinstance(context, dict)
    context["interface"] = "liquigen.host.live.new_project.v1"
    context["source"] = str(source_path)
    return saved


__all__ = ["DEFAULT_TEMPLATE", "new_project", "resolve_project_source"]
