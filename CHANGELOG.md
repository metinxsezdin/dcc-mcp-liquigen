# Changelog

## Unreleased

### Features

* support LiquiGen 1.2.0 in the native command bridge (signatures resolved from the 1.2.0 binary, ABI v4)
* live node parameters: list nodes and subgraphs, read and write parameters by name through Odin RTTI, with vector, enum and keyframe-automation awareness
* `export_and_wait`, `seek_timeline`, `get_live_state`, `select_live_nodes`, `edit_live_graph`, `save_project_as`, dialog handling and `probe_host` tools
* 31 more whitelisted host commands (graph editing, undo/redo, viewport, layout, timeline stepping, subgraph conversion)
* `dcc-mcp-liquigen-watch` keeps the adapter bound across LiquiGen restarts; with `--executable` it launches LiquiGen, relaunches it after a crash and reopens the last project, and `--offscreen` keeps the window rendering off-screen
* `new_project`, `import_file`, `render_preview` and `show_liquigen_window` tools
* the command client loads a content-addressed copy of the hook DLL so rebuilds never collide with a pinned module
* detect the LiquiGen version from the release notes embedded in `LiquiGen.exe`

### Bug Fixes

* insert commands immediately before their consumer; LiquiGen 1.2.0 clears the triggered-command set each frame, which made every acknowledgement a false positive
* confirm `play_timeline` across frames and route timeline commands to the main menu
* refuse frame-bound work while the window is minimized and restore it unseen instead
* treat 1.1.0 and 1.2.0 project files as a known application version

## [0.3.0](https://github.com/dcc-mcp/dcc-mcp-liquigen/compare/v0.2.0...v0.3.0) (2026-10-09)


### Features

* add Alembic export and Geometry Cache handoff ([f44ce5f](https://github.com/dcc-mcp/dcc-mcp-liquigen/commit/f44ce5fa11d5435ff90fefcae4e6379f2d91ad5a))
* add bounded host command sequences ([28c1e60](https://github.com/dcc-mcp/dcc-mcp-liquigen/commit/28c1e6044a8836450283b2523a3980e05e7a9077))


### Bug Fixes

* deduplicate Geometry Cache import paths ([7ca5963](https://github.com/dcc-mcp/dcc-mcp-liquigen/commit/7ca59639da15e13be7621c1ad13ebb8cdef5b69a))
* simplify standalone configuration and examples ([53e4bb7](https://github.com/dcc-mcp/dcc-mcp-liquigen/commit/53e4bb751d580f145c53a16c35e0e5d00b350e76))
* validate every export output before completion ([#9](https://github.com/dcc-mcp/dcc-mcp-liquigen/issues/9)) ([32ed2eb](https://github.com/dcc-mcp/dcc-mcp-liquigen/commit/32ed2eb8d9b84c01cc814668a499a16bd6aa71bf))


### Documentation

* add the generated DCC-MCP host matrix pointer ([79cdd21](https://github.com/dcc-mcp/dcc-mcp-liquigen/commit/79cdd21b61c7dcf2a4ba7cc0e583bcbc46f1806f))
* **readme:** add the generated DCC-MCP host matrix pointer ([9203b64](https://github.com/dcc-mcp/dcc-mcp-liquigen/commit/9203b64eed8a044b46ddb8e675f7d2f5f7afa90f))
* regenerate host matrix pointer block from the current catalog ([cf98eb3](https://github.com/dcc-mcp/dcc-mcp-liquigen/commit/cf98eb34717878058a1ae5846cb36931823aacb8))

## [0.2.0](https://github.com/dcc-mcp/dcc-mcp-liquigen/compare/v0.1.0...v0.2.0) (2026-09-01)


### Features

* support managed LiquiGen setup launch ([6eea819](https://github.com/dcc-mcp/dcc-mcp-liquigen/commit/6eea819a1900ba3ed924ac7c796f7bee0dc16ca7))
* support managed LiquiGen setup launch ([f9b416e](https://github.com/dcc-mcp/dcc-mcp-liquigen/commit/f9b416eb5f0e397becca7112ef1cb59d8a5cb8b7))

## 0.1.0 (2026-09-01)


### Features

* add LiquiGen adapter ([f404bca](https://github.com/dcc-mcp/dcc-mcp-liquigen/commit/f404bcaf73e36c268809da70abfdfe3feba780b3))
* add UE-native water showcase pipeline ([73172af](https://github.com/dcc-mcp/dcc-mcp-liquigen/commit/73172afd754a54a8e58d589885b383d5410e34cd))

## Changelog

All notable changes to this project will be documented in this file.

This project uses [Release Please](https://github.com/googleapis/release-please)
to maintain the changelog from Conventional Commit history.
