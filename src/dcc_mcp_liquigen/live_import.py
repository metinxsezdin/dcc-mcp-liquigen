"""Import a mesh/animation file into the running LiquiGen without user input.

LiquiGen creates Import nodes only through its "import-file" command, which
opens a Windows file dialog. The command is triggered through the bridge and
the dialog it opens (owned by the bound LiquiGen process) is filled with the
requested path and confirmed, exactly as a user would.
"""

from __future__ import annotations

import os
import subprocess
import time
from pathlib import Path
from typing import Callable, Optional

from .host_commands import (
    HOST_COMMAND_INTERFACE,
    LiquiGenHostCommandError,
    get_live_node_parameters,
    list_live_nodes,
    resolve_command_client,
)
from .project import allowed_roots_from_env
from .runtime import runtime_from_env

DIALOG_CLASS = "#32770"
IMPORT_NODE_TYPE = "Import"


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


def _user32():  # pragma: no cover - Windows only
    import ctypes
    from ctypes import wintypes

    user32 = ctypes.WinDLL("user32", use_last_error=True)
    user32.EnumWindows.argtypes = [
        ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM),
        wintypes.LPARAM,
    ]
    user32.EnumChildWindows.argtypes = [
        wintypes.HWND,
        ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM),
        wintypes.LPARAM,
    ]
    user32.GetWindowThreadProcessId.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.DWORD)]
    user32.GetClassNameW.argtypes = [wintypes.HWND, wintypes.LPWSTR, ctypes.c_int]
    user32.IsWindowVisible.argtypes = [wintypes.HWND]
    user32.GetParent.argtypes = [wintypes.HWND]
    user32.GetParent.restype = wintypes.HWND
    user32.GetDlgItem.argtypes = [wintypes.HWND, ctypes.c_int]
    user32.GetDlgItem.restype = wintypes.HWND
    user32.SendMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPVOID]
    user32.SendMessageW.restype = ctypes.c_ssize_t
    user32.PostMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
    return ctypes, wintypes, user32


def find_file_dialogs(pid: int) -> list[int]:  # pragma: no cover - Windows only
    """Visible Windows dialogs (#32770) owned by ``pid``."""

    ctypes, wintypes, user32 = _user32()
    found: list[int] = []
    callback_type = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)

    @callback_type
    def callback(hwnd, _lparam):
        owner = wintypes.DWORD()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        name = ctypes.create_unicode_buffer(64)
        if (
            int(owner.value) == pid
            and user32.IsWindowVisible(hwnd)
            and user32.GetClassNameW(hwnd, name, 64)
            and name.value == DIALOG_CLASS
        ):
            found.append(int(hwnd))
        return True

    user32.EnumWindows(callback, 0)
    return found


FILE_NAME_COMBO_ID = 0x47C  # cmb13: the "File name" box of Windows file dialogs
IDOK = 1


def fill_file_dialog(dialog: int, path: str) -> bool:  # pragma: no cover - Windows only
    """Type ``path`` into the dialog's File-name box and confirm with OK/Open.

    The File-name box is located by its standard control id (the address bar
    is also an Edit inside a ComboBox, so the class alone is ambiguous).
    """

    ctypes, wintypes, user32 = _user32()
    user32.GetDlgCtrlID.argtypes = [wintypes.HWND]
    WM_SETTEXT = 0x000C
    WM_COMMAND = 0x0111
    file_name_edit: list[int] = []
    callback_type = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)

    def class_of(hwnd: int) -> str:
        name = ctypes.create_unicode_buffer(64)
        user32.GetClassNameW(hwnd, name, 64)
        return name.value

    def inside_file_name_combo(hwnd: int) -> bool:
        current = user32.GetParent(hwnd)
        for _ in range(4):
            if not current:
                return False
            if user32.GetDlgCtrlID(current) == FILE_NAME_COMBO_ID:
                return True
            current = user32.GetParent(current)
        return False

    @callback_type
    def callback(hwnd, _lparam):
        if class_of(hwnd) == "Edit" and inside_file_name_combo(hwnd):
            file_name_edit.append(int(hwnd))
            return False
        return True

    user32.EnumChildWindows(dialog, callback, 0)
    if not file_name_edit:
        return False
    text = ctypes.create_unicode_buffer(path)
    user32.SendMessageW(file_name_edit[0], WM_SETTEXT, 0, ctypes.cast(text, ctypes.c_void_p))
    ok_button = user32.GetDlgItem(dialog, IDOK)
    user32.PostMessageW(dialog, WM_COMMAND, IDOK, int(ok_button or 0))
    return True


