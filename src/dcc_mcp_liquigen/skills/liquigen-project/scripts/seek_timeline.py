from dcc_mcp_liquigen.host_commands import seek_timeline


def main(frame: int, ensure_viewport: bool = True, timeout_ms: int = 60000) -> dict[str, object]:
    return seek_timeline(frame, ensure_viewport=ensure_viewport, timeout_ms=timeout_ms)
