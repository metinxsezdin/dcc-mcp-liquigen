"""Bounded client for LiquiGen's UI-thread semantic command bridge."""

from __future__ import annotations

import json
import os
import re
import subprocess
from pathlib import Path
from typing import Mapping, Optional, Sequence

from .project import LiquiGenProjectError, resolve_project_path
from .runtime import RuntimeBinding, runtime_from_env

HOST_COMMAND_INTERFACE = "liquigen.host.command.invoke.v1"
HOST_COMMANDS = (
    "project_open",
    "project_save",
    "play_timeline",
    "pause_timeline",
    "reset_simulation",
    "reset_timeline",
    "export_all",
    "export_selected",
    "open_command_palette",
    "switch_tab_to_export",
    "switch_tab_to_viewport",
    "toggle_fullscreen_graph",
    "center_graph",
    "reset_graph_zoom",
    "center_graph_on_selection",
    "open_project_path",
    "toggle_project_palette",
    "show_project_palette",
    "return_to_project",
    "select_all",
    "delete_selected",
    "duplicate_selected",
    "auto_arrange",
    "align_top",
    "align_left",
    "align_right",
    "align_bottom",
    "enter_subgraph",
    "go_to_parent_graph",
    "copy_selected",
    "paste_nodes",
    "cut_selected",
    "toggle_selected_nodes",
    "convert_to_subgraph",
    "step_once",
    "reset_camera",
    "randomize_parameters",
    "toggle_path_tracer",
    "toggle_viewport_stats",
    "toggle_viewport_bounding_box",
    "toggle_viewport_shapes",
    "toggle_viewport_simulation",
    "toggle_fullscreen_viewport",
    "toggle_fullscreen_timeline",
    "zoom_in",
    "zoom_out",
    "reset_zoom",
    "switch_tab_to_render",
    "undo",
    "redo",
)
GRAPH_SCOPED_COMMANDS = frozenset(
    {
        "export_all",
        "export_selected",
        "center_graph",
        "reset_graph_zoom",
        "center_graph_on_selection",
        "select_all",
        "delete_selected",
        "duplicate_selected",
        "auto_arrange",
        "align_top",
        "align_left",
        "align_right",
        "align_bottom",
        "enter_subgraph",
        "go_to_parent_graph",
        "copy_selected",
        "paste_nodes",
        "cut_selected",
        "toggle_selected_nodes",
        "convert_to_subgraph",
    }
)
CONSUMER_ACKNOWLEDGED_COMMANDS = (
    GRAPH_SCOPED_COMMANDS - {"export_all", "export_selected"}
) | frozenset(
    {
        "play_timeline",
        "pause_timeline",
        "reset_simulation",
        "reset_timeline",
        "show_project_palette",
        "return_to_project",
        "step_once",
        "reset_camera",
        "randomize_parameters",
        "toggle_path_tracer",
        "toggle_viewport_stats",
        "toggle_viewport_bounding_box",
        "toggle_viewport_shapes",
        "toggle_viewport_simulation",
        "toggle_fullscreen_viewport",
        "toggle_fullscreen_timeline",
        "zoom_in",
        "zoom_out",
        "reset_zoom",
        "switch_tab_to_render",
        "undo",
        "redo",
    }
)
PROJECT_PATH_COMMANDS = frozenset({"open_project_path"})
SELECTION_EDIT_COMMANDS = frozenset(
    {
        "delete_selected",
        "duplicate_selected",
        "copy_selected",
        "cut_selected",
        "auto_arrange",
        "align_top",
        "align_left",
        "align_right",
        "align_bottom",
    }
)


class LiquiGenHostCommandError(RuntimeError):
    """The bounded host-command bridge is absent, incompatible, or rejected a command."""


def _candidate_clients() -> tuple[Path, ...]:
    configured = os.environ.get("DCC_MCP_LIQUIGEN_COMMAND_CLIENT", "").strip()
    package_root = Path(__file__).resolve().parent
    project_root = package_root.parents[1]
    candidates = []
    if configured:
        candidates.append(Path(configured).expanduser())
    local_app_data = os.environ.get("LOCALAPPDATA", "").strip()
    if local_app_data:
        native_root = Path(local_app_data) / "dcc-mcp-liquigen" / "native"
        pointer = native_root / "current.txt"
        try:
            generation = pointer.read_text(encoding="ascii").strip()
        except (OSError, UnicodeError):
            generation = ""
        if len(generation) == 16 and all(
            character in "0123456789abcdef" for character in generation
        ):
            candidates.append(native_root / generation / "dcc_mcp_liquigen_command_client.exe")
        candidates.append(native_root / "dcc_mcp_liquigen_command_client.exe")
    candidates.extend(
        (
            package_root / "native" / "dcc_mcp_liquigen_command_client.exe",
            project_root
            / ".artifacts"
            / "liquigen-command-bridge-build"
            / "Release"
            / "dcc_mcp_liquigen_command_client.exe",
        )
    )
    return tuple(candidates)


