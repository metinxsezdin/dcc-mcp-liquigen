from typing import Optional

from dcc_mcp_liquigen.live_export import export_and_wait


def main(
    node: Optional[int] = None,
    directory: Optional[str] = None,
    timeout_seconds: float = 600.0,
    stable_seconds: float = 3.0,
) -> dict[str, object]:
    return export_and_wait(
        node, directory, timeout_seconds=timeout_seconds, stable_seconds=stable_seconds
    )
