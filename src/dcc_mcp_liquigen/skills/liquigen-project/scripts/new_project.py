from dcc_mcp_liquigen.live_project import DEFAULT_TEMPLATE, new_project


def main(
    destination: str, source: str = DEFAULT_TEMPLATE, timeout_ms: int = 30000
) -> dict[str, object]:
    return new_project(destination, source, timeout_ms=timeout_ms)
