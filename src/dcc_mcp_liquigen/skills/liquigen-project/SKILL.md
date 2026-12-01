---
name: liquigen-project
description: >-
  Inspect and transactionally edit bounded LiquiGen projects, discover official
  node schemas and presets, compile replayable liquid recipes, and validate
  LiquiGen exports for Unreal handoff.
license: MIT
compatibility: "Python 3.9+, LiquiGen version-advisory interface probing, dcc-mcp-core 0.20.22+"
allowed-tools: "python"
metadata:
  dcc-mcp:
    dcc: liquigen
    layer: domain
    version: "0.3.0"  # x-release-please-version
    search-hint: "LiquiGen liquid VFX preset project inspect validate copy recipe nodes Unreal flipbook VAT Alembic OpenVDB export"
    tags: [pipeline, liquigen, unreal, vfx]
    tools: tools.yaml
---

# LiquiGen Project

Discover schemas with `list_node_schemas`, inspect a source with
`inspect_project_graph`, then write a new destination using
`apply_graph_transaction`. Use observed pin names. Transactions include graph,
parameter, keyframe, group, note and camera edits, and validate the readback.

For live operations, discover `list_host_commands` and use the fixed command
list through `invoke_host_command` or `run_host_sequence`. Keep the exact
PID/HWND binding. `run_export_workflow` opens a staged project and checks fresh,
stable output in every enabled export directory. Use empty, non-overlapping
directories within the allowed roots. The result includes each validated bundle
in `exports`; `bundle` and `fresh_files` refer to the requested `output_directory`.

`prepare_unreal_water_project` stages an installed official preset with
`export_profile: ue_vat` or `alembic`. Preserve the paired image exporter and
its output path; the supported host export interface can require it. The
source preset is a local input and is not included in an exported adapter.
`plan_liquid_chain_burst` supplies an optional graph-authoring example.

## Live host (running LiquiGen)

Start with `get_live_state` (playback, layout, timeline frame, project path,
export nodes) and `probe_host` if anything fails after a LiquiGen update.
`list_live_nodes` gives each node's `path`; pass it as `node` to
`get_live_node_parameters` / `set_live_node_parameter` (subgraph children use
paths such as `14/1`). Parameters are addressed by name, strings use
LiquiGen's own allocator, vectors take `x,y,z`, and enums take member names.
Keyframed parameters report `automated: true` and refuse static writes; edit
them with `edit_live_graph` (`set_keyframes` / `clear_keyframes`). Root-graph
parameter writes join LiquiGen's undo history; subgraph writes do not.

`edit_live_graph` applies a validated transaction to a snapshot of the live
project and reloads it (LiquiGen then has the edited file open). Use it for
targeted node edits; `select_live_nodes` + graph commands such as
`duplicate_selected` act on two or more selected nodes only, because LiquiGen
ignores single-node selections for those commands. `export_and_wait` sets an
export directory, exports and waits for LiquiGen's own completion log;
`seek_timeline` moves to an exact frame. The Export tab freezes playback and
the timeline, so switch to the viewport tab first. `save_project_as`,
`get_dialog`, `dismiss_dialog` and `close_native_dialog` replace file dialogs
and message boxes. Parameter, selection and state tools work while LiquiGen is
minimized; frame-bound commands restore it behind other windows.

`new_project` starts a writable project from an installed template or preset
(`discover_presets` lists them). `import_file` brings an OBJ/FBX/Alembic file
in as an Import node through LiquiGen's own import command. `render_preview`
renders one frame to a PNG and returns its path; read the image to judge the
result. Run `dcc-mcp-liquigen-watch --executable <LiquiGen.exe> --offscreen`
so LiquiGen is launched, kept running off-screen, relaunched after a crash
with the last project reopened, and fatal error boxes are dismissed;
`show_liquigen_window` brings the window back for a person.

Use typed operations first and project-owned DCC-CUA for UI-only operations.
Never write projects in place or treat command acknowledgement as proof of a
completed export. Unsupported host interfaces return a compatibility error.
