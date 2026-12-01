from dcc_mcp_liquigen.host_commands import probe_host


def main(timeout_ms: int = 8000) -> dict[str, object]:
    return probe_host(timeout_ms=timeout_ms)
