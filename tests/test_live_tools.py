import pytest

import dcc_mcp_liquigen.host_commands as host_commands
from dcc_mcp_liquigen.host_commands import LiquiGenHostCommandError


@pytest.fixture()
def recorded(monkeypatch):
    calls = []

    def fake_run(command, extra_arguments=(), timeout_ms=8000, **kwargs):
        calls.append((command, tuple(extra_arguments), kwargs))
        result = {"status": "consumed", "result": {"ok": True}}
        if command == "get_live_state":
            result["result"] = {"timeline": {"frame": 12, "time": 0.2, "fps": 60}}
        return result

    monkeypatch.setattr(host_commands, "_run_live_client", fake_run)
    monkeypatch.setattr(
        host_commands, "invoke_host_command", lambda *a, **k: {"status": "consumed"}
    )
    return calls


@pytest.mark.parametrize("node, expected", [(9, "9"), ("14/1", "14/1"), (" 3 ", "3")])
def test_node_selectors_accept_indices_and_subgraph_paths(recorded, node, expected):
    host_commands.get_live_node_parameters(node)
    assert recorded[-1][1] == ("--node", expected)


@pytest.mark.parametrize("node", [-1, True, "a/b", "1//2", "/1", 1.5])
def test_invalid_node_selectors_are_rejected(recorded, node):
    with pytest.raises(LiquiGenHostCommandError):
        host_commands.get_live_node_parameters(node)
    assert recorded == []


def test_list_live_nodes_root_and_subgraph(recorded):
    host_commands.list_live_nodes()
    host_commands.list_live_nodes("14")
    assert recorded[0][:2] == ("list_nodes", ())
    assert recorded[1][:2] == ("list_nodes", ("--node", "14"))


def test_select_live_nodes_builds_a_comma_list(recorded):
    host_commands.select_live_nodes([11, 12])
    host_commands.select_live_nodes([])
    assert recorded[0][:2] == ("select_nodes", ("--value", "11,12"))
    assert recorded[1][:2] == ("select_nodes", ("--value", ""))


@pytest.mark.parametrize("nodes", ["1,2", [1, -2], [True]])
def test_select_live_nodes_validates_input(recorded, nodes):
    with pytest.raises(LiquiGenHostCommandError):
        host_commands.select_live_nodes(nodes)


def test_set_live_node_parameter_formats_values(recorded):
    host_commands.set_live_node_parameter(9, "expanded", True)
    host_commands.set_live_node_parameter("14/0", "strength", 0.5)
    assert recorded[0][1] == ("--node", "9", "--field", "expanded", "--value", "true")
    assert recorded[1][1] == ("--node", "14/0", "--field", "strength", "--value", "0.5")


def test_probe_returns_a_report_even_when_checks_fail(recorded):
    host_commands.probe_host()
    assert recorded[-1][0] == "probe"
    assert recorded[-1][2] == {"allow_failure": True}


def test_seek_timeline_verifies_the_reached_frame(recorded):
    assert host_commands.seek_timeline(12)["context"]["timeline"]["frame"] == 12
    with pytest.raises(LiquiGenHostCommandError, match="stopped at frame 12"):
        host_commands.seek_timeline(30)


def test_single_selection_refusal_carries_a_hint(monkeypatch, tmp_path):
    class Completed:
        returncode = 1
        stdout = (
            '{"success":false,"interface":"liquigen.host.command.invoke.v1",'
            '"status":"invalid_parameter"}'
        )

    client = tmp_path / "dcc_mcp_liquigen_command_client.exe"
    client.write_bytes(b"")

    class Binding:
        pid = 1
        window_handle = 2

    monkeypatch.setattr(host_commands.subprocess, "run", lambda *a, **k: Completed())
    with pytest.raises(LiquiGenHostCommandError, match="single-node selections"):
        host_commands.invoke_host_command("duplicate_selected", binding=Binding(), client=client)
