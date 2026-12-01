from dcc_mcp_liquigen.host_commands import get_live_state


def main(timeout_ms: int = 8000) -> dict[str, object]:
    return get_live_state(timeout_ms=timeout_ms)
