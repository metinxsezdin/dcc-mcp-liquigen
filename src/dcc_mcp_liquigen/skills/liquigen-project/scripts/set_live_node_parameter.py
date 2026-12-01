from typing import Union

from dcc_mcp_liquigen.host_commands import set_live_node_parameter


def main(
    node: Union[int, str],
    field: str,
    value: Union[str, int, float, bool],
    timeout_ms: int = 8000,
) -> dict[str, object]:
    return set_live_node_parameter(node, field, value, timeout_ms=timeout_ms)
