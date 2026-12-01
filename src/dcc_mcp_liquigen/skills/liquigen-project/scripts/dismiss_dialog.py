from dcc_mcp_liquigen.host_commands import dismiss_dialog


def main(button: str = "", timeout_ms: int = 8000) -> dict[str, object]:
    return dismiss_dialog(button, timeout_ms=timeout_ms)
