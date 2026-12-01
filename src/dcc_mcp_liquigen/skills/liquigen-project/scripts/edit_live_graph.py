from dcc_mcp_liquigen.skill_tools import edit_live_graph


def main(operations: list, timeout_ms: int = 30000) -> dict[str, object]:
    return edit_live_graph(operations, timeout_ms=timeout_ms)