def resolve_command_client(required: bool = True) -> Optional[Path]:
    for candidate in _candidate_clients():
        try:
            resolved = candidate.resolve(strict=True)
        except OSError:
            continue
        if resolved.is_file() and resolved.name.casefold() == (
            "dcc_mcp_liquigen_command_client.exe"
        ):
            return resolved
    if required:
        raise LiquiGenHostCommandError(
            "LiquiGen semantic command client is not installed; build the native "
            "liquigen-command-bridge or set DCC_MCP_LIQUIGEN_COMMAND_CLIENT"
        )
    return None


def list_host_commands() -> dict[str, object]:
    client = resolve_command_client(required=False)
    return {
        "interface": HOST_COMMAND_INTERFACE,
        "available": client is not None,
        "commands": list(HOST_COMMANDS),
        "command_capabilities": [
            {
                "name": name,
                "scope": (
                    "node_graph"
                    if name in GRAPH_SCOPED_COMMANDS
                    else "project"
                    if name in PROJECT_PATH_COMMANDS
                    else "application"
                ),
                "acknowledgement": (
                    "consumer_acknowledged"
                    if name in CONSUMER_ACKNOWLEDGED_COMMANDS or name in PROJECT_PATH_COMMANDS
                    else "event_delivered"
                ),
            }
            for name in HOST_COMMANDS
        ],
        "client": str(client) if client else None,
        "hash_required": False,
        "requires_cua": False,
        "requires_foreground": False,
        "requires_live_gui_host": True,
        "arbitrary_commands_allowed": False,
        "licensing_commands_allowed": False,
    }


def invoke_host_command(
    command: str,
    timeout_ms: int = 5000,
    project_path: Optional[str] = None,
    *,
    binding: Optional[RuntimeBinding] = None,
    client: Optional[Path] = None,
) -> dict[str, object]:
    selected_command = command.strip()
    if selected_command not in HOST_COMMANDS:
        raise LiquiGenHostCommandError(
            "unsupported LiquiGen host command; use list_host_commands for the whitelist"
        )
    selected_timeout = int(timeout_ms)
    if selected_timeout < 100 or selected_timeout > 60000:
        raise LiquiGenHostCommandError("timeout_ms must be between 100 and 60000")
    selected_binding = binding or runtime_from_env()
    selected_client = client or resolve_command_client(required=True)
    assert selected_client is not None
    resolved_project: Optional[Path] = None
    if selected_command in PROJECT_PATH_COMMANDS:
        if not project_path:
            raise LiquiGenHostCommandError("open_project_path requires project_path")
        try:
            resolved_project = resolve_project_path(project_path)
        except LiquiGenProjectError as error:
            raise LiquiGenHostCommandError(str(error)) from error
    elif project_path is not None:
        raise LiquiGenHostCommandError("project_path is only valid for open_project_path")
    startupinfo = None
    creationflags = 0
    if os.name == "nt":
        startupinfo = subprocess.STARTUPINFO()
        startupinfo.dwFlags |= subprocess.STARTF_USESHOWWINDOW
        creationflags = subprocess.CREATE_NO_WINDOW
    arguments = [
        str(selected_client),
        "--pid",
        str(selected_binding.pid),
        "--hwnd",
        str(selected_binding.window_handle),
        "--command",
        selected_command,
        "--timeout-ms",
        str(selected_timeout),
    ]
    if resolved_project is not None:
        arguments.extend(["--project-path", str(resolved_project)])
    completed = subprocess.run(
        arguments,
        check=False,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=selected_timeout / 1000.0 + 5.0,
        startupinfo=startupinfo,
        creationflags=creationflags,
    )
    output = completed.stdout.strip()
    try:
        result = json.loads(output)
    except json.JSONDecodeError as error:
        raise LiquiGenHostCommandError(
            "LiquiGen semantic command client returned invalid JSON"
        ) from error
    if completed.returncode != 0 or result.get("success") is not True:
        reason = str(result.get("error") or result.get("status") or "command rejected")
        hint = ""
        if selected_command in SELECTION_EDIT_COMMANDS and reason == "invalid_parameter":
            hint = (
                " (LiquiGen ignores single-node selections for this command; select two or"
                " more nodes, or use edit_live_graph clone_node/delete_node for one node)"
            )
        if selected_command == "play_timeline" and reason == "not_consumed":
            # LiquiGen's Export tab preview forces playback off every frame.
            hint = (
                " (playback is blocked while the Export tab is shown; run switch_tab_to_viewport)"
            )
        raise LiquiGenHostCommandError("LiquiGen host command failed: " + reason + hint)
    if result.get("interface") != HOST_COMMAND_INTERFACE:
        raise LiquiGenHostCommandError("LiquiGen command client interface does not match")
    return {
        **result,
        "delivery": (
            "host_ui_thread_native_project_loader"
            if selected_command in PROJECT_PATH_COMMANDS
            else "host_ui_thread_project_palette_state"
            if selected_command in {"show_project_palette", "return_to_project"}
            else "host_ui_thread_named_command_event"
        ),
        "requires_cua": False,
        "completion_boundary": (
            "native project loader returned success"
            if selected_command in PROJECT_PATH_COMMANDS and result.get("status") == "consumed"
            else "project palette state changed and read back in the LiquiGen host"
            if selected_command in {"show_project_palette", "return_to_project"}
            and result.get("status") == "consumed"
            else "named host command consumed by LiquiGen"
            if selected_command in CONSUMER_ACKNOWLEDGED_COMMANDS
            and result.get("status") == "consumed"
            else "command event delivered; inspect project/export state for operation completion"
        ),
    }