def import_file(
    path: str,
    timeout_seconds: float = 30.0,
    *,
    sleep: Callable[[float], None] = time.sleep,
) -> dict[str, object]:
    """Import ``path`` (mesh, animated mesh or scene file) as a new Import node."""

    source = Path(path).expanduser().resolve()
    if not source.is_file():
        raise LiquiGenHostCommandError("file does not exist")
    if not _within_allowed_roots(source):
        raise LiquiGenHostCommandError("file is outside configured allowed roots")
    binding = runtime_from_env()
    client = resolve_command_client(required=True)
    assert client is not None
    before = list_live_nodes()["context"]
    before_count = int(before.get("count", 0)) if isinstance(before, dict) else 0

    startupinfo = None
    creationflags = 0
    if os.name == "nt":
        startupinfo = subprocess.STARTUPINFO()
        startupinfo.dwFlags |= subprocess.STARTF_USESHOWWINDOW
        creationflags = subprocess.CREATE_NO_WINDOW
    process = subprocess.Popen(
        [
            str(client),
            "--pid",
            str(binding.pid),
            "--hwnd",
            str(binding.window_handle),
            "--command",
            "import_file",
            "--timeout-ms",
            str(int(timeout_seconds * 1000)),
        ],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        encoding="utf-8",
        errors="replace",
        startupinfo=startupinfo,
        creationflags=creationflags,
    )
    filled = False
    deadline = time.monotonic() + timeout_seconds
    try:
        while time.monotonic() < deadline and process.poll() is None:
            dialogs = find_file_dialogs(binding.pid)
            if dialogs:
                sleep(0.4)  # let the dialog finish building its controls
                for dialog in dialogs:
                    if fill_file_dialog(dialog, str(source)):
                        filled = True
            if filled:
                break
            sleep(0.1)
        output, _ = process.communicate(timeout=max(1.0, deadline - time.monotonic()) + 10.0)
    except subprocess.TimeoutExpired:
        process.kill()
        raise LiquiGenHostCommandError("LiquiGen import did not finish") from None
    if not filled:
        raise LiquiGenHostCommandError("LiquiGen did not open its import dialog")
    if HOST_COMMAND_INTERFACE not in output:
        raise LiquiGenHostCommandError("LiquiGen command client returned no result")

    # Loading the file can take a few frames; wait for the node to appear.
    created: Optional[dict] = None
    settle_deadline = time.monotonic() + 15.0
    while created is None and time.monotonic() < settle_deadline:
        after = list_live_nodes()["context"]
        nodes = after.get("nodes", []) if isinstance(after, dict) else []
        for node in nodes[before_count:]:
            if isinstance(node, dict) and node.get("type") == IMPORT_NODE_TYPE:
                created = node
        if created is None:
            sleep(0.5)
    if created is None:
        raise LiquiGenHostCommandError("no Import node was created (unsupported file?)")
    parameters = get_live_node_parameters(created["index"])["context"]
    fields = parameters.get("fields", []) if isinstance(parameters, dict) else []
    filename = next(
        (f.get("value") for f in fields if isinstance(f, dict) and f.get("name") == "filename"),
        None,
    )
    return {
        "success": True,
        "context": {
            "interface": "liquigen.host.live.import.v1",
            "node": created,
            "filename": filename,
            "completion_boundary": "LiquiGen created an Import node for the file",
        },
    }


__all__ = ["fill_file_dialog", "find_file_dialogs", "import_file"]
