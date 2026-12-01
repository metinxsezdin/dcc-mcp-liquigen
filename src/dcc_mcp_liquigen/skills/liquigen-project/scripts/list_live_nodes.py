from typing import Optional, Union

from dcc_mcp_liquigen.host_commands import list_live_nodes


def main(subgraph: Optional[Union[int, str]] = None, timeout_ms: int = 8000) -> dict[str, object]:
    return list_live_nodes(subgraph, timeout_ms=timeout_ms)
