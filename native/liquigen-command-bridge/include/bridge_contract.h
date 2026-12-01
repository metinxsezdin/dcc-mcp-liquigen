#pragma once

#include <Windows.h>

#include <array>
#include <cstdint>
#include <string_view>

namespace liquigen::command_bridge {

inline constexpr std::uint32_t kBridgeMagic = 0x4C47434D;  // LGCM
inline constexpr std::uint32_t kBridgeAbiVersion = 4;
inline constexpr wchar_t kMessageName[] = L"DCC_MCP_LIQUIGEN_COMMAND_BRIDGE_V4";
inline constexpr wchar_t kWakeMessageName[] = L"DCC_MCP_LIQUIGEN_COMMAND_BRIDGE_WAKE_V4";
inline constexpr wchar_t kCancelMessageName[] = L"DCC_MCP_LIQUIGEN_COMMAND_BRIDGE_CANCEL_V4";
inline constexpr wchar_t kMappingPrefix[] = L"Local\\DccMcpLiquiGenCommandBridgeV4";
// Request payload limit (project paths, parameter values).
inline constexpr std::size_t kMaximumPayloadBytes = 4096;
// Shared buffer: requests in, JSON responses (node/parameter listings) out.
inline constexpr std::size_t kSharedPayloadBytes = 64 * 1024;
// Separates node selector, field path and value in parameter requests.
inline constexpr char kFieldSeparator = '\x1F';

enum class CommandId : std::uint32_t {
    kInvalid = 0,
    kProjectOpen = 1,
    kProjectSave = 2,
    kPlayTimeline = 3,
    kPauseTimeline = 4,
    kExportAll = 5,
    kExportSelected = 6,
    kOpenCommandPalette = 7,
    kSwitchTabToExport = 8,
    kSwitchTabToViewport = 9,
    kToggleFullscreenGraph = 10,
    kCenterGraph = 11,
    kResetGraphZoom = 13,
    kCenterGraphOnSelection = 14,
    kProjectOpenPath = 15,
    kToggleProjectPalette = 16,
    kShowProjectPalette = 17,
    kReturnToProject = 18,
    kResetSimulation = 19,
    kResetTimeline = 20,
    kSetNodeParameter = 21,
    kListNodes = 22,
    kGetNodeParameters = 23,
    kSaveProjectAs = 24,
    kGetDialog = 25,
    kDismissDialog = 26,
    kCloseNativeDialog = 27,  // client-only: cancels Windows dialogs owned by LiquiGen
    // Node-graph panel (act on the graph selection).
    kSelectAll = 28,
    kDeleteSelected = 29,
    kDuplicateSelected = 30,
    kAutoArrange = 31,
    kAlignTop = 32,
    kAlignLeft = 33,
    kAlignRight = 34,
    kAlignBottom = 35,
    kEnterSubgraph = 36,
    kGoToParentGraph = 37,
    kCopySelected = 38,
    kPasteNodes = 39,
    kCutSelected = 40,
    kToggleSelectedNodes = 41,
    // Main menu.
    kStepOnce = 42,
    kResetCamera = 43,
    kRandomizeParameters = 44,
    kTogglePathTracer = 45,
    kToggleViewportStats = 46,
    kToggleViewportBoundingBox = 47,
    kToggleViewportShapes = 48,
    kToggleViewportSimulation = 49,
    kToggleFullscreenViewport = 50,
    kToggleFullscreenTimeline = 51,
    kZoomIn = 52,
    kZoomOut = 53,
    kResetZoom = 54,
    kSwitchTabToRender = 55,
    // Frame callback (undo history).
    kUndo = 56,
    kRedo = 57,
    // Read-only snapshot, message loop.
    kGetLiveState = 58,
    kProbe = 59,  // read-only profile self-test
    kSeekFrame = 60,  // drive reset/step-once until the timeline reaches a frame
    kSelectNodes = 61,  // replace the graph selection with the given node indices
    kConvertToSubgraph = 62,
    kImportFile = 63,  // opens LiquiGen's import file dialog (filled by the caller)
};

enum class BridgeStatus : LONG {
    kEmpty = 0,
    kPending = 1,
    kInjected = 2,
    kAlreadyPending = 3,
    kConsumed = 4,
    kProfileMismatch = -1,
    kInvalidTarget = -2,
    kMapUnavailable = -3,
    kMapFull = -4,
    kUnknownCommand = -5,
    kInternalError = -6,
    kNotConsumed = -7,
    kWindowMinimized = -8,
    kInvalidParameter = -9,
};

struct SharedState {
    std::uint32_t magic;
    std::uint32_t abi_version;
    volatile LONG status;
    DWORD win32_error;
    std::uint32_t command_id;
    std::uint32_t reserved;
    std::uint32_t graph_item_count;
    std::uint32_t active_graph_item_count;
    std::uint32_t payload_size;
    std::array<char, kSharedPayloadBytes> payload;
};

struct CommandDefinition {
    CommandId id;
    std::string_view semantic_name;
    std::string_view host_name;
};

inline constexpr std::array<CommandDefinition, 62> kCommands{{
    {CommandId::kImportFile, "import_file", "import-file"},
    {CommandId::kConvertToSubgraph, "convert_to_subgraph", "convert-to-subgraph"},
    {CommandId::kProbe, "probe", ""},
    {CommandId::kSelectNodes, "select_nodes", ""},
    {CommandId::kSeekFrame, "seek_frame", ""},
    {CommandId::kSelectAll, "select_all", "select-all"},
    {CommandId::kDeleteSelected, "delete_selected", "delete"},
    {CommandId::kDuplicateSelected, "duplicate_selected", "duplicate"},
    {CommandId::kAutoArrange, "auto_arrange", "auto-arrange"},
    {CommandId::kAlignTop, "align_top", "align-top"},
    {CommandId::kAlignLeft, "align_left", "align-left"},
    {CommandId::kAlignRight, "align_right", "align-right"},
    {CommandId::kAlignBottom, "align_bottom", "align-bottom"},
    {CommandId::kEnterSubgraph, "enter_subgraph", "enter-subgraph"},
    {CommandId::kGoToParentGraph, "go_to_parent_graph", "go-to-parent-graph"},
    {CommandId::kCopySelected, "copy_selected", "copy"},
    {CommandId::kPasteNodes, "paste_nodes", "paste"},
    {CommandId::kCutSelected, "cut_selected", "cut"},
    {CommandId::kToggleSelectedNodes, "toggle_selected_nodes", "toggle-selected-nodes"},
    {CommandId::kStepOnce, "step_once", "step-once"},
    {CommandId::kResetCamera, "reset_camera", "reset-camera"},
    {CommandId::kRandomizeParameters, "randomize_parameters", "randomize-parameters"},
    {CommandId::kTogglePathTracer, "toggle_path_tracer", "toggle-path-tracer"},
    {CommandId::kToggleViewportStats, "toggle_viewport_stats", "toggle-viewport-stats"},
    {CommandId::kToggleViewportBoundingBox, "toggle_viewport_bounding_box", "toggle-viewport-bounding-box"},
    {CommandId::kToggleViewportShapes, "toggle_viewport_shapes", "toggle-viewport-shapes"},
    {CommandId::kToggleViewportSimulation, "toggle_viewport_simulation", "toggle-viewport-simulation"},
    {CommandId::kToggleFullscreenViewport, "toggle_fullscreen_viewport", "toggle-fullscreen-viewport"},
    {CommandId::kToggleFullscreenTimeline, "toggle_fullscreen_timeline", "toggle-fullscreen-timeline"},
    {CommandId::kZoomIn, "zoom_in", "zoom-in"},
    {CommandId::kZoomOut, "zoom_out", "zoom-out"},
    {CommandId::kResetZoom, "reset_zoom", "reset-zoom"},
    {CommandId::kSwitchTabToRender, "switch_tab_to_render", "switch-tab-to-render"},
    {CommandId::kUndo, "undo", "undo"},
    {CommandId::kRedo, "redo", "redo"},
    {CommandId::kGetLiveState, "get_live_state", ""},
    {CommandId::kCloseNativeDialog, "close_native_dialog", ""},
    {CommandId::kSaveProjectAs, "save_project_as", ""},
    {CommandId::kGetDialog, "get_dialog", ""},
    {CommandId::kDismissDialog, "dismiss_dialog", ""},
    {CommandId::kSetNodeParameter, "set_node_parameter", ""},
    {CommandId::kListNodes, "list_nodes", ""},
    {CommandId::kGetNodeParameters, "get_node_parameters", ""},
    {CommandId::kProjectOpen, "project_open", "project-open"},
    {CommandId::kProjectSave, "project_save", "project-save"},
    {CommandId::kPlayTimeline, "play_timeline", "force-play"},
    {CommandId::kPauseTimeline, "pause_timeline", "pause"},
    {CommandId::kExportAll, "export_all", "export-all"},
    {CommandId::kExportSelected, "export_selected", "export-selected"},
    {CommandId::kOpenCommandPalette, "open_command_palette", "open-command-palette"},
    {CommandId::kSwitchTabToExport, "switch_tab_to_export", "switch-tab-to-export"},
    {CommandId::kSwitchTabToViewport, "switch_tab_to_viewport", "switch-tab-to-viewport"},
    {CommandId::kToggleFullscreenGraph, "toggle_fullscreen_graph", "toggle-fullscreen-graph"},
    {CommandId::kCenterGraph, "center_graph", "center-graph"},
    {CommandId::kResetGraphZoom, "reset_graph_zoom", "reset-graph-zoom"},
    {CommandId::kCenterGraphOnSelection, "center_graph_on_selection", "center-graph-on-selection"},
    {CommandId::kProjectOpenPath, "open_project_path", ""},
    {CommandId::kToggleProjectPalette, "toggle_project_palette", "open-project-palette"},
    {CommandId::kShowProjectPalette, "show_project_palette", ""},
    {CommandId::kReturnToProject, "return_to_project", ""},
    {CommandId::kResetSimulation, "reset_simulation", "hard-reset"},
    {CommandId::kResetTimeline, "reset_timeline", "reset"},
}};

inline constexpr std::string_view CommandName(CommandId id) noexcept {
    for (const auto& command : kCommands) {
        if (command.id == id) {
            return command.semantic_name;
        }
    }
    return {};
}

inline constexpr std::string_view HostCommandName(CommandId id) noexcept {
    for (const auto& command : kCommands) {
        if (command.id == id) {
            return command.host_name;
        }
    }
    return {};
}

// LiquiGen 1.2.0 clears the triggered-command set at frame start, so every
// command is inserted from inside a detour immediately before the host
// function that consumes it.
//
// Consumed by the node-graph panel.
inline constexpr bool UsesGraphDispatch(CommandId id) noexcept {
    switch (id) {
        case CommandId::kExportAll:
        case CommandId::kExportSelected:
        case CommandId::kCenterGraph:
        case CommandId::kResetGraphZoom:
        case CommandId::kCenterGraphOnSelection:
            return true;
        default:
            // Graph-edit commands (select/delete/duplicate/arrange/...).
            return (static_cast<std::uint32_t>(id) >= static_cast<std::uint32_t>(CommandId::kSelectAll) &&
                    static_cast<std::uint32_t>(id) <= static_cast<std::uint32_t>(CommandId::kToggleSelectedNodes)) ||
                   id == CommandId::kConvertToSubgraph;
    }
}

// Consumed by the per-frame app callback itself (project file commands).
inline constexpr bool UsesFrameDispatch(CommandId id) noexcept {
    return id == CommandId::kProjectOpen || id == CommandId::kProjectSave ||
           id == CommandId::kUndo || id == CommandId::kRedo || id == CommandId::kImportFile;
}

inline constexpr bool InRange(CommandId id, CommandId first, CommandId last) noexcept {
    return static_cast<std::uint32_t>(id) >= static_cast<std::uint32_t>(first) &&
           static_cast<std::uint32_t>(id) <= static_cast<std::uint32_t>(last);
}

// Consumed in the graph's "focused" block (needs the edit-path guard patch).
// toggle_selected_nodes is reachable from the regular command path.
inline constexpr bool IsGraphEditCommand(CommandId id) noexcept {
    return InRange(id, CommandId::kSelectAll, CommandId::kCutSelected) ||
           id == CommandId::kConvertToSubgraph;
}

inline constexpr bool IsExtraMenuCommand(CommandId id) noexcept {
    return InRange(id, CommandId::kStepOnce, CommandId::kSwitchTabToRender);
}

// Consumed by the per-frame main menu/title-bar function (timeline transport,
// palettes, layout and tab switching).
inline constexpr bool UsesMenuDispatch(CommandId id) noexcept {
    switch (id) {
        case CommandId::kPlayTimeline:
        case CommandId::kPauseTimeline:
        case CommandId::kResetSimulation:
        case CommandId::kResetTimeline:
        case CommandId::kOpenCommandPalette:
        case CommandId::kToggleProjectPalette:
        case CommandId::kToggleFullscreenGraph:
        case CommandId::kSwitchTabToExport:
        case CommandId::kSwitchTabToViewport:
        case CommandId::kSeekFrame:
            return true;
        default:
            return IsExtraMenuCommand(id);
    }
}

// Parameter commands run between frames on the UI thread and need neither a
// visible window nor a rendered frame.
inline constexpr bool IsParameterCommand(CommandId id) noexcept {
    return id == CommandId::kSetNodeParameter || id == CommandId::kListNodes ||
           id == CommandId::kGetNodeParameters || id == CommandId::kGetLiveState ||
           id == CommandId::kProbe || id == CommandId::kSelectNodes;
}

inline constexpr bool IsDialogCommand(CommandId id) noexcept {
    return id == CommandId::kGetDialog || id == CommandId::kDismissDialog;
}

// Commands whose shared payload carries a JSON document back to the client.
inline constexpr bool HasJsonResponse(CommandId id) noexcept {
    return IsParameterCommand(id) || IsDialogCommand(id);
}

inline constexpr bool RequiresConsumerAcknowledgement(CommandId id) noexcept {
    switch (id) {
        case CommandId::kPlayTimeline:
        case CommandId::kPauseTimeline:
        case CommandId::kResetSimulation:
        case CommandId::kResetTimeline:
        case CommandId::kCenterGraph:
        case CommandId::kResetGraphZoom:
        case CommandId::kCenterGraphOnSelection:
        case CommandId::kProjectOpenPath:
        case CommandId::kShowProjectPalette:
        case CommandId::kReturnToProject:
        case CommandId::kSetNodeParameter:
        case CommandId::kListNodes:
        case CommandId::kGetNodeParameters:
        case CommandId::kSaveProjectAs:
        case CommandId::kGetDialog:
        case CommandId::kDismissDialog:
        case CommandId::kUndo:
        case CommandId::kRedo:
        case CommandId::kGetLiveState:
        case CommandId::kSeekFrame:
        case CommandId::kSelectNodes:
        case CommandId::kProbe:
        case CommandId::kImportFile:
            return true;
        default:
            return IsGraphEditCommand(id) || IsExtraMenuCommand(id);
    }
}

inline constexpr bool ShouldCompleteGraphDispatch(
    CommandId id,
    bool command_was_consumed,
    std::uint32_t graph_item_count) noexcept {
    if (!command_was_consumed) {
        return false;
    }
    if (id == CommandId::kExportAll || id == CommandId::kExportSelected) {
        return graph_item_count > 0;
    }
    return true;
}

inline void MakeObjectName(
    wchar_t* destination,
    std::size_t destination_count,
    DWORD pid,
    std::uint64_t nonce,
    const wchar_t* suffix) {
    _snwprintf_s(
        destination,
        destination_count,
        _TRUNCATE,
        L"%s_%lu_%016llx_%s",
        kMappingPrefix,
        static_cast<unsigned long>(pid),
        static_cast<unsigned long long>(nonce),
        suffix);
}

}  // namespace liquigen::command_bridge
