from dcc_mcp_liquigen.host_commands import save_project_as


def main(path: str, timeout_ms: int = 30000) -> dict[str, object]:
    return save_project_as(path, timeout_ms=timeout_ms)
