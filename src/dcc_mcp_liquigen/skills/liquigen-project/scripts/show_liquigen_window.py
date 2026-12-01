from dcc_mcp_liquigen.runtime import runtime_from_env
from dcc_mcp_liquigen.watch import bring_onscreen


def main() -> dict[str, object]:
    binding = runtime_from_env()
    bring_onscreen(binding.window_handle)
    return {"success": True, "context": {"window": binding.window_handle}}
