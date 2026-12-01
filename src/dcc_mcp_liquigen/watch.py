"""Keep the LiquiGen MCP adapter bound to a running LiquiGen, unattended.

The adapter binds one exact PID/HWND pair and stops when that process exits.
This watcher:

* finds the running LiquiGen main window (the crash-handler process has none)
  and starts the adapter on a fixed port, rebinding after every restart;
* optionally launches LiquiGen itself when none is running;
* dismisses LiquiGen's "Fatal Error" box after a crash so it can be relaunched;
* remembers the open project and reopens it after a relaunch;
* optionally keeps the window restored but off-screen, so LiquiGen keeps
  rendering (it draws nothing while minimized) without being seen.
"""

from __future__ import annotations

import argparse
import logging
import os
import subprocess
import time
from pathlib import Path
from typing import Callable, Optional

from .runtime import process_is_alive
from .server import start_server, stop_server

logger = logging.getLogger(__name__)

MAIN_WINDOW_CLASS = "SDL_app"
DIALOG_CLASS = "#32770"
FATAL_ERROR_TITLE = "Fatal Error"
OFFSCREEN_MARGIN = 200


def _win32():  # pragma: no cover - Windows only
    import ctypes
    from ctypes import wintypes

    user32 = ctypes.WinDLL("user32", use_last_error=True)
    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    user32.EnumWindows.argtypes = [
        ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM),
        wintypes.LPARAM,
    ]
    user32.GetWindowThreadProcessId.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.DWORD)]
    user32.GetClassNameW.argtypes = [wintypes.HWND, wintypes.LPWSTR, ctypes.c_int]
    user32.GetWindowTextW.argtypes = [wintypes.HWND, wintypes.LPWSTR, ctypes.c_int]
    user32.IsWindowVisible.argtypes = [wintypes.HWND]
    user32.IsWindow.argtypes = [wintypes.HWND]
    user32.IsIconic.argtypes = [wintypes.HWND]
    user32.ShowWindow.argtypes = [wintypes.HWND, ctypes.c_int]
    user32.SetWindowPos.argtypes = [
        wintypes.HWND,
        wintypes.HWND,
        ctypes.c_int,
        ctypes.c_int,
        ctypes.c_int,
        ctypes.c_int,
        wintypes.UINT,
    ]
    user32.GetWindowRect.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.RECT)]
    user32.GetSystemMetrics.argtypes = [ctypes.c_int]
    user32.PostMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
    kernel32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    kernel32.OpenProcess.restype = wintypes.HANDLE
    kernel32.QueryFullProcessImageNameW.argtypes = [
        wintypes.HANDLE,
        wintypes.DWORD,
        wintypes.LPWSTR,
        ctypes.POINTER(wintypes.DWORD),
    ]
    kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
    return ctypes, wintypes, user32, kernel32


def _top_level_windows() -> list[tuple[int, int, str, str]]:  # pragma: no cover
    """(hwnd, pid, class, title) of visible top-level windows."""

    ctypes, wintypes, user32, _kernel32 = _win32()
    found: list[tuple[int, int, str, str]] = []
    callback_type = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)

    @callback_type
    def callback(hwnd, _lparam):
        if not user32.IsWindowVisible(hwnd):
            return True
        owner = wintypes.DWORD()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        class_name = ctypes.create_unicode_buffer(64)
        title = ctypes.create_unicode_buffer(256)
        user32.GetClassNameW(hwnd, class_name, 64)
        user32.GetWindowTextW(hwnd, title, 256)
        found.append((int(hwnd), int(owner.value), class_name.value, title.value))
        return True

    user32.EnumWindows(callback, 0)
    return found


def _image_path(pid: int) -> str:  # pragma: no cover - Windows only
    ctypes, wintypes, _user32, kernel32 = _win32()
    handle = kernel32.OpenProcess(0x1000, False, pid)  # PROCESS_QUERY_LIMITED_INFORMATION
    if not handle:
        return ""
    try:
        buffer = ctypes.create_unicode_buffer(32768)
        size = wintypes.DWORD(len(buffer))
        if not kernel32.QueryFullProcessImageNameW(handle, 0, buffer, ctypes.byref(size)):
            return ""
        return buffer.value
    finally:
        kernel32.CloseHandle(handle)