def invoke_host_sequence(
    commands: Sequence[Mapping[str, object]],
    *,
    binding: Optional[RuntimeBinding] = None,
    client: Optional[Path] = None,
) -> dict[str, object]:
    """Run a bounded, fail-fast sequence of whitelisted host commands.

    Each item may contain ``command``, ``timeout_ms`` and ``project_path``.
    The sequence is deliberately small and sequential so callers receive an
    auditable result for every host-side transition.
    """

    if not isinstance(commands, Sequence) or isinstance(commands, (str, bytes)):
        raise LiquiGenHostCommandError("commands must be an array")
    if not 1 <= len(commands) <= 32:
        raise LiquiGenHostCommandError("commands must contain between 1 and 32 steps")
    selected_binding = binding or runtime_from_env()
    results: list[dict[str, object]] = []
    for index, item in enumerate(commands):
        if not isinstance(item, Mapping):
            raise LiquiGenHostCommandError(f"commands[{index}] must be an object")
        command = item.get("command")
        if not isinstance(command, str):
            raise LiquiGenHostCommandError(f"commands[{index}].command must be a string")
        timeout_ms = item.get("timeout_ms", 5000)
        if isinstance(timeout_ms, bool) or not isinstance(timeout_ms, int):
            raise LiquiGenHostCommandError(f"commands[{index}].timeout_ms must be an integer")
        project_path = item.get("project_path")
        if project_path is not None and not isinstance(project_path, str):
            raise LiquiGenHostCommandError(f"commands[{index}].project_path must be a string")
        result = invoke_host_command(
            command,
            timeout_ms=timeout_ms,
            project_path=project_path,
            binding=selected_binding,
            client=client,
        )
        results.append({"index": index, **result})
    return {
        "success": True,
        "interface": "liquigen.host.command.sequence.v1",
        "steps": results,
        "step_count": len(results),
        "binding": selected_binding.as_dict(),
        "completion_boundary": "all whitelisted host commands consumed in order",
    }


LIVE_INTERFACE = "liquigen.host.live.v1"


