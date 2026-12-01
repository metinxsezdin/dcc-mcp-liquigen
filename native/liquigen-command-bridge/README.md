# LiquiGen semantic command bridge

This local Windows bridge drives the bound LiquiGen instance from inside its
own UI thread. A `WH_GETMESSAGE` hook installed for the exact PID/HWND pair
receives one request at a time through a named shared mapping. It does not
send mouse or keyboard input and it does not expose arbitrary memory writes or
native function calls.

## Profile: LiquiGen 1.2.0

Every host function, global slot and command literal is resolved at runtime by
bounded instruction signatures; executable hashes are not used. A mismatched
build fails closed with `profile_mismatch`. Run the read-only `probe` command
(MCP tool `probe_host`) to see exactly which signature or literal moved after a
LiquiGen update.

LiquiGen 1.2.0 clears its triggered-command set at frame start, so commands
are inserted from inside a detour immediately before the host function that
consumes them, and acknowledged only when that function erased them:

| Consumer | Commands |
| --- | --- |
| Node-graph panel | export, graph view, select/duplicate/delete/copy/paste/cut/align/arrange, subgraph navigation |
| Main menu | play/pause (confirmed over several frames), reset, step-once, `seek_frame`, palettes, layout, tabs, viewport toggles |
| Frame callback | project open/save, undo/redo, `open_project_path`, `save_project_as` |
| Message loop (no frame needed) | node list/parameters, `set_node_parameter`, `select_nodes`, live state, probe, Home screen state |
| Dialog draw | `get_dialog`, `dismiss_dialog` |

Node parameters are addressed by name through the Odin runtime type table
(`.odinti`): `Node.variant` names the concrete node struct, whose fields give
offsets and types. String fields are assigned with LiquiGen's own
clone-and-free helper and allocator; bool/int/float/enum/vector fields are
stored in place. Parameters driven by keyframes are reported as `automated`
and refuse static writes. Subgraph children are addressed as `i/j`.

LiquiGen draws no frames while minimized, so frame-bound commands restore the
window without activating it and at the bottom of the z-order; message-loop
commands work while minimized. LiquiGen ignores single-node selections for
delete/duplicate/copy/cut/align, so the bridge refuses them instead of acting
on the whole graph.

Licensing, activation, quit, raw input, and arbitrary command names are
intentionally outside this bridge.

## Configure the bridge location

Set `DCC_MCP_LIQUIGEN_COMMAND_HOOK_DLL` to the fully qualified path of the
approved hook DLL. When the variable is absent, the client uses the hook DLL
next to itself. The client copies the DLL to
`%LOCALAPPDATA%\dcc-mcp-liquigen\hooks\dcc_mcp_liquigen_command_hook-<hash>.dll`
and loads that copy, so LiquiGen never pins the build output and a rebuilt hook
is picked up without restarting LiquiGen. No registry write or global DLL
search-path change is required.

## Build

```powershell
cmake -S native/liquigen-command-bridge -B .artifacts/liquigen-command-bridge-build -A x64
cmake --build .artifacts/liquigen-command-bridge-build --config Release
.artifacts/liquigen-command-bridge-build/Release/liquigen_command_set_test.exe
```

The Python adapter finds the client in that build directory by default.
`dcc-mcp-liquigen-watch --allowed-root <dir>` keeps the MCP adapter bound to
whichever LiquiGen instance is running, across restarts.