def _is_liquigen(pid: int) -> bool:
    return Path(_image_path(pid)).name.casefold() == "liquigen.exe"


def find_liquigen_window() -> Optional[tuple[int, int, str]]:
    """Return (pid, hwnd, executable) of a running LiquiGen main window, if any."""

    if os.name != "nt":
        return None
    for hwnd, pid, class_name, _title in _top_level_windows():
        if class_name == MAIN_WINDOW_CLASS and _is_liquigen(pid):
            return pid, hwnd, _image_path(pid)
    return None


def dismiss_fatal_errors() -> int:
    """Confirm LiquiGen's "Fatal Error" boxes (panic) so the process can exit."""

    if os.name != "nt":
        return 0
    _ctypes, _wintypes, user32, _kernel32 = _win32()
    closed = 0
    for hwnd, pid, class_name, title in _top_level_windows():
        if class_name == DIALOG_CLASS and title == FATAL_ERROR_TITLE and _is_liquigen(pid):
            user32.PostMessageW(hwnd, 0x0111, 1, 0)  # WM_COMMAND IDOK
            closed += 1
    return closed


def keep_offscreen(hwnd: int) -> None:
    """Keep the window restored (so it renders) but outside every monitor."""

    if os.name != "nt":
        return
    ctypes, wintypes, user32, _kernel32 = _win32()
    if not user32.IsWindow(hwnd):
        return
    if user32.IsIconic(hwnd):
        user32.ShowWindow(hwnd, 4)  # SW_SHOWNOACTIVATE
    left = user32.GetSystemMetrics(76)  # SM_XVIRTUALSCREEN
    width = user32.GetSystemMetrics(78)  # SM_CXVIRTUALSCREEN
    target_x = left + width + OFFSCREEN_MARGIN
    rect = wintypes.RECT()
    user32.GetWindowRect(hwnd, ctypes.byref(rect))
    if rect.left != target_x:
        flags = 0x0001 | 0x0010 | 0x0200  # SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER
        user32.SetWindowPos(hwnd, 1, target_x, 0, 0, 0, flags)  # HWND_BOTTOM


def bring_onscreen(hwnd: int) -> None:
    """Move the window back onto the primary monitor (for when a person wants to look)."""

    if os.name != "nt":
        return
    _ctypes, _wintypes, user32, _kernel32 = _win32()
    user32.ShowWindow(hwnd, 9)  # SW_RESTORE
    user32.SetWindowPos(hwnd, 0, 80, 80, 0, 0, 0x0001 | 0x0004)  # SWP_NOSIZE | SWP_NOZORDER


def _state_file() -> Path:
    local = os.environ.get("LOCALAPPDATA") or str(Path.home())
    return Path(local) / "dcc-mcp-liquigen" / "last_project.txt"


def remember_project(path: Optional[str]) -> None:
    if not path:
        return
    try:
        target = _state_file()
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(path, encoding="utf-8")
    except OSError:
        pass


def last_project() -> Optional[str]:
    try:
        value = _state_file().read_text(encoding="utf-8").strip()
    except OSError:
        return None
    return value if value and Path(value).is_file() else None


def _current_project() -> Optional[str]:
    from .host_commands import get_live_state

    state = get_live_state()["context"]
    project = state.get("project") if isinstance(state, dict) else None
    path = project.get("path") if isinstance(project, dict) else None
    return str(path) if path else None


def _reopen(path: str) -> None:
    from .host_commands import _run_live_client

    _run_live_client("open_project_path", ("--project-path", path), 30000)


def launch_liquigen(executable: str) -> subprocess.Popen:
    """Start LiquiGen detached from the watcher."""

    flags = 0
    if os.name == "nt":
        flags = subprocess.DETACHED_PROCESS | subprocess.CREATE_NEW_PROCESS_GROUP
    return subprocess.Popen([executable], close_fds=True, creationflags=flags)


