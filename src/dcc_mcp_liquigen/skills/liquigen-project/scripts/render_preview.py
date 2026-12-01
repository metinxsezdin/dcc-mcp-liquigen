from typing import Optional

from dcc_mcp_liquigen.live_export import render_preview


def main(
    frame: Optional[int] = None, node: Optional[int] = None, timeout_seconds: float = 300.0
) -> dict[str, object]:
    return render_preview(frame, node, timeout_seconds=timeout_seconds)
