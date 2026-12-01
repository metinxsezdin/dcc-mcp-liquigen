#include "command_set.h"
#include "bridge_contract.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string_view>

using liquigen::command_bridge::CommandSet;
using liquigen::command_bridge::ContainsCommand;
using liquigen::command_bridge::EraseCommand;
using liquigen::command_bridge::InsertCommand;
using liquigen::command_bridge::InsertResult;
using liquigen::command_bridge::OdinString;
using liquigen::command_bridge::CommandId;
using liquigen::command_bridge::CommandName;
using liquigen::command_bridge::HostCommandName;
using liquigen::command_bridge::UsesGraphDispatch;
using liquigen::command_bridge::UsesMenuDispatch;
using liquigen::command_bridge::RequiresConsumerAcknowledgement;
using liquigen::command_bridge::ShouldCompleteGraphDispatch;

namespace {

struct alignas(64) Storage {
    std::array<OdinString, 8> keys{};
    std::array<std::uint64_t, 8> values{};
    std::array<std::uint64_t, 8> controls{};
};

bool Check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
    }
    return condition;
}

// Every command has a unique id and semantic name, and each one that names
// a host command is routed to exactly one consumer.
bool CommandTableIsConsistent() {
    using namespace liquigen::command_bridge;
    for (std::size_t a = 0; a < kCommands.size(); ++a) {
        for (std::size_t b = a + 1; b < kCommands.size(); ++b) {
            if (kCommands[a].id == kCommands[b].id ||
                kCommands[a].semantic_name == kCommands[b].semantic_name) {
                std::cerr << "duplicate command: " << kCommands[a].semantic_name << '\n';
                return false;
            }
        }
        const auto id = kCommands[a].id;
        const int routes = (UsesGraphDispatch(id) ? 1 : 0) + (UsesMenuDispatch(id) ? 1 : 0) +
                           (UsesFrameDispatch(id) ? 1 : 0);
        if (routes > 1) {
            std::cerr << "command routed twice: " << kCommands[a].semantic_name << '\n';
            return false;
        }
    }
    return true;
}

bool RoutingMatchesLiquiGen12() {
    using namespace liquigen::command_bridge;
    return Check(IsGraphEditCommand(CommandId::kDuplicateSelected) &&
                     UsesGraphDispatch(CommandId::kDuplicateSelected),
                 "graph edit commands use the focused graph path") &&
           Check(!IsGraphEditCommand(CommandId::kToggleSelectedNodes) &&
                     UsesGraphDispatch(CommandId::kToggleSelectedNodes),
                 "toggle_selected_nodes uses the regular graph path") &&
           Check(UsesGraphDispatch(CommandId::kConvertToSubgraph) &&
                     IsGraphEditCommand(CommandId::kConvertToSubgraph),
                 "convert_to_subgraph is a graph edit command") &&
           Check(UsesMenuDispatch(CommandId::kSeekFrame) && UsesMenuDispatch(CommandId::kStepOnce),
                 "timeline stepping is consumed by the main menu") &&
           Check(UsesFrameDispatch(CommandId::kUndo) && UsesFrameDispatch(CommandId::kRedo),
                 "undo/redo are consumed by the frame callback") &&
           Check(IsParameterCommand(CommandId::kSelectNodes) &&
                     IsParameterCommand(CommandId::kProbe) &&
                     !IsParameterCommand(CommandId::kExportAll),
                 "message-loop commands need no rendered frame") &&
           Check(HasJsonResponse(CommandId::kGetDialog) && !HasJsonResponse(CommandId::kUndo),
                 "only data commands return JSON");
}

}  // namespace

int main() {
    Storage storage{};
    const auto base = reinterpret_cast<std::uintptr_t>(&storage);
    CommandSet set{base | 3U, 0};
    constexpr std::string_view play = "play_timeline";
    constexpr std::string_view pause = "pause_timeline";

    if (!Check(
            InsertCommand(&set, play.data(), play.size()) == InsertResult::kInserted,
            "first command was not inserted") ||
        !Check(set.count == 1, "command count was not incremented") ||
        !Check(ContainsCommand(&set, play), "inserted command cannot be found") ||
        !Check(
            InsertCommand(&set, play.data(), play.size()) == InsertResult::kAlreadyPresent,
            "duplicate command was not detected") ||
        !Check(set.count == 1, "duplicate command changed the count") ||
        !Check(
            InsertCommand(&set, pause.data(), pause.size()) == InsertResult::kInserted,
            "second command was not inserted") ||
        !Check(ContainsCommand(&set, pause), "second command cannot be found") ||
        !Check(EraseCommand(&set, play), "inserted command was not erased") ||
        !Check(!ContainsCommand(&set, play), "erased command is still present") ||
        !Check(ContainsCommand(&set, pause), "erase damaged a neighboring command") ||
        !Check(set.count == 1, "erase did not decrement the command count") ||
        !Check(!ContainsCommand(&set, "export-all"), "unknown command was reported present") ||
        !Check(
            HostCommandName(CommandId::kSwitchTabToExport) == "switch-tab-to-export",
            "export-tab semantic command mapping changed") ||
        !Check(
            UsesGraphDispatch(CommandId::kExportAll),
            "export-all must run in the live project graph context") ||
        !Check(
            !RequiresConsumerAcknowledgement(CommandId::kExportAll),
            "export-all completion must be verified from fresh export files") ||
        !Check(
            !ShouldCompleteGraphDispatch(CommandId::kExportAll, true, 0),
            "an empty helper graph must not complete export-all dispatch") ||
        !Check(
            ShouldCompleteGraphDispatch(CommandId::kExportAll, true, 26),
            "a nonempty project graph may consume export-all") ||
        !Check(
            ShouldCompleteGraphDispatch(CommandId::kResetGraphZoom, true, 0),
            "ordinary graph commands may complete on an empty graph") ||
        !Check(
            UsesMenuDispatch(CommandId::kPlayTimeline) &&
                !UsesGraphDispatch(CommandId::kPlayTimeline),
            "timeline playback is consumed by the 1.2.0 main menu") ||
        !Check(
            HostCommandName(CommandId::kResetSimulation) == "hard-reset" &&
                UsesMenuDispatch(CommandId::kResetSimulation),
            "simulation-reset semantic command mapping changed") ||
        !Check(
            HostCommandName(CommandId::kResetTimeline) == "reset" &&
                UsesMenuDispatch(CommandId::kResetTimeline),
            "timeline-reset semantic command mapping changed") ||
        !Check(
            !UsesMenuDispatch(CommandId::kExportAll),
            "export-all must not be routed through the main menu") ||
        !Check(
            HostCommandName(CommandId::kToggleFullscreenGraph) == "toggle-fullscreen-graph",
            "graph-view semantic command mapping changed") ||
        !Check(
            HostCommandName(CommandId::kToggleProjectPalette) == "open-project-palette",
            "project-palette semantic command mapping changed") ||
        !Check(
            CommandName(CommandId::kShowProjectPalette) == "show_project_palette" &&
                HostCommandName(CommandId::kShowProjectPalette).empty(),
            "show-project-palette state command mapping changed") ||
        !Check(
            CommandName(CommandId::kReturnToProject) == "return_to_project" &&
                HostCommandName(CommandId::kReturnToProject).empty(),
            "return-to-project state command mapping changed") ||
        !Check(CommandTableIsConsistent(), "command table is inconsistent") ||
        !RoutingMatchesLiquiGen12()) {
        return 1;
    }
    return 0;
}