def _run_live_client(
    command: str,
    extra_arguments: Sequence[str] = (),
    timeout_ms: int = 8000,
    *,
    binding: Optional[RuntimeBinding] = None,
    client: Optional[Path] = None,
    allow_failure: bool = False,
) -> dict[str, object]:
    """Run one live-host bridge command and return the client's JSON document."""

    selected_timeout = int(timeout_ms)
    if selected_timeout < 100 or selected_timeout > 60000:
        raise LiquiGenHostCommandError("timeout_ms must be between 100 and 60000")
    selected_binding = binding or runtime_from_env()
    selected_client = client or resolve_command_client(required=True)
    assert selected_client is not None
    startupinfo = None
    creationflags = 0
    if os.name == "nt":
        startupinfo = subprocess.STARTUPINFO()
        startupinfo.dwFlags |= subprocess.STARTF_USESHOWWINDOW
        creationflags = subprocess.CREATE_NO_WINDOW
    arguments = [
        str(selected_client),
        "--pid",
        str(selected_binding.pid),
        "--hwnd",
        str(selected_binding.window_handle),
        "--command",
        command,
        "--timeout-ms",
        str(selected_timeout),
        *extra_arguments,
    ]
    completed = subprocess.run(
        arguments,
        check=False,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=selected_timeout / 1000.0 + 10.0,
        startupinfo=startupinfo,
        creationflags=creationflags,
    )
    try:
        result = json.loads(completed.stdout.strip())
    except json.JSONDecodeError as error:
        raise LiquiGenHostCommandError(
            "LiquiGen semantic command client returned invalid JSON"
        ) from error
    if result.get("interface") != HOST_COMMAND_INTERFACE:
        raise LiquiGenHostCommandError("LiquiGen command client interface does not match")
    if allow_failure and isinstance(result.get("result"), dict):
        return result
    if completed.returncode != 0 or result.get("success") is not True:
        detail = result.get("result") if isinstance(result.get("result"), dict) else {}
        reason = str(
            detail.get("error") or result.get("error") or result.get("status") or "command rejected"
        )
        extra = detail.get("detail")
        raise LiquiGenHostCommandError(
            f"LiquiGen {command} failed: {reason}" + (f" ({extra})" if extra else "")
        )
    return result


def _live_context(result: Mapping[str, object]) -> dict[str, object]:
    payload = result.get("result")
    context: dict[str, object] = dict(payload) if isinstance(payload, Mapping) else {}
    context["interface"] = LIVE_INTERFACE
    context["status"] = result.get("status")
    return {"success": True, "context": context}


def _parameter_value(value: object) -> str:
    if isinstance(value, bool):
        return "true" if value else "false"
    if isinstance(value, (int, float)):
        return repr(value)
    if isinstance(value, str):
        return value
    raise LiquiGenHostCommandError("value must be a string, number or boolean")


def list_live_nodes(subgraph: object = None, timeout_ms: int = 8000) -> dict[str, object]:
    """List the nodes of the root graph, or of the subgraph node at ``subgraph``."""

    arguments = () if subgraph in (None, "") else ("--node", _node_index(subgraph))
    return _live_context(_run_live_client("list_nodes", arguments, timeout_ms))


def select_live_nodes(nodes: object = (), timeout_ms: int = 8000) -> dict[str, object]:
    """Replace the root-graph selection with the given node indices (empty clears it)."""

    if isinstance(nodes, (str, bytes)) or not isinstance(nodes, (list, tuple)):
        raise LiquiGenHostCommandError("nodes must be an array of root-graph node indices")
    if len(nodes) > 256:
        raise LiquiGenHostCommandError("at most 256 nodes can be selected")
    indices = []
    for item in nodes:
        if isinstance(item, bool) or not isinstance(item, int) or item < 0:
            raise LiquiGenHostCommandError("node indices must be non-negative integers")
        indices.append(str(item))
    return _live_context(
        _run_live_client("select_nodes", ("--value", ",".join(indices)), timeout_ms)
    )


def probe_host(timeout_ms: int = 8000) -> dict[str, object]:
    """Self-test every signature, slot and command literal the bridge relies on."""

    result = _run_live_client("probe", (), timeout_ms, allow_failure=True)
    return _live_context(result)


_NODE_PATH = re.compile(r"^\d{1,6}(/\d{1,6}){0,7}$")


def _node_index(node: object) -> str:
    """Node selector: an index in the root graph or an "i/j" path into subgraphs."""

    if isinstance(node, int) and not isinstance(node, bool) and node >= 0:
        return str(node)
    if isinstance(node, str) and _NODE_PATH.match(node.strip()):
        return node.strip()
    raise LiquiGenHostCommandError(
        "node must be a non-negative index or a subgraph path such as '14/1'"
    )


def get_live_node_parameters(node: object, timeout_ms: int = 8000) -> dict[str, object]:
    """Read every editable parameter of one live node (by list_live_nodes index)."""

    index = _node_index(node)
    return _live_context(_run_live_client("get_node_parameters", ("--node", index), timeout_ms))


