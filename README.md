# dcc-mcp-liquigen

Unofficial DCC-MCP adapter for LiquiGen. Inspect and edit project graphs,
execute supported host commands, and validate exported assets.

<!-- dcc-mcp-coverage-pointer:start -->
<!-- Generated from dcc-mcp-catalog.yml by scripts/generate_adapter_pointer.py in dcc-mcp/dcc-mcp-core. Do not edit by hand. -->
## Part of the DCC-MCP host matrix

**dcc-mcp-liquigen** — LiquiGen adapter with typed node-graph inspection, simulation
controls, VAT export, and Unreal Engine handoff.

It is one of **48 host adapters** in the DCC-MCP catalog. Every adapter speaks the same
MCP protocol and builds on the same core runtime contract; each one exposes the tools
its own host needs on top of that.

- [All host adapters and install metadata](https://dcc-mcp.github.io/ecosystem)
- [Host matrix on the core README](https://github.com/dcc-mcp/dcc-mcp-core#readme)
- [Showcase](https://dcc-mcp.github.io/showcase)

This block is generated from the catalog entry in
[`dcc-mcp-catalog.yml`](https://github.com/dcc-mcp/dcc-mcp-core/blob/main/dcc-mcp-catalog.yml).
Re-run the generator after changing the catalog.
<!-- dcc-mcp-coverage-pointer:end -->

## Capabilities

- Discover installed presets and node schemas.
- Inspect nodes, parameters, animation and connections.
- Apply validated graph transactions to a new project file.
- Open projects and run bounded playback, save and export commands.
- Validate VAT, Alembic and image export bundles.
- Drive a running LiquiGen end to end: read and write live node parameters,
  edit the graph, scrub the timeline, answer dialogs, import models, start
  projects from templates and render preview frames, all without anyone
  touching the LiquiGen window.

Host operations bind to one exact LiquiGen process and window. Graph writes
preserve the source file and validate the resulting document. Unsupported
interfaces return a compatibility error; this is not a vendor-supported SDK.

Tested LiquiGen versions: **1.0.5** and **1.2.0**. The native command bridge
resolves its hook points by byte signature, so `probe_host` reports which
ones still match after a LiquiGen update.

## Install and run

Install LiquiGen separately, then install the adapter:

```powershell
uv tool install dcc-mcp-liquigen
```

Attach to a running LiquiGen instance:

```powershell
dcc-mcp-liquigen --pid <PID> --window-handle <HWND> `
  --executable <ABSOLUTE-LIQUIGEN-EXE> --version <VERSION> `
  --allowed-root <ABSOLUTE-WORKSPACE>
```

With a locally built native command bridge, the standalone launcher can start
LiquiGen and bind its window:

```powershell
dcc-mcp-liquigen-launch --executable <ABSOLUTE-LIQUIGEN-EXE> `
  --hook-dll <ABSOLUTE-HOOK-DLL> --allowed-root <ABSOLUTE-WORKSPACE>
```

`DCC_MCP_LIQUIGEN_COMMAND_HOOK_DLL` can also select the hook for an attached
instance. Pass the detected application version with `--version`, or set
`DCC_MCP_LIQUIGEN_VERSION` (it is otherwise read from the release notes
embedded in `LiquiGen.exe`). Public packages do not include native bridge
binaries; see [distribution](docs/distribution.md) for build profiles and
[the bridge README](native/liquigen-command-bridge/README.md) for the
LiquiGen 1.2.0 profile.

Use `dcc-mcp-cli list`, then `search`, `describe` and `call` to discover tools.
The optional `dcc-mcp-liquigen-menu` command provides an external companion menu
for a bound instance; it is not a native LiquiGen menu.

### Unattended host (watcher)

`dcc-mcp-liquigen-watch` keeps one MCP endpoint alive across LiquiGen
restarts:

```powershell
dcc-mcp-liquigen-watch --port 8765 --allowed-root <ABSOLUTE-WORKSPACE> `
  --executable <ABSOLUTE-LIQUIGEN-EXE> --offscreen
```

- `--executable` launches LiquiGen when it is not running and relaunches it
  after a crash, reopening the last project (`--no-restore-project` turns
  that off). LiquiGen "Fatal Error" boxes are dismissed automatically.
- `--offscreen` parks the window outside the visible desktop. LiquiGen draws
  nothing while minimized, so the window is never minimized; it keeps
  rendering where no one sees it. `show_liquigen_window` brings it back.

Point an MCP client at `http://127.0.0.1:8765/mcp`.

## Live host tools

| Area | Tools |
| --- | --- |
| State | `get_live_state` (playback, layout, timeline, project, export nodes), `probe_host` |
| Nodes | `list_live_nodes` (with subgraph paths such as `14/1`), `get_live_node_parameters`, `set_live_node_parameter`, `select_live_nodes` |
| Graph | `edit_live_graph` (validated transaction on a snapshot, then reload), graph commands such as `duplicate_selected`, `undo`, `redo`, `convert_to_subgraph` |
| Timeline | `play_timeline`, `pause_timeline`, `seek_timeline` |
| Projects | `new_project` (from an installed template or preset), `open_project_path`, `save_project_as` |
| Import and export | `import_file` (OBJ, FBX, Alembic, ...), `export_and_wait`, `render_preview` (one frame to PNG) |
| Dialogs | `get_dialog`, `dismiss_dialog`, `close_native_dialog` |
| Window | `show_liquigen_window` |

Parameters are addressed by name through LiquiGen's runtime type information:
vectors take `x,y,z`, enums take member names, and keyframed parameters
refuse static writes (edit them with `edit_live_graph`). Root-graph parameter
writes join LiquiGen's undo history.

Known LiquiGen 1.2.0 behaviour the tools work around:

- Delete, duplicate, copy, cut and align ignore a single selected node and act
  on everything, so the bridge refuses them for one-node selections.
- Export Selected does nothing and Export All validates every export node,
  including disabled and bypassed ones. `render_preview` therefore points the
  other export nodes at a throwaway folder for the preview frame and restores
  all of their settings afterwards.
- The Export tab freezes playback; switch to the viewport tab before playing.

## Examples and development

- [Examples](examples/README.md): export preparation and Unreal receivers.
- [Automation contract](docs/automation-boundary.md).
- [Contributing](CONTRIBUTING.md): build and test instructions.
- [UI bridge contract](docs/semantic-ui-bridge.md).

```powershell
vx setup
vx just check
vx just build
```

## License

Adapter source is available under the [MIT License](LICENSE). LiquiGen is a
separate commercial product. Vendor software, presets, projects and licenses
are not included. This project is not affiliated with or endorsed by JangaFX.