def watch(
    *,
    port: int = 8765,
    allowed_roots: tuple[str, ...] | list[str] = (),
    version: Optional[str] = None,
    poll_seconds: float = 2.0,
    executable: Optional[str] = None,
    offscreen: bool = False,
    restore_project: bool = True,
    launch_wait_seconds: float = 90.0,
    finder: Callable[[], Optional[tuple[int, int, str]]] = find_liquigen_window,
    should_stop: Callable[[], bool] = lambda: False,
) -> None:
    """Bind the adapter to each LiquiGen instance in turn until ``should_stop``."""

    if allowed_roots:
        os.environ["DCC_MCP_LIQUIGEN_ALLOWED_ROOTS"] = os.pathsep.join(
            str(Path(root).expanduser().resolve(strict=True)) for root in allowed_roots
        )
    if offscreen:
        os.environ["DCC_MCP_LIQUIGEN_OFFSCREEN"] = "1"
    relaunched = False
    while not should_stop():
        dismiss_fatal_errors()
        target = finder()
        if target is None:
            if executable:
                logger.info("starting LiquiGen: %s", executable)
                launch_liquigen(executable)
                deadline = time.monotonic() + launch_wait_seconds
                while target is None and time.monotonic() < deadline and not should_stop():
                    time.sleep(1.0)
                    target = finder()
                relaunched = target is not None
            if target is None:
                time.sleep(poll_seconds)
                continue
        pid, hwnd, path = target
        logger.info("binding LiquiGen pid=%s hwnd=%s", pid, hwnd)
        try:
            start_server(
                dcc_pid=pid,
                dcc_window_handle=hwnd,
                executable=path,
                dcc_version=version,
                port=port,
            )
            if offscreen:
                keep_offscreen(hwnd)
            if relaunched and restore_project and (previous := last_project()):
                try:
                    time.sleep(3.0)  # let LiquiGen finish starting up
                    _reopen(previous)
                    logger.info("reopened %s", previous)
                except Exception:
                    logger.exception("could not reopen %s", previous)
            relaunched = False
            ticks = 0
            while process_is_alive(pid) and not should_stop():
                time.sleep(1.0)
                ticks += 1
                if offscreen:
                    keep_offscreen(hwnd)
                if dismiss_fatal_errors():
                    logger.warning("LiquiGen crashed (Fatal Error dismissed)")
                if ticks % 10 == 0:
                    try:
                        remember_project(_current_project())
                    except Exception:  # host busy or shutting down
                        pass
        except Exception:  # keep watching; a bad bind must not end the loop
            logger.exception("adapter failed for LiquiGen pid=%s", pid)
            time.sleep(poll_seconds)
        finally:
            stop_server()
        logger.info("LiquiGen pid=%s exited; waiting for the next instance", pid)
        relaunched = bool(executable)


def main(argv: Optional[list[str]] = None) -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, default=8765)
    parser.add_argument("--allowed-root", action="append", default=[])
    parser.add_argument("--version", help="Override the detected LiquiGen version")
    parser.add_argument("--hook-dll", help="Approved hook DLL (default: next to the client)")
    parser.add_argument("--command-client", help="Semantic command client executable")
    parser.add_argument("--poll-seconds", type=float, default=2.0)
    parser.add_argument(
        "--executable",
        help="LiquiGen.exe to launch when none is running (and relaunch after a crash)",
    )
    parser.add_argument(
        "--offscreen",
        action="store_true",
        help="Keep LiquiGen restored but off-screen so it renders without being seen",
    )
    parser.add_argument(
        "--no-restore-project",
        action="store_true",
        help="Do not reopen the last project after a relaunch",
    )
    args = parser.parse_args(argv)
    logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(message)s")
    if args.hook_dll:
        os.environ["DCC_MCP_LIQUIGEN_COMMAND_HOOK_DLL"] = str(
            Path(args.hook_dll).expanduser().resolve(strict=True)
        )
    if args.command_client:
        os.environ["DCC_MCP_LIQUIGEN_COMMAND_CLIENT"] = str(
            Path(args.command_client).expanduser().resolve(strict=True)
        )
    executable = None
    if args.executable:
        executable = str(Path(args.executable).expanduser().resolve(strict=True))
    try:
        watch(
            port=args.port,
            allowed_roots=args.allowed_root,
            version=args.version,
            poll_seconds=args.poll_seconds,
            executable=executable,
            offscreen=args.offscreen,
            restore_project=not args.no_restore_project,
        )
    except KeyboardInterrupt:
        pass


__all__ = [
    "MAIN_WINDOW_CLASS",
    "bring_onscreen",
    "dismiss_fatal_errors",
    "find_liquigen_window",
    "keep_offscreen",
    "last_project",
    "launch_liquigen",
    "main",
    "remember_project",
    "watch",
]
