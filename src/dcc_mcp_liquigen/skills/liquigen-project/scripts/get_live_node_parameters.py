from typing import Union

from dcc_mcp_liquigen.host_commands import get_live_node_parameters


def main(node: Union[int, str], timeout_ms: int = 8000) -> dict[str, object]:
    return get_live_node_parameters(node, timeout_ms=timeout_ms)
