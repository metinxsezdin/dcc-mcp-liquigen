from dcc_mcp_liquigen.live_import import import_file


def main(path: str, timeout_seconds: float = 30.0) -> dict[str, object]:
    return import_file(path, timeout_seconds=timeout_seconds)
