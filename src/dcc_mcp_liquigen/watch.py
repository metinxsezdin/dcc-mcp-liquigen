"""Keep the LiquiGen MCP adapter bound to whichever LiquiGen instance is running.

The adapter binds one exact PID/HWND pair and stops when that process exits.
This watcher finds the running LiquiGen main window (the crash-handler
process has none), starts the adapter on a fixed port, and rebinds
automatically after LiquiGen is closed and started again.
"""

from __future__ import annotations

import argparse
import logging
import os
import time
from pathlib import Path
from typing import Callable, Optional, Sequence

from .runtime import process_is_alive
from .server import start_server, stop_server

logger = logging.getLogger(__name__)

MAIN_WINDOW_CLASS = "SDL_app"


def find_liquigen_window() -> Optional[tuple[int, int, str]]:
    """Return (pid, hwnd, executable) of a running LiquiGen main window, if any."""

    if os.name != "nt":
        return None
    import ctypes
    from ctypes import wintypes

    user32 = ctypes.WinDLL("user32", use_last_error=True)
    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    callback_type = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    user32.EnumWindows.argtypes = [callback_type, wintypes.LPARAM]
    user32.GetWindowThreadProcessId.argtypes = [wintypes.HWND, ctypes.POINTER(wintypes.DWORD)]
    user32.GetClassNameW.argtypes = [wintypes.HWND, wintypes.LPWSTR, ctypes.c_int]
    user32.IsWindowVisible.argtypes = [wintypes.HWND]
    kernel32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    kernel32.OpenProcess.restype = wintypes.HANDLE
    kernel32.QueryFullProcessImageNameW.argtypes = [
        wintypes.HANDLE,
        wintypes.DWORD,
        wintypes.LPWSTR,
        ctypes.POINTER(wintypes.DWORD),
    ]
    kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
    found: list[tuple[int, int, str]] = []

    def image_path(pid: int) -> str:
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

    @callback_type
    def callback(hwnd: int, _lparam: int) -> bool:
        class_name = ctypes.create_unicode_buffer(64)
        if not user32.IsWindowVisible(hwnd) or not user32.GetClassNameW(hwnd, class_name, 64):
            return True
        if class_name.value != MAIN_WINDOW_CLASS:
            return True
        owner = wintypes.DWORD()
        if not user32.GetWindowThreadProcessId(hwnd, ctypes.byref(owner)):
            return True
        executable = image_path(int(owner.value))
        if Path(executable).name.casefold() == "liquigen.exe":
            found.append((int(owner.value), int(hwnd), executable))
            return False
        return True

    user32.EnumWindows(callback, 0)
    return found[0] if found else None


def watch(
    *,
    port: int = 8765,
    allowed_roots: Sequence[str] = (),
    version: Optional[str] = None,
    poll_seconds: float = 2.0,
    finder: Callable[[], Optional[tuple[int, int, str]]] = find_liquigen_window,
    should_stop: Callable[[], bool] = lambda: False,
) -> None:
    """Bind the adapter to each LiquiGen instance in turn until ``should_stop``."""

    if allowed_roots:
        os.environ["DCC_MCP_LIQUIGEN_ALLOWED_ROOTS"] = os.pathsep.join(
            str(Path(root).expanduser().resolve(strict=True)) for root in allowed_roots
        )
    while not should_stop():
        target = finder()
        if target is None:
            time.sleep(poll_seconds)
            continue
        pid, hwnd, executable = target
        logger.info("binding LiquiGen pid=%s hwnd=%s", pid, hwnd)
        try:
            start_server(
                dcc_pid=pid,
                dcc_window_handle=hwnd,
                executable=executable,
                dcc_version=version,
                port=port,
            )
            while process_is_alive(pid) and not should_stop():
                time.sleep(1.0)
        except Exception:  # keep watching; a bad bind must not end the loop
            logger.exception("adapter failed for LiquiGen pid=%s", pid)
            time.sleep(poll_seconds)
        finally:
            stop_server()
        logger.info("LiquiGen pid=%s exited; waiting for the next instance", pid)


def main(argv: Optional[Sequence[str]] = None) -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, default=8765)
    parser.add_argument("--allowed-root", action="append", default=[])
    parser.add_argument("--version", help="Override the detected LiquiGen version")
    parser.add_argument("--hook-dll", help="Approved hook DLL (default: next to the client)")
    parser.add_argument("--command-client", help="Semantic command client executable")
    parser.add_argument("--poll-seconds", type=float, default=2.0)
    args = parser.parse_args(list(argv) if argv is not None else None)
    logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(message)s")
    if args.hook_dll:
        os.environ["DCC_MCP_LIQUIGEN_COMMAND_HOOK_DLL"] = str(
            Path(args.hook_dll).expanduser().resolve(strict=True)
        )
    if args.command_client:
        os.environ["DCC_MCP_LIQUIGEN_COMMAND_CLIENT"] = str(
            Path(args.command_client).expanduser().resolve(strict=True)
        )
    try:
        watch(
            port=args.port,
            allowed_roots=args.allowed_root,
            version=args.version,
            poll_seconds=args.poll_seconds,
        )
    except KeyboardInterrupt:
        pass


__all__ = ["MAIN_WINDOW_CLASS", "find_liquigen_window", "main", "watch"]
