from dcc_mcp_liquigen.host_commands import get_dialog


def main(timeout_ms: int = 8000) -> dict[str, object]:
    return get_dialog(timeout_ms=timeout_ms)