def set_live_node_parameter(
    node: object, field: str, value: object, timeout_ms: int = 8000
) -> dict[str, object]:
    """Set one parameter of a live node; strings use LiquiGen's own allocator."""

    index = _node_index(node)
    if not isinstance(field, str) or not field.strip():
        raise LiquiGenHostCommandError("field must be a non-empty parameter path")
    arguments = ("--node", index, "--field", field.strip(), "--value", _parameter_value(value))
    return _live_context(_run_live_client("set_node_parameter", arguments, timeout_ms))


def save_project_as(path: str, timeout_ms: int = 30000) -> dict[str, object]:
    """Save the open project to a new allowed-root path without a file dialog."""

    from .project import _resolve_destination, allowed_roots_from_env

    try:
        destination = _resolve_destination(path, allowed_roots_from_env())
    except (LiquiGenProjectError, OSError) as error:
        raise LiquiGenHostCommandError(str(error)) from error
    result = _run_live_client("save_project_as", ("--project-path", str(destination)), timeout_ms)
    if not destination.is_file():
        raise LiquiGenHostCommandError("LiquiGen reported success but no project file was written")
    response = _live_context(result)
    context = response["context"]
    assert isinstance(context, dict)
    context["path"] = str(destination)
    context["size"] = destination.stat().st_size
    return response


def get_live_state(timeout_ms: int = 8000) -> dict[str, object]:
    """Snapshot of the running host: playback, layout, Home screen, project, export nodes."""

    return _live_context(_run_live_client("get_live_state", (), timeout_ms))


def seek_timeline(
    frame: int, ensure_viewport: bool = True, timeout_ms: int = 60000
) -> dict[str, object]:
    """Move the timeline to ``frame`` using LiquiGen's own reset/step-once commands.

    Frames after the cached simulation are simulated on the way, so seeking far
    ahead takes as long as simulating those frames. The Export tab freezes the
    timeline, so the Viewport tab is selected first unless ``ensure_viewport``
    is false.
    """

    if isinstance(frame, bool) or not isinstance(frame, int) or not 0 <= frame <= 1_000_000:
        raise LiquiGenHostCommandError("frame must be an integer between 0 and 1000000")
    if ensure_viewport:
        invoke_host_command("switch_tab_to_viewport", timeout_ms=6000)
    _run_live_client("seek_frame", ("--value", str(frame)), timeout_ms)
    state = get_live_state()["context"]
    timeline = state.get("timeline") if isinstance(state, dict) else None
    reached = timeline.get("frame") if isinstance(timeline, dict) else None
    if reached != frame:
        raise LiquiGenHostCommandError(f"timeline stopped at frame {reached}, not {frame}")
    return {"success": True, "context": {"interface": LIVE_INTERFACE, "timeline": timeline}}


def get_dialog(timeout_ms: int = 8000) -> dict[str, object]:
    """Report LiquiGen's in-app message box (open flag, title, message, buttons)."""

    return _live_context(_run_live_client("get_dialog", (), timeout_ms))


def dismiss_dialog(button: str = "", timeout_ms: int = 8000) -> dict[str, object]:
    """Close LiquiGen's in-app message box, optionally pressing a named button."""

    if not isinstance(button, str):
        raise LiquiGenHostCommandError("button must be a string")
    arguments = ("--value", button.strip())
    return _live_context(_run_live_client("dismiss_dialog", arguments, timeout_ms))


def close_native_dialog() -> dict[str, object]:
    """Cancel Windows dialogs (open/save file pickers) owned by the LiquiGen process."""

    return _live_context(_run_live_client("close_native_dialog", (), 1000))


__all__ = [
    "HOST_COMMAND_INTERFACE",
    "LIVE_INTERFACE",
    "close_native_dialog",
    "dismiss_dialog",
    "get_dialog",
    "get_live_node_parameters",
    "get_live_state",
    "seek_timeline",
    "list_live_nodes",
    "probe_host",
    "select_live_nodes",
    "save_project_as",
    "set_live_node_parameter",
    "HOST_COMMANDS",
    "CONSUMER_ACKNOWLEDGED_COMMANDS",
    "GRAPH_SCOPED_COMMANDS",
    "PROJECT_PATH_COMMANDS",
    "LiquiGenHostCommandError",
    "invoke_host_command",
    "invoke_host_sequence",
    "list_host_commands",
    "resolve_command_client",
]
