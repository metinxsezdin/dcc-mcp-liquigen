from typing import Optional

from dcc_mcp_liquigen.host_commands import select_live_nodes


def main(nodes: Optional[list] = None, timeout_ms: int = 8000) -> dict[str, object]:
    return select_live_nodes(list(nodes or []), timeout_ms=timeout_ms)
