#include "bridge_contract.h"
#include "command_set.h"

#include <Windows.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <string_view>

namespace liquigen::command_bridge {
namespace {

constexpr std::ptrdiff_t kUiContextOffset = 0x18;
constexpr std::ptrdiff_t kTriggeredCommandsOffset = 0x188;
constexpr std::ptrdiff_t kGraphItemsOffset = 0x08;
constexpr std::ptrdiff_t kGraphItemCountOffset = 0x10;
constexpr std::ptrdiff_t kGraphItemStateOffset = 0x20;
// LiquiGen 1.2.0 profile. Graph items keep their 1.0.5 layout except the
// export-enabled flag, which moved from 0xDA to 0xDB.
constexpr std::ptrdiff_t kGraphItemActiveOffset = 0xDB;
constexpr std::size_t kMaximumImageBytes = 512ULL * 1024ULL * 1024ULL;
// The graph consumer now opens with eight pushes followed by a __chkstk call
// (RIP-relative), so only the position-independent pushes are relocated.
constexpr std::size_t kGraphFunctionPatchBytes = 12;
// push rbp/r14/rsi/rdi/rbx (6 bytes) + sub rsp, 0x390 (7 bytes).
constexpr std::size_t kProjectFramePatchBytes = 13;
constexpr std::size_t kGraphCommandGuardSearchBytes = 0x10000;
constexpr std::size_t kGraphCommandGuardBranchOffset = 5;
constexpr std::size_t kGraphCommandGuardFocusJumpOffset = 15;  // 0F 84 rel32
constexpr ULONGLONG kGraphDispatchDeadlineMs = 3500;

// mov rax, [rip+app_state]; mov rcx, [rax+0x18]; mov [rsp+0x48], rsi
// Every match must resolve to the same global app-state slot.
constexpr unsigned char kAppStatePattern[] = {
    0x48, 0x8B, 0x05, 0x00, 0x00, 0x00, 0x00,
    0x48, 0x8B, 0x48, 0x18,
    0x48, 0x89, 0x74, 0x24, 0x48,
};
constexpr char kAppStateMask[] = "xxx????xxxxxxxxx";

// push r15..rbx; mov eax, 0x11E8; call __chkstk; sub rsp, rax
constexpr unsigned char kGraphConsumerPattern[] = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57,
    0x55, 0x53, 0xB8, 0xE8, 0x11, 0x00, 0x00, 0xE8, 0x00, 0x00,
    0x00, 0x00, 0x48, 0x29, 0xC4,
};
constexpr char kGraphConsumerMask[] = "xxxxxxxxxxxxxxxxxx????xxx";

// test bl, bl; mov rcx, r14; je +0x0E; cmp byte [r13+focus], 0; je <skip commands>
// The je at +5 is forced into a jmp so graph commands are consumed even when the
// graph panel is not focused.
constexpr unsigned char kGraphCommandGuardPattern[] = {
    0x84, 0xDB, 0x4C, 0x89, 0xF1, 0x74, 0x0E, 0x41, 0x80, 0xBD,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x84,
};
constexpr char kGraphCommandGuardMask[] = "xxxxxxxxxx????xxx";

constexpr unsigned char kGraphLayoutPattern[] = {
    0x31, 0xC0, 0x48, 0x83, 0x3D, 0x00, 0x00, 0x00, 0x00, 0x01,
    0x0F, 0x95, 0xC0, 0x48, 0x89, 0x05, 0x00, 0x00, 0x00, 0x00,
};
constexpr char kGraphLayoutMask[] = "xxxxx????xxxxxxx????";

// Per-frame app callback(app_state, unused, odin_context):
// push rbp/r14/rsi/rdi/rbx; sub rsp, 0x390; lea rbp, [rsp+0x80];
// movaps [rbp+..], xmm6; and rsp, -32; mov rsi, r8; mov rbx, rcx;
// mov rdi, [rcx+0x18]
constexpr unsigned char kProjectFramePattern[] = {
    0x55, 0x41, 0x56, 0x56, 0x57, 0x53, 0x48, 0x81, 0xEC, 0x90,
    0x03, 0x00, 0x00, 0x48, 0x8D, 0xAC, 0x24, 0x80, 0x00, 0x00,
    0x00, 0x0F, 0x29, 0xB5, 0x00, 0x00, 0x00, 0x00, 0x48, 0x83,
    0xE4, 0xE0, 0x4C, 0x89, 0xC6, 0x48, 0x89, 0xCB, 0x48, 0x8B,
    0x79, 0x18,
};
constexpr char kProjectFrameMask[] = "xxxxxxxxxxxxxxxxxxxxxxxx????xxxxxxxxxxxxxx";

constexpr unsigned char kProjectLoaderPattern[] = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53,
    0x48, 0x81, 0xEC, 0x70, 0x01, 0x00, 0x00, 0x0F, 0x29, 0xB4,
    0x24, 0x60, 0x01, 0x00, 0x00, 0x48, 0x89, 0xD6,
};
constexpr char kProjectLoaderMask[] = "xxxxxxxxxxxxxxxxxxxxxxxxxxxx";

// The title-bar Home button and "Return to Project" button both toggle the same
// host-owned byte. Resolve both RIP-relative operands and require them to point
// at one writable byte before changing the requested state.
constexpr unsigned char kProjectPaletteStatePattern[] = {
    0x84, 0xDB, 0x74, 0x0E, 0x80, 0x3D, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x0F, 0x94, 0x05, 0x00, 0x00, 0x00, 0x00,
};
constexpr char kProjectPaletteStateMask[] = "xxxxxx????xxxx????";

// 1.2.0: (ui_context, graph, r8, r9, bool by value, odin_context)
using GraphConsumerFunction =
    void (*)(void*, void*, void*, void*, std::uintptr_t, void*);

// Main menu/title-bar function (ui_context, odin_context). It consumes the
// timeline transport, palette, layout and tab commands every frame.
// push r15..rbx; sub rsp, 0x748; movapd [rsp+0x730], xmm9
constexpr unsigned char kMenuFunctionPattern[] = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57,
    0x55, 0x53, 0x48, 0x81, 0xEC, 0x48, 0x07, 0x00, 0x00, 0x66,
    0x44, 0x0F, 0x29, 0x8C, 0x24, 0x30, 0x07, 0x00, 0x00,
};
constexpr char kMenuFunctionMask[] = "xxxxxxxxxxxxxxxxxxxxxxxxxxxxx";
constexpr std::size_t kMenuFunctionPatchBytes = 12;  // the eight pushes
constexpr std::size_t kMaximumDispatchPatchBytes = 16;
using MenuFunction = void (*)(void*, void*, void*, void*);

// force-play handler: mov rax, [rip+transport]; mov byte [rax+0x38], 1
constexpr unsigned char kTransportStatePattern[] = {
    0x48, 0x8B, 0x05, 0x00, 0x00, 0x00, 0x00, 0xC6, 0x40, 0x38, 0x01,
};
constexpr char kTransportStateMask[] = "xxx????xxxx";
constexpr std::ptrdiff_t kTransportPlayingOffset = 0x38;

// The same detour serves the main menu (first argument is the UI context) and
// the per-frame app callback (first argument is the app state; UI at +0x18).
unsigned char* g_menu_function = nullptr;
MenuFunction g_menu_trampoline = nullptr;
unsigned char g_menu_original[kMaximumDispatchPatchBytes]{};
std::size_t g_menu_patch_bytes = 0;
bool g_menu_ui_from_app_state = false;
volatile LONG g_menu_command_id = 0;
std::uint64_t g_menu_nonce = 0;
const char* g_menu_command_data = nullptr;
std::size_t g_menu_command_size = 0;
ULONGLONG g_menu_deadline = 0;
LONG g_menu_attempts = 0;
HWND g_menu_window = nullptr;
volatile unsigned char* g_transport_playing = nullptr;
using ProjectFrameFunction = void (*)(void*, void*, void*);
using ProjectLoadFunction = bool (*)(const OdinString*, void*);
// project.odin save(path, relink_files, show_errors, context) -> bool; the
// Save-As dialog calls it with the chosen path and then clears read-only.
using ProjectSaveFunction = bool (*)(const OdinString*, bool, bool, void*);
constexpr unsigned char kProjectSaverPattern[] = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x55, 0x53,
    0x48, 0x81, 0xEC, 0x78, 0x01, 0x00, 0x00, 0x0F, 0x29, 0xB4, 0x24, 0x60,
    0x01, 0x00, 0x00, 0x89, 0xD0, 0x4C, 0x89, 0xCE, 0x44, 0x89, 0xC5, 0x0F,
    0x10, 0x01,
};
constexpr char kProjectSaverMask[] = "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx";
constexpr std::ptrdiff_t kProjectReadOnlyOffset = 0x81;

unsigned char* g_graph_function = nullptr;
GraphConsumerFunction g_graph_trampoline = nullptr;
unsigned char g_graph_original[kGraphFunctionPatchBytes]{};
unsigned char* g_graph_command_guard = nullptr;
unsigned char g_graph_guard_original[sizeof(kGraphCommandGuardPattern)]{};
volatile LONG g_graph_command_id = 0;
std::uint64_t g_graph_nonce = 0;
const char* g_graph_command_data = nullptr;
std::size_t g_graph_command_size = 0;
ULONGLONG g_graph_deadline = 0;
LONG g_graph_attempts = 0;
std::uint32_t g_graph_item_count = 0;
std::uint32_t g_active_graph_item_count = 0;
volatile LONG64* g_graph_layout = nullptr;
LONG64 g_graph_previous_layout = 0;
HWND g_graph_window = nullptr;
CommandSet* g_graph_command_set = nullptr;
bool g_graph_inserted = false;

unsigned char* g_project_frame_function = nullptr;
ProjectFrameFunction g_project_frame_trampoline = nullptr;
unsigned char g_project_frame_original[kProjectFramePatchBytes]{};
ProjectLoadFunction g_project_loader = nullptr;
ProjectSaveFunction g_project_saver = nullptr;
volatile unsigned char* g_project_read_only = nullptr;
volatile LONG g_project_command_id = 0;
std::uint64_t g_project_nonce = 0;
char g_project_path[kMaximumPayloadBytes]{};
std::size_t g_project_path_size = 0;
ULONGLONG g_project_deadline = 0;
HWND g_project_window = nullptr;

struct ModuleView {
    unsigned char* base;
    std::size_t image_size;
    unsigned char* text;
    std::size_t text_size;
    unsigned char* read_only_data;
    std::size_t read_only_data_size;
    unsigned char* type_info;  // Odin runtime type table (.odinti)
    std::size_t type_info_size;
};

bool IsMapped(const void* pointer, std::size_t size, bool require_write) noexcept {
    if (pointer == nullptr || size == 0) {
        return false;
    }
    MEMORY_BASIC_INFORMATION information{};
    if (VirtualQuery(pointer, &information, sizeof(information)) != sizeof(information) ||
        information.State != MEM_COMMIT || (information.Protect & PAGE_GUARD) != 0 ||
        information.Protect == PAGE_NOACCESS) {
        return false;
    }
    const auto begin = reinterpret_cast<std::uintptr_t>(pointer);
    const auto region_begin = reinterpret_cast<std::uintptr_t>(information.BaseAddress);
    const auto region_end = region_begin + information.RegionSize;
    if (begin < region_begin || size > region_end - begin) {
        return false;
    }
    if (!require_write) {
        return true;
    }
    constexpr DWORD kWritable = PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE |
                                PAGE_EXECUTE_WRITECOPY;
    return (information.Protect & kWritable) != 0;
}

bool IsUsableCommandSet(CommandSet* command_set) noexcept {
    if (!IsMapped(command_set, sizeof(CommandSet), true) ||
        command_set->encoded_table == 0 || command_set->count < 0) {
        return false;
    }
    const auto exponent = command_set->encoded_table & 0x3F;
    if (exponent >= sizeof(std::size_t) * 8) {
        return false;
    }
    const auto capacity = std::size_t{1} << exponent;
    const auto table_base = command_set->encoded_table & ~std::uintptr_t{0x3F};
    return capacity != 0 && capacity <= 4096 &&
           static_cast<std::uint64_t>(command_set->count) <= capacity &&
           IsMapped(
               reinterpret_cast<void*>(table_base),
               capacity * (sizeof(OdinString) + sizeof(std::uint64_t) * 2),
               true);
}

void ObserveGraphItems(void* graph) noexcept {
    g_graph_item_count = 0;
    g_active_graph_item_count = 0;
    auto* graph_bytes = static_cast<unsigned char*>(graph);
    if (!IsMapped(
            graph_bytes,
            kGraphItemCountOffset + sizeof(std::int64_t),
            false)) {
        return;
    }
    const auto count = *reinterpret_cast<const std::int64_t*>(
        graph_bytes + kGraphItemCountOffset);
    if (count < 0 || count > 4096) {
        return;
    }
    g_graph_item_count = static_cast<std::uint32_t>(count);
    if (count == 0) {
        return;
    }
    auto** items = *reinterpret_cast<unsigned char***>(
        graph_bytes + kGraphItemsOffset);
    if (!IsMapped(items, static_cast<std::size_t>(count) * sizeof(void*), false)) {
        g_graph_item_count = 0;
        return;
    }
    for (std::int64_t index = 0; index < count; ++index) {
        auto* item = items[index];
        if (!IsMapped(item, kGraphItemStateOffset + sizeof(void*), false)) {
            continue;
        }
        auto* state = *reinterpret_cast<unsigned char**>(
            item + kGraphItemStateOffset);
        if (IsMapped(state, kGraphItemActiveOffset + 1, false) &&
            state[kGraphItemActiveOffset] != 0) {
            ++g_active_graph_item_count;
        }
    }
}

bool GetLiquiGenModule(ModuleView* result) noexcept {
    if (result == nullptr) {
        return false;
    }
    wchar_t image_path[32768]{};
    const auto length = GetModuleFileNameW(nullptr, image_path, ARRAYSIZE(image_path));
    if (length == 0 || length >= ARRAYSIZE(image_path)) {
        return false;
    }
    const wchar_t* name = image_path;
    for (const wchar_t* cursor = image_path; *cursor != L'\0'; ++cursor) {
        if (*cursor == L'\\' || *cursor == L'/') {
            name = cursor + 1;
        }
    }
    if (_wcsicmp(name, L"LiquiGen.exe") != 0) {
        return false;
    }
    auto* base = reinterpret_cast<unsigned char*>(GetModuleHandleW(nullptr));
    if (!IsMapped(base, sizeof(IMAGE_DOS_HEADER), false)) {
        return false;
    }
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0) {
        return false;
    }
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (!IsMapped(nt, sizeof(*nt), false) || nt->Signature != IMAGE_NT_SIGNATURE ||
        nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
        nt->OptionalHeader.SizeOfImage == 0 ||
        nt->OptionalHeader.SizeOfImage > kMaximumImageBytes) {
        return false;
    }
    result->base = base;
    result->image_size = nt->OptionalHeader.SizeOfImage;
    result->text = nullptr;
    result->text_size = 0;
    result->read_only_data = nullptr;
    result->read_only_data_size = 0;
    result->type_info = nullptr;
    result->type_info_size = 0;
    const auto* section = IMAGE_FIRST_SECTION(nt);
    for (unsigned index = 0; index < nt->FileHeader.NumberOfSections; ++index) {
        char name_buffer[9]{};
        std::memcpy(name_buffer, section[index].Name, 8);
        auto* section_base = base + section[index].VirtualAddress;
        const auto section_size = static_cast<std::size_t>(section[index].Misc.VirtualSize);
        if (std::strcmp(name_buffer, ".text") == 0) {
            result->text = section_base;
            result->text_size = section_size;
        } else if (std::strcmp(name_buffer, ".rdata") == 0) {
            result->read_only_data = section_base;
            result->read_only_data_size = section_size;
        } else if (std::strcmp(name_buffer, ".odinti") == 0) {
            result->type_info = section_base;
            result->type_info_size = section_size;
        }
    }
    return result->text != nullptr && result->text_size >= sizeof(kAppStatePattern) &&
           result->read_only_data != nullptr && result->read_only_data_size != 0;
}

unsigned char* FindPattern(
    unsigned char* begin,
    std::size_t size,
    const unsigned char* pattern,
    const char* mask,
    std::size_t pattern_size) noexcept {
    unsigned char* match = nullptr;
    std::size_t matches = 0;
    for (std::size_t offset = 0; offset + pattern_size <= size; ++offset) {
        bool equal = true;
        for (std::size_t index = 0; index < pattern_size; ++index) {
            if (mask[index] == 'x' && begin[offset + index] != pattern[index]) {
                equal = false;
                break;
            }
        }
        if (equal) {
            match = begin + offset;
            ++matches;
        }
    }
    return matches == 1 ? match : nullptr;
}

volatile LONG64* FindGraphLayoutSlot(const ModuleView& module) noexcept {
    volatile LONG64* slot = nullptr;
    for (std::size_t offset = 0;
         offset + sizeof(kGraphLayoutPattern) <= module.text_size;
         ++offset) {
        bool equal = true;
        for (std::size_t index = 0; index < sizeof(kGraphLayoutPattern); ++index) {
            if (kGraphLayoutMask[index] == 'x' &&
                module.text[offset + index] != kGraphLayoutPattern[index]) {
                equal = false;
                break;
            }
        }
        if (!equal) {
            continue;
        }
        auto* match = module.text + offset;
        std::int32_t displacement = 0;
        std::memcpy(&displacement, match + 5, sizeof(displacement));
        auto* candidate = reinterpret_cast<volatile LONG64*>(
            match + 10 + displacement);
        if (!IsMapped(const_cast<LONG64*>(candidate), sizeof(LONG64), true)) {
            return nullptr;
        }
        if (slot != nullptr && slot != candidate) {
            return nullptr;
        }
        slot = candidate;
    }
    return slot;
}

const char* FindCommandLiteral(const ModuleView& module, std::string_view command) noexcept {
    if (command.empty() || command.size() >= module.read_only_data_size) {
        return nullptr;
    }
    for (std::size_t offset = 0;
         offset + command.size() < module.read_only_data_size;
         ++offset) {
        if (std::memcmp(module.read_only_data + offset, command.data(), command.size()) != 0) {
            continue;
        }
        const auto trailing = module.read_only_data[offset + command.size()];
        const auto leading = offset == 0 ? static_cast<unsigned char>(0)
                                         : module.read_only_data[offset - 1];
        const auto is_name_character = [](unsigned char value) noexcept {
            return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') ||
                   (value >= '0' && value <= '9') || value == '_' || value == '-';
        };
        if (!is_name_character(leading) && !is_name_character(trailing)) {
            return reinterpret_cast<const char*>(module.read_only_data + offset);
        }
    }
    return nullptr;
}

// Resolves the global app-state pointer slot. The 1.2.0 anchor occurs at many
// call sites; every match must name the same slot or the profile is rejected.
void** FindAppStateSlot(const ModuleView& module) noexcept {
    void** slot = nullptr;
    for (std::size_t offset = 0;
         offset + sizeof(kAppStatePattern) <= module.text_size;
         ++offset) {
        bool equal = true;
        for (std::size_t index = 0; index < sizeof(kAppStatePattern); ++index) {
            if (kAppStateMask[index] == 'x' &&
                module.text[offset + index] != kAppStatePattern[index]) {
                equal = false;
                break;
            }
        }
        if (!equal) {
            continue;
        }
        auto* match = module.text + offset;
        std::int32_t displacement = 0;
        std::memcpy(&displacement, match + 3, sizeof(displacement));
        auto** candidate = reinterpret_cast<void**>(match + 7 + displacement);
        if (slot != nullptr && slot != candidate) {
            return nullptr;
        }
        slot = candidate;
    }
    return slot;
}

unsigned char* FindGraphCommandGuard(
    const ModuleView& module,
    unsigned char* graph_function) noexcept {
    const auto text_end = module.text + module.text_size;
    if (graph_function < module.text || graph_function >= text_end) {
        return nullptr;
    }
    const auto available = static_cast<std::size_t>(text_end - graph_function);
    const auto size = available < kGraphCommandGuardSearchBytes
                          ? available
                          : kGraphCommandGuardSearchBytes;
    return FindPattern(
        graph_function,
        size,
        kGraphCommandGuardPattern,
        kGraphCommandGuardMask,
        sizeof(kGraphCommandGuardPattern));
}

CommandSet* FindTriggeredCommandSet(const ModuleView& module) noexcept {
    auto** app_state_slot = FindAppStateSlot(module);
    if (app_state_slot == nullptr) {
        return nullptr;
    }
    if (!IsMapped(app_state_slot, sizeof(void*), false) || *app_state_slot == nullptr ||
        !IsMapped(*app_state_slot, kUiContextOffset + sizeof(void*), false)) {
        return nullptr;
    }
    auto* app_state = reinterpret_cast<unsigned char*>(*app_state_slot);
    auto* ui_context = *reinterpret_cast<unsigned char**>(app_state + kUiContextOffset);
    if (!IsMapped(ui_context, kTriggeredCommandsOffset + sizeof(CommandSet), true)) {
        return nullptr;
    }
    auto* command_set = reinterpret_cast<CommandSet*>(ui_context + kTriggeredCommandsOffset);
    return IsUsableCommandSet(command_set) ? command_set : nullptr;
}

bool IsProjectPaletteStateCommand(CommandId id) noexcept {
    return id == CommandId::kShowProjectPalette || id == CommandId::kReturnToProject;
}

BridgeStatus SetProjectPaletteState(
    const ModuleView& module,
    CommandId id,
    HWND window) noexcept {
    if (!IsProjectPaletteStateCommand(id)) {
        return BridgeStatus::kUnknownCommand;
    }
    auto* match = FindPattern(
        module.text,
        module.text_size,
        kProjectPaletteStatePattern,
        kProjectPaletteStateMask,
        sizeof(kProjectPaletteStatePattern));
    if (match == nullptr) {
        return BridgeStatus::kProfileMismatch;
    }
    std::int32_t compare_displacement = 0;
    std::int32_t store_displacement = 0;
    std::memcpy(&compare_displacement, match + 6, sizeof(compare_displacement));
    std::memcpy(&store_displacement, match + 14, sizeof(store_displacement));
    auto* compare_target = match + 11 + compare_displacement;
    auto* store_target = match + 18 + store_displacement;
    if (compare_target != store_target || !IsMapped(compare_target, 1, true)) {
        return BridgeStatus::kProfileMismatch;
    }
    const char desired = id == CommandId::kShowProjectPalette ? 1 : 0;
    InterlockedExchange8(reinterpret_cast<volatile char*>(compare_target), desired);
    if (*reinterpret_cast<volatile char*>(compare_target) != desired) {
        return BridgeStatus::kNotConsumed;
    }
    InvalidateRect(window, nullptr, FALSE);
    PostMessageW(window, WM_PAINT, 0, 0);
    return BridgeStatus::kConsumed;
}

BridgeStatus Inject(CommandId id) noexcept;
unsigned char** FindProjectSlot(const ModuleView& module) noexcept;
std::int64_t GraphSelectionCount(const ModuleView& module) noexcept;

bool IsSelectionEditCommand(CommandId id) noexcept {
    switch (id) {
        case CommandId::kDeleteSelected:
        case CommandId::kDuplicateSelected:
        case CommandId::kCopySelected:
        case CommandId::kCutSelected:
        case CommandId::kAutoArrange:
        case CommandId::kAlignTop:
        case CommandId::kAlignLeft:
        case CommandId::kAlignRight:
        case CommandId::kAlignBottom:
            return true;
        default:
            return false;
    }
}

void PublishBridgeStatus(
    CommandId id,
    std::uint64_t nonce,
    BridgeStatus status,
    std::uint32_t attempts,
    std::uint32_t graph_item_count = 0,
    std::uint32_t active_graph_item_count = 0,
    const char* response = nullptr,
    std::size_t response_size = 0) noexcept {
    if (id == CommandId::kInvalid || nonce == 0) {
        return;
    }
    wchar_t mapping_name[192]{};
    wchar_t event_name[192]{};
    MakeObjectName(mapping_name, ARRAYSIZE(mapping_name), GetCurrentProcessId(), nonce, L"state");
    MakeObjectName(event_name, ARRAYSIZE(event_name), GetCurrentProcessId(), nonce, L"event");
    const auto mapping = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, mapping_name);
    if (mapping != nullptr) {
        auto* state = static_cast<SharedState*>(
            MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SharedState)));
        if (state != nullptr) {
            if (state->magic == kBridgeMagic && state->abi_version == kBridgeAbiVersion &&
                state->command_id == static_cast<std::uint32_t>(id)) {
                state->reserved = attempts;
                state->graph_item_count = graph_item_count;
                state->active_graph_item_count = active_graph_item_count;
                if (response != nullptr && response_size > 0 &&
                    response_size < kSharedPayloadBytes) {
                    std::memcpy(state->payload.data(), response, response_size);
                    state->payload_size = static_cast<std::uint32_t>(response_size);
                }
                InterlockedExchange(&state->status, static_cast<LONG>(status));
            }
            UnmapViewOfFile(state);
        }
        CloseHandle(mapping);
    }
    const auto event = OpenEventW(EVENT_MODIFY_STATE, FALSE, event_name);
    if (event != nullptr) {
        SetEvent(event);
        CloseHandle(event);
    }
}

void RestoreGraphDetour() noexcept {
    if (g_graph_command_guard != nullptr) {
        DWORD previous = 0;
        if (VirtualProtect(
                g_graph_command_guard,
                sizeof(kGraphCommandGuardPattern),
                PAGE_EXECUTE_READWRITE,
                &previous)) {
            std::memcpy(g_graph_command_guard, g_graph_guard_original, sizeof(g_graph_guard_original));
            FlushInstructionCache(
                GetCurrentProcess(), g_graph_command_guard, sizeof(kGraphCommandGuardPattern));
            DWORD ignored = 0;
            VirtualProtect(g_graph_command_guard, sizeof(kGraphCommandGuardPattern), previous, &ignored);
        }
        g_graph_command_guard = nullptr;
    }
    if (g_graph_function == nullptr) {
        if (g_graph_layout != nullptr) {
            InterlockedExchange64(g_graph_layout, g_graph_previous_layout);
            g_graph_layout = nullptr;
        }
        g_graph_window = nullptr;
        if (g_graph_trampoline != nullptr) {
            VirtualFree(reinterpret_cast<void*>(g_graph_trampoline), 0, MEM_RELEASE);
            g_graph_trampoline = nullptr;
        }
        return;
    }
    DWORD previous = 0;
    if (VirtualProtect(
            g_graph_function,
            kGraphFunctionPatchBytes,
            PAGE_EXECUTE_READWRITE,
            &previous)) {
        std::memcpy(
            g_graph_function,
            g_graph_original,
            kGraphFunctionPatchBytes);
        FlushInstructionCache(
            GetCurrentProcess(), g_graph_function, kGraphFunctionPatchBytes);
        DWORD ignored = 0;
        VirtualProtect(g_graph_function, kGraphFunctionPatchBytes, previous, &ignored);
    }
    g_graph_function = nullptr;
    if (g_graph_trampoline != nullptr) {
        VirtualFree(reinterpret_cast<void*>(g_graph_trampoline), 0, MEM_RELEASE);
        g_graph_trampoline = nullptr;
    }
    if (g_graph_layout != nullptr) {
        InterlockedExchange64(g_graph_layout, g_graph_previous_layout);
        g_graph_layout = nullptr;
    }
    g_graph_window = nullptr;
}

void CompleteGraphDispatch(BridgeStatus status) noexcept {
    const auto id = static_cast<CommandId>(InterlockedExchange(&g_graph_command_id, 0));
    const auto nonce = g_graph_nonce;
    if (status != BridgeStatus::kConsumed && g_graph_inserted &&
        g_graph_command_set != nullptr) {
        EraseCommand(g_graph_command_set, HostCommandName(id));
    }
    RestoreGraphDetour();
    PublishBridgeStatus(
        id,
        nonce,
        status,
        static_cast<std::uint32_t>(g_graph_attempts),
        g_graph_item_count,
        g_active_graph_item_count);
    g_graph_nonce = 0;
    g_graph_command_data = nullptr;
    g_graph_command_size = 0;
    g_graph_deadline = 0;
    g_graph_attempts = 0;
    g_graph_item_count = 0;
    g_active_graph_item_count = 0;
    g_graph_command_set = nullptr;
    g_graph_inserted = false;
}

void EnsureGraphDispatchCanRun(std::uint64_t nonce) noexcept {
    if (nonce == 0 || nonce != g_graph_nonce) {
        return;
    }
    if (g_graph_window != nullptr) {
        InvalidateRect(g_graph_window, nullptr, FALSE);
        PostMessageW(g_graph_window, WM_PAINT, 0, 0);
    }
}

void CancelGraphDispatch(std::uint64_t nonce) noexcept {
    if (nonce != 0 && nonce == g_graph_nonce && g_graph_command_id != 0) {
        CompleteGraphDispatch(BridgeStatus::kNotConsumed);
    }
}

void RestoreProjectFrameDetour() noexcept {
    if (g_project_frame_function != nullptr) {
        DWORD previous = 0;
        if (VirtualProtect(
                g_project_frame_function,
                kProjectFramePatchBytes,
                PAGE_EXECUTE_READWRITE,
                &previous)) {
            std::memcpy(
                g_project_frame_function,
                g_project_frame_original,
                kProjectFramePatchBytes);
            FlushInstructionCache(
                GetCurrentProcess(),
                g_project_frame_function,
                kProjectFramePatchBytes);
            DWORD ignored = 0;
            VirtualProtect(
                g_project_frame_function,
                kProjectFramePatchBytes,
                previous,
                &ignored);
        }
        g_project_frame_function = nullptr;
    }
    if (g_project_frame_trampoline != nullptr) {
        VirtualFree(
            reinterpret_cast<void*>(g_project_frame_trampoline),
            0,
            MEM_RELEASE);
        g_project_frame_trampoline = nullptr;
    }
}

void CompleteProjectOpen(BridgeStatus status) noexcept {
    const auto id = static_cast<CommandId>(InterlockedExchange(&g_project_command_id, 0));
    const auto nonce = g_project_nonce;
    RestoreProjectFrameDetour();
    PublishBridgeStatus(id, nonce, status, status == BridgeStatus::kConsumed ? 1U : 0U);
    g_project_loader = nullptr;
    g_project_nonce = 0;
    g_project_path[0] = '\0';
    g_project_path_size = 0;
    g_project_deadline = 0;
    g_project_window = nullptr;
}

void EnsureProjectOpenCanRun(std::uint64_t nonce) noexcept {
    if (nonce == 0 || nonce != g_project_nonce) {
        return;
    }
    if (g_project_window != nullptr) {
        InvalidateRect(g_project_window, nullptr, FALSE);
        PostMessageW(g_project_window, WM_PAINT, 0, 0);
    }
}

void CancelProjectOpen(std::uint64_t nonce) noexcept {
    if (nonce != 0 && nonce == g_project_nonce && g_project_command_id != 0) {
        CompleteProjectOpen(BridgeStatus::kNotConsumed);
    }
}

void ProjectFrameHook(void* app_state, void* context, void* frame) noexcept {
    const auto original = g_project_frame_trampoline;
    const auto id = static_cast<CommandId>(g_project_command_id);
    if (original == nullptr ||
        (id != CommandId::kProjectOpenPath && id != CommandId::kSaveProjectAs)) {
        if (original != nullptr) {
            original(app_state, context, frame);
        }
        return;
    }
    BridgeStatus status = BridgeStatus::kProfileMismatch;
    const OdinString path{
        g_project_path,
        static_cast<std::int64_t>(g_project_path_size),
    };
    if (!IsMapped(app_state, kUiContextOffset + sizeof(void*), false) ||
        g_project_path_size == 0) {
        status = BridgeStatus::kProfileMismatch;
    } else if (id == CommandId::kProjectOpenPath && g_project_loader != nullptr) {
        status = g_project_loader(&path, frame) ? BridgeStatus::kConsumed
                                                : BridgeStatus::kNotConsumed;
    } else if (id == CommandId::kSaveProjectAs && g_project_saver != nullptr) {
        // Same sequence as LiquiGen's Save-As dialog after a path is chosen.
        if (g_project_saver(&path, true, true, frame)) {
            if (g_project_read_only != nullptr) {
                *g_project_read_only = 0;
            }
            status = BridgeStatus::kConsumed;
        } else {
            status = BridgeStatus::kNotConsumed;
        }
    }
    original(app_state, context, frame);
    CompleteProjectOpen(status);
}

BridgeStatus BeginProjectOpen(
    const ModuleView& module,
    CommandId id,
    std::uint64_t nonce,
    HWND window,
    const char* path,
    std::size_t path_size) noexcept {
    if ((id != CommandId::kProjectOpenPath && id != CommandId::kSaveProjectAs) ||
        path == nullptr || path_size == 0 || path_size >= kMaximumPayloadBytes) {
        return BridgeStatus::kInternalError;
    }
    if (InterlockedCompareExchange(
            &g_project_command_id,
            static_cast<LONG>(id),
            0) != 0) {
        return BridgeStatus::kAlreadyPending;
    }
    // project_open / project_save may already be detouring the same callback.
    if (g_menu_command_id != 0 && g_menu_ui_from_app_state) {
        InterlockedExchange(&g_project_command_id, 0);
        return BridgeStatus::kAlreadyPending;
    }
    auto* frame_target = FindPattern(
        module.text,
        module.text_size,
        kProjectFramePattern,
        kProjectFrameMask,
        sizeof(kProjectFramePattern));
    auto* loader_match = FindPattern(
        module.text,
        module.text_size,
        kProjectLoaderPattern,
        kProjectLoaderMask,
        sizeof(kProjectLoaderPattern));
    if (frame_target == nullptr || loader_match == nullptr) {
        InterlockedExchange(&g_project_command_id, 0);
        return BridgeStatus::kProfileMismatch;
    }
    if (!IsMapped(loader_match, sizeof(kProjectLoaderPattern), false)) {
        InterlockedExchange(&g_project_command_id, 0);
        return BridgeStatus::kProfileMismatch;
    }
    g_project_saver = nullptr;
    g_project_read_only = nullptr;
    if (id == CommandId::kSaveProjectAs) {
        auto* saver = FindPattern(
            module.text,
            module.text_size,
            kProjectSaverPattern,
            kProjectSaverMask,
            sizeof(kProjectSaverPattern));
        auto** project_slot = FindProjectSlot(module);
        if (saver == nullptr || project_slot == nullptr ||
            !IsMapped(*project_slot, kProjectReadOnlyOffset + 1, true)) {
            InterlockedExchange(&g_project_command_id, 0);
            return BridgeStatus::kProfileMismatch;
        }
        g_project_saver = reinterpret_cast<ProjectSaveFunction>(saver);
        g_project_read_only = *project_slot + kProjectReadOnlyOffset;
    }
    HMODULE pinned = nullptr;
    if (!GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
            reinterpret_cast<LPCWSTR>(&ProjectFrameHook),
            &pinned)) {
        InterlockedExchange(&g_project_command_id, 0);
        return BridgeStatus::kInternalError;
    }
    auto* trampoline = static_cast<unsigned char*>(VirtualAlloc(
        nullptr,
        kProjectFramePatchBytes + 12,
        MEM_COMMIT | MEM_RESERVE,
        PAGE_EXECUTE_READWRITE));
    if (trampoline == nullptr) {
        InterlockedExchange(&g_project_command_id, 0);
        return BridgeStatus::kInternalError;
    }
    std::memcpy(g_project_frame_original, frame_target, kProjectFramePatchBytes);
    std::memcpy(trampoline, g_project_frame_original, kProjectFramePatchBytes);
    auto* cursor = trampoline + kProjectFramePatchBytes;
    cursor[0] = 0x48;
    cursor[1] = 0xB8;
    const auto continuation = reinterpret_cast<std::uintptr_t>(
        frame_target + kProjectFramePatchBytes);
    std::memcpy(cursor + 2, &continuation, sizeof(continuation));
    cursor[10] = 0xFF;
    cursor[11] = 0xE0;

    g_project_frame_function = frame_target;
    g_project_frame_trampoline = reinterpret_cast<ProjectFrameFunction>(trampoline);
    g_project_loader = reinterpret_cast<ProjectLoadFunction>(loader_match);
    std::memcpy(g_project_path, path, path_size);
    g_project_path[path_size] = '\0';
    g_project_path_size = path_size;
    g_project_nonce = nonce;
    g_project_deadline = GetTickCount64() + kGraphDispatchDeadlineMs;
    g_project_window = window;

    unsigned char patch[kProjectFramePatchBytes]{};
    patch[0] = 0x48;
    patch[1] = 0xB8;
    const auto hook = reinterpret_cast<std::uintptr_t>(&ProjectFrameHook);
    std::memcpy(patch + 2, &hook, sizeof(hook));
    patch[10] = 0xFF;
    patch[11] = 0xE0;
    std::memset(patch + 12, 0x90, kProjectFramePatchBytes - 12);
    DWORD previous = 0;
    if (!VirtualProtect(
            frame_target,
            kProjectFramePatchBytes,
            PAGE_EXECUTE_READWRITE,
            &previous)) {
        CompleteProjectOpen(BridgeStatus::kInternalError);
        return BridgeStatus::kInternalError;
    }
    std::memcpy(frame_target, patch, sizeof(patch));
    FlushInstructionCache(GetCurrentProcess(), frame_target, sizeof(patch));
    DWORD ignored = 0;
    VirtualProtect(frame_target, kProjectFramePatchBytes, previous, &ignored);
    InvalidateRect(window, nullptr, FALSE);
    PostMessageW(window, WM_PAINT, 0, 0);
    return BridgeStatus::kPending;
}

void GraphDispatchHook(
    void* ui_context,
    void* graph,
    void* auxiliary,
    void* layout,
    std::uintptr_t flags,
    void* frame) noexcept {
    const auto original = g_graph_trampoline;
    const auto id = static_cast<CommandId>(g_graph_command_id);
    if (original == nullptr || id == CommandId::kInvalid) {
        if (original != nullptr) {
            original(ui_context, graph, auxiliary, layout, flags, frame);
        }
        return;
    }
    BridgeStatus dispatch_status = BridgeStatus::kPending;
    ObserveGraphItems(graph);
    auto* frame_bytes = static_cast<unsigned char*>(ui_context);
    auto* frame_command_set = IsMapped(
                                  frame_bytes,
                                  kTriggeredCommandsOffset + sizeof(CommandSet),
                                  true)
                                  ? reinterpret_cast<CommandSet*>(
                                        frame_bytes + kTriggeredCommandsOffset)
                                  : nullptr;
    // 1.2.0 clears the triggered set at frame start, so the entry inserted
    // between frames is gone by now. Insert on every call, right before the
    // consumer runs; "consumed" then really means the graph erased it.
    bool inserted_now = false;
    if (!IsUsableCommandSet(frame_command_set)) {
        dispatch_status = BridgeStatus::kMapUnavailable;
    } else {
        const auto insertion = InsertCommand(
            frame_command_set,
            g_graph_command_data,
            g_graph_command_size);
        if (insertion != InsertResult::kInserted &&
            insertion != InsertResult::kAlreadyPresent) {
            dispatch_status = insertion == InsertResult::kFull
                                  ? BridgeStatus::kMapFull
                                  : BridgeStatus::kMapUnavailable;
        } else {
            if (g_graph_inserted && g_graph_command_set != nullptr &&
                g_graph_command_set != frame_command_set) {
                EraseCommand(g_graph_command_set, HostCommandName(id));
            }
            g_graph_command_set = frame_command_set;
            inserted_now = insertion == InsertResult::kInserted;
            g_graph_inserted = inserted_now;
        }
    }

    original(ui_context, graph, auxiliary, layout, flags, frame);
    if (dispatch_status != BridgeStatus::kPending) {
        CompleteGraphDispatch(dispatch_status);
        return;
    }
    const auto consumed = inserted_now &&
                          !ContainsCommand(g_graph_command_set, HostCommandName(id));
    if (ShouldCompleteGraphDispatch(id, consumed, g_graph_item_count)) {
        CompleteGraphDispatch(BridgeStatus::kConsumed);
        return;
    }
    // Not consumed this frame: drop our entry so nothing stale lingers; the
    // next call inserts it again.
    if (inserted_now && !consumed) {
        EraseCommand(g_graph_command_set, HostCommandName(id));
    }
    g_graph_inserted = false;
    ++g_graph_attempts;
    if (g_graph_attempts >= 240 || GetTickCount64() >= g_graph_deadline) {
        CompleteGraphDispatch(BridgeStatus::kNotConsumed);
    }
}

BridgeStatus BeginGraphDispatch(
    const ModuleView& module,
    CommandId id,
    std::uint64_t nonce,
    HWND window) noexcept {
    if (InterlockedCompareExchange(
            &g_graph_command_id,
            static_cast<LONG>(id),
            0) != 0) {
        return BridgeStatus::kAlreadyPending;
    }
    auto* target = FindPattern(
        module.text,
        module.text_size,
        kGraphConsumerPattern,
        kGraphConsumerMask,
        sizeof(kGraphConsumerPattern));
    const auto command = HostCommandName(id);
    const auto* literal = FindCommandLiteral(module, command);
    auto* command_set = FindTriggeredCommandSet(module);
    auto* layout = FindGraphLayoutSlot(module);
    if (target == nullptr || literal == nullptr || layout == nullptr ||
        command_set == nullptr) {
        InterlockedExchange(&g_graph_command_id, 0);
        return BridgeStatus::kProfileMismatch;
    }
    auto* command_guard = FindGraphCommandGuard(module, target);
    if (command_guard == nullptr ||
        command_guard[kGraphCommandGuardBranchOffset] != 0x74) {
        InterlockedExchange(&g_graph_command_id, 0);
        return BridgeStatus::kProfileMismatch;
    }
    // LiquiGen ignores a single-node selection for these commands (delete does
    // nothing, duplicate/copy take the whole graph), so refuse it rather than
    // act on the wrong nodes.
    if (IsSelectionEditCommand(id) && GraphSelectionCount(module) == 1) {
        InterlockedExchange(&g_graph_command_id, 0);
        return BridgeStatus::kInvalidParameter;
    }
    // The entry is inserted by GraphDispatchHook right before the consumer
    // runs; inserting here would be wiped by the next frame-start clear.
    if (ContainsCommand(command_set, command)) {
        InterlockedExchange(&g_graph_command_id, 0);
        return BridgeStatus::kAlreadyPending;
    }
    HMODULE pinned = nullptr;
    if (!GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
            reinterpret_cast<LPCWSTR>(&GraphDispatchHook),
            &pinned)) {
        InterlockedExchange(&g_graph_command_id, 0);
        return BridgeStatus::kInternalError;
    }
    auto* trampoline = static_cast<unsigned char*>(VirtualAlloc(
        nullptr,
        kGraphFunctionPatchBytes + 12,
        MEM_COMMIT | MEM_RESERVE,
        PAGE_EXECUTE_READWRITE));
    if (trampoline == nullptr) {
        InterlockedExchange(&g_graph_command_id, 0);
        return BridgeStatus::kInternalError;
    }
    std::memcpy(g_graph_original, target, kGraphFunctionPatchBytes);
    std::memcpy(trampoline, g_graph_original, kGraphFunctionPatchBytes);
    auto* cursor = trampoline + kGraphFunctionPatchBytes;
    cursor[0] = 0x48;
    cursor[1] = 0xB8;
    const auto continuation = reinterpret_cast<std::uintptr_t>(
        target + kGraphFunctionPatchBytes);
    std::memcpy(cursor + 2, &continuation, sizeof(continuation));
    cursor[10] = 0xFF;
    cursor[11] = 0xE0;
    g_graph_trampoline = reinterpret_cast<GraphConsumerFunction>(trampoline);
    g_graph_function = target;
    g_graph_command_guard = command_guard;
    std::memcpy(g_graph_guard_original, command_guard, sizeof(g_graph_guard_original));
    // 1.2.0: this slot is the layout index (0 = default, 1 = fullscreen graph,
    // 2-4 = other fullscreen panels). The graph panel is drawn in layouts 0
    // and 1, so only switch (and later restore) when it is not visible.
    {
        const auto current_layout = *layout;
        if (current_layout != 0 && current_layout != 1) {
            g_graph_layout = layout;
            g_graph_previous_layout = InterlockedExchange64(g_graph_layout, 1);
        } else {
            g_graph_layout = nullptr;
            g_graph_previous_layout = current_layout;
        }
    }
    g_graph_window = window;
    g_graph_nonce = nonce;
    g_graph_command_data = literal;
    g_graph_command_size = command.size();
    g_graph_command_set = command_set;
    g_graph_inserted = false;
    g_graph_deadline = GetTickCount64() + kGraphDispatchDeadlineMs;
    g_graph_attempts = 0;

    unsigned char patch[kGraphFunctionPatchBytes]{};
    patch[0] = 0x48;
    patch[1] = 0xB8;
    const auto hook = reinterpret_cast<std::uintptr_t>(&GraphDispatchHook);
    std::memcpy(patch + 2, &hook, sizeof(hook));
    patch[10] = 0xFF;
    patch[11] = 0xE0;
    std::memset(patch + 12, 0x90, kGraphFunctionPatchBytes - 12);
    DWORD previous = 0;
    if (!VirtualProtect(target, kGraphFunctionPatchBytes, PAGE_EXECUTE_READWRITE, &previous)) {
        RestoreGraphDetour();
        InterlockedExchange(&g_graph_command_id, 0);
        g_graph_command_set = nullptr;
        g_graph_inserted = false;
        return BridgeStatus::kInternalError;
    }
    std::memcpy(target, patch, sizeof(patch));
    FlushInstructionCache(GetCurrentProcess(), target, sizeof(patch));
    DWORD ignored = 0;
    VirtualProtect(target, kGraphFunctionPatchBytes, previous, &ignored);
    previous = 0;
    if (!VirtualProtect(command_guard, sizeof(kGraphCommandGuardPattern), PAGE_EXECUTE_READWRITE, &previous)) {
        CompleteGraphDispatch(BridgeStatus::kInternalError);
        return BridgeStatus::kInternalError;
    }
    if (IsGraphEditCommand(id)) {
        // Edit commands (select/delete/duplicate/align/...) live in the
        // "graph focused" block: drop the first je (fall through to the focus
        // test) and turn the focus test's je rel32 into jmp rel32 (same end).
        command_guard[kGraphCommandGuardBranchOffset] = 0x90;
        command_guard[kGraphCommandGuardBranchOffset + 1] = 0x90;
        command_guard[kGraphCommandGuardFocusJumpOffset] = 0x90;
        command_guard[kGraphCommandGuardFocusJumpOffset + 1] = 0xE9;
    } else {
        // Export/view commands: always take the first branch.
        command_guard[kGraphCommandGuardBranchOffset] = 0xEB;
    }
    FlushInstructionCache(GetCurrentProcess(), command_guard, sizeof(kGraphCommandGuardPattern));
    VirtualProtect(command_guard, sizeof(kGraphCommandGuardPattern), previous, &ignored);
    InvalidateRect(window, nullptr, FALSE);
    PostMessageW(window, WM_PAINT, 0, 0);
    return BridgeStatus::kPending;
}

// ---------------------------------------------------------------------------
// Live node parameters (LiquiGen 1.2.0)
//
// Every node starts with the reflected `Node` struct; `Node.variant` is an
// Odin `any` whose typeid names `^Node_<Type>`. The Odin runtime type table
// (.odinti) gives that struct's field names, offsets and types, so fields are
// addressed by name, never by hard-coded offsets. String fields are assigned
// through LiquiGen's own clone-and-free helper with the frame's Odin context
// allocator; scalar fields (bool/int/float/enum) are stored in place.
// ---------------------------------------------------------------------------

constexpr std::ptrdiff_t kTypeInfoSize = 0x00;
constexpr std::ptrdiff_t kTypeInfoId = 0x18;
constexpr std::ptrdiff_t kTypeInfoVariant = 0x20;
constexpr std::ptrdiff_t kTypeInfoTag = 0x68;
constexpr std::size_t kTypeInfoBytes = 0x70;
constexpr std::uint64_t kTagNamed = 1;
constexpr std::uint64_t kTagInteger = 2;
constexpr std::uint64_t kTagFloat = 4;
constexpr std::uint64_t kTagString = 7;
constexpr std::uint64_t kTagBoolean = 8;
constexpr std::uint64_t kTagPointer = 11;
constexpr std::uint64_t kTagStruct = 19;
constexpr std::uint64_t kTagEnum = 21;

constexpr std::ptrdiff_t kNodeLabelOffset = 0x10;
constexpr std::ptrdiff_t kNodeInfoOffset = 0x20;
constexpr std::ptrdiff_t kNodeInfoDisplayNameOffset = 0x08;
constexpr std::ptrdiff_t kNodeVariantTypeidOffset = 0x178;
constexpr std::size_t kNodeBaseBytes = 0x1F8;
constexpr std::int64_t kMaximumNodes = 4096;
constexpr std::int64_t kMaximumStringBytes = 64 * 1024;

// jui/common.odin: assign(dst: ^string, src: string, allocator, loc) clones src
// with the allocator, deletes the previous value, then stores the clone.
using StringAssignFunction = void (*)(OdinString*, const OdinString*, const void*, void*);
constexpr unsigned char kStringAssignPattern[] = {
    0x56, 0x57, 0x53, 0x48, 0x83, 0xEC, 0x70, 0x0F, 0x29, 0x74, 0x24, 0x60,
    0x4C, 0x89, 0xCE, 0x48, 0x89, 0xCF, 0x0F, 0x10, 0x02, 0x0F, 0x29, 0x44,
    0x24, 0x50, 0x41, 0x0F, 0x10, 0x00, 0x0F, 0x29, 0x44, 0x24, 0x40, 0x0F,
    0x57, 0xC0, 0x0F, 0x29, 0x44, 0x24, 0x30, 0x4C, 0x89, 0x4C, 0x24, 0x20,
};
constexpr char kStringAssignMask[] = "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx";

class JsonWriter {
public:
    JsonWriter(char* data, std::size_t capacity) noexcept : data_(data), capacity_(capacity) {}
    void Raw(const char* text) noexcept { Raw(text, std::strlen(text)); }
    void Raw(const char* text, std::size_t length) noexcept {
        if (size_ + length >= capacity_) {
            overflow_ = true;
            return;
        }
        std::memcpy(data_ + size_, text, length);
        size_ += length;
    }
    void String(const char* text, std::size_t length) noexcept {
        Raw("\"");
        for (std::size_t index = 0; index < length; ++index) {
            const auto value = static_cast<unsigned char>(text[index]);
            if (value == '"' || value == '\\') {
                const char escaped[2] = {'\\', static_cast<char>(value)};
                Raw(escaped, 2);
            } else if (value < 0x20) {
                char escaped[8]{};
                sprintf_s(escaped, "\\u%04x", value);
                Raw(escaped);
            } else {
                Raw(text + index, 1);
            }
        }
        Raw("\"");
    }
    void String(const char* text) noexcept { String(text, std::strlen(text)); }
    void Integer(long long value) noexcept {
        char buffer[32]{};
        sprintf_s(buffer, "%lld", value);
        Raw(buffer);
    }
    void Unsigned(unsigned long long value) noexcept {
        char buffer[32]{};
        sprintf_s(buffer, "%llu", value);
        Raw(buffer);
    }
    void Real(double value) noexcept {
        if (value != value || value > 1.0e308 || value < -1.0e308) {
            Raw("null");
            return;
        }
        char buffer[48]{};
        sprintf_s(buffer, "%.17g", value);
        Raw(buffer);
    }
    std::size_t Size() const noexcept { return size_; }
    bool Overflowed() const noexcept { return overflow_; }

private:
    char* data_;
    std::size_t capacity_;
    std::size_t size_ = 0;
    bool overflow_ = false;
};

bool IsReadableString(const OdinString* value, std::int64_t maximum) noexcept {
    return IsMapped(value, sizeof(OdinString), false) && value->size >= 0 &&
           value->size <= maximum &&
           (value->size == 0 ||
            IsMapped(value->data, static_cast<std::size_t>(value->size), false));
}

void WriteOdinString(JsonWriter& json, const OdinString* value) noexcept {
    if (IsReadableString(value, kMaximumStringBytes)) {
        json.String(value->data, static_cast<std::size_t>(value->size));
    } else {
        json.Raw("null");
    }
}

std::uint64_t TypeTag(const unsigned char* type_info) noexcept {
    return IsMapped(type_info, kTypeInfoBytes, false)
               ? *reinterpret_cast<const std::uint64_t*>(type_info + kTypeInfoTag)
               : 0;
}

std::int64_t TypeSize(const unsigned char* type_info) noexcept {
    return *reinterpret_cast<const std::int64_t*>(type_info + kTypeInfoSize);
}

const unsigned char* VariantPointer(const unsigned char* type_info, std::ptrdiff_t offset) noexcept {
    return *reinterpret_cast<const unsigned char* const*>(type_info + kTypeInfoVariant + offset);
}

const unsigned char* BaseType(const unsigned char* type_info) noexcept {
    for (int depth = 0; depth < 16 && TypeTag(type_info) == kTagNamed; ++depth) {
        type_info = VariantPointer(type_info, 0x10);  // Named.base
    }
    return type_info;
}

const OdinString* NamedTypeName(const unsigned char* type_info) noexcept {
    return TypeTag(type_info) == kTagNamed
               ? reinterpret_cast<const OdinString*>(type_info + kTypeInfoVariant)
               : nullptr;
}

struct StructFields {
    const unsigned char* const* types;
    const OdinString* names;
    const std::uintptr_t* offsets;
    std::int32_t count;
};

bool GetStructFields(const unsigned char* type_info, StructFields* result) noexcept {
    if (TypeTag(type_info) != kTagStruct) {
        return false;
    }
    result->types = reinterpret_cast<const unsigned char* const*>(VariantPointer(type_info, 0x00));
    result->names = reinterpret_cast<const OdinString*>(VariantPointer(type_info, 0x08));
    result->offsets = reinterpret_cast<const std::uintptr_t*>(VariantPointer(type_info, 0x10));
    result->count = *reinterpret_cast<const std::int32_t*>(type_info + kTypeInfoVariant + 0x28);
    if (result->count < 0 || result->count > 1024) {
        return false;
    }
    const auto count = static_cast<std::size_t>(result->count);
    return count == 0 ||
           (IsMapped(result->types, count * sizeof(void*), false) &&
            IsMapped(result->names, count * sizeof(OdinString), false) &&
            IsMapped(result->offsets, count * sizeof(std::uintptr_t), false));
}

const unsigned char* FindTypeInfoById(const ModuleView& module, std::uint64_t id) noexcept {
    if (module.type_info == nullptr || id == 0) {
        return nullptr;
    }
    for (std::size_t offset = 0; offset + kTypeInfoBytes <= module.type_info_size; offset += 8) {
        const auto* candidate = module.type_info + offset;
        if (*reinterpret_cast<const std::uint64_t*>(candidate + kTypeInfoId) == id) {
            const auto tag = TypeTag(candidate);
            if (tag >= 1 && tag <= 40) {
                return candidate;
            }
        }
    }
    return nullptr;
}

unsigned char** FindProjectSlot(const ModuleView& module) noexcept {
    auto* match = FindPattern(
        module.text,
        module.text_size,
        kTransportStatePattern,
        kTransportStateMask,
        sizeof(kTransportStatePattern));
    if (match == nullptr) {
        return nullptr;
    }
    std::int32_t displacement = 0;
    std::memcpy(&displacement, match + 3, sizeof(displacement));
    auto** slot = reinterpret_cast<unsigned char**>(match + 7 + displacement);
    return IsMapped(slot, sizeof(void*), false) ? slot : nullptr;
}

unsigned char* RootGraph(const ModuleView& module) noexcept {
    auto** project_slot = FindProjectSlot(module);
    if (project_slot == nullptr || !IsMapped(*project_slot, sizeof(void*), false)) {
        return nullptr;
    }
    return *reinterpret_cast<unsigned char**>(*project_slot);
}

// Graph context (root graph or a subgraph's graph_ctx): nodes at +0x08/+0x10.
bool NodesOfGraph(unsigned char* graph, unsigned char*** nodes, std::int64_t* count) noexcept {
    if (!IsMapped(graph, kGraphItemCountOffset + sizeof(std::int64_t), false)) {
        return false;
    }
    *count = *reinterpret_cast<const std::int64_t*>(graph + kGraphItemCountOffset);
    *nodes = *reinterpret_cast<unsigned char***>(graph + kGraphItemsOffset);
    return *count >= 0 && *count <= kMaximumNodes &&
           (*count == 0 ||
            IsMapped(*nodes, static_cast<std::size_t>(*count) * sizeof(void*), false));
}

// Root graph of the open project: project->graph->nodes.
bool GetGraphNodes(const ModuleView& module, unsigned char*** nodes, std::int64_t* count) noexcept {
    return NodesOfGraph(RootGraph(module), nodes, count);
}

struct NodeRef {
    unsigned char* node = nullptr;
    const unsigned char* named_type = nullptr;
    const unsigned char* struct_type = nullptr;
    std::uint64_t type_id = 0;
};

bool ResolveNodeInGraph(
    const ModuleView& module, unsigned char* graph, std::int64_t index, NodeRef* result) noexcept;

bool ResolveNode(const ModuleView& module, std::int64_t index, NodeRef* result) noexcept {
    return ResolveNodeInGraph(module, RootGraph(module), index, result);
}

bool ResolveNodeInGraph(
    const ModuleView& module, unsigned char* graph, std::int64_t index, NodeRef* result) noexcept {
    unsigned char** nodes = nullptr;
    std::int64_t count = 0;
    if (!NodesOfGraph(graph, &nodes, &count) || index < 0 || index >= count) {
        return false;
    }
    auto* node = nodes[index];
    if (!IsMapped(node, kNodeBaseBytes, true)) {
        return false;
    }
    const auto type_id = *reinterpret_cast<const std::uint64_t*>(node + kNodeVariantTypeidOffset);
    const auto* pointer_type = FindTypeInfoById(module, type_id);
    if (TypeTag(pointer_type) != kTagPointer) {
        return false;
    }
    const auto* named = VariantPointer(pointer_type, 0x00);  // Pointer.elem
    const auto* base = BaseType(named);
    if (TypeTag(base) != kTagStruct || TypeSize(base) < static_cast<std::int64_t>(kNodeBaseBytes) ||
        !IsMapped(node, static_cast<std::size_t>(TypeSize(base)), true)) {
        return false;
    }
    result->node = node;
    result->named_type = named;
    result->struct_type = base;
    result->type_id = type_id;
    return true;
}

void WriteNodeSummary(JsonWriter& json, std::int64_t index, const NodeRef& node) noexcept {
    json.Raw("\"index\":");
    json.Integer(index);
    json.Raw(",\"type\":");
    const auto* info = *reinterpret_cast<unsigned char* const*>(node.node + kNodeInfoOffset);
    if (IsMapped(info, kNodeInfoDisplayNameOffset + sizeof(OdinString), false)) {
        WriteOdinString(json, reinterpret_cast<const OdinString*>(info + kNodeInfoDisplayNameOffset));
    } else {
        json.Raw("null");
    }
    json.Raw(",\"label\":");
    WriteOdinString(json, reinterpret_cast<const OdinString*>(node.node + kNodeLabelOffset));
    json.Raw(",\"struct\":");
    WriteOdinString(json, NamedTypeName(node.named_type));
}

enum class FieldKind { kUnsupported, kBool, kInteger, kFloat, kString, kEnum, kStruct, kVector };

constexpr std::uint64_t kTagArray = 14;
constexpr std::size_t kMaximumVectorBytes = 16 * 8;

FieldKind KindOf(const unsigned char* type_info) noexcept {
    const auto* base = BaseType(type_info);
    const auto size = TypeTag(base) == 0 ? 0 : TypeSize(base);
    switch (TypeTag(base)) {
        case kTagArray: {
            // Fixed arrays of scalars (position, rotation, colours, flags).
            const auto* element = VariantPointer(base, 0x00);
            const auto element_size = *reinterpret_cast<const std::int64_t*>(base + kTypeInfoVariant + 0x08);
            const auto count = *reinterpret_cast<const std::int64_t*>(base + kTypeInfoVariant + 0x10);
            const auto element_kind = KindOf(element);
            const bool scalar = element_kind == FieldKind::kBool ||
                                element_kind == FieldKind::kInteger ||
                                element_kind == FieldKind::kFloat;
            return scalar && count >= 1 && count <= 16 && element_size >= 1 &&
                           element_size * count <= static_cast<std::int64_t>(kMaximumVectorBytes) &&
                           element_size * count == size
                       ? FieldKind::kVector
                       : FieldKind::kUnsupported;
        }
        case kTagBoolean:
            return size == 1 ? FieldKind::kBool : FieldKind::kUnsupported;
        case kTagInteger:
            return size == 1 || size == 2 || size == 4 || size == 8 ? FieldKind::kInteger
                                                                    : FieldKind::kUnsupported;
        case kTagFloat:
            return size == 4 || size == 8 ? FieldKind::kFloat : FieldKind::kUnsupported;
        case kTagString:
            return size == 16 ? FieldKind::kString : FieldKind::kUnsupported;
        case kTagEnum: {
            const auto* backing = BaseType(VariantPointer(base, 0x00));
            const auto backing_size = TypeSize(base);
            return TypeTag(backing) == kTagInteger &&
                           (backing_size == 1 || backing_size == 2 || backing_size == 4 ||
                            backing_size == 8)
                       ? FieldKind::kEnum
                       : FieldKind::kUnsupported;
        }
        case kTagStruct:
            return FieldKind::kStruct;
        default:
            return FieldKind::kUnsupported;
    }
}

const char* KindName(FieldKind kind) noexcept {
    switch (kind) {
        case FieldKind::kBool: return "bool";
        case FieldKind::kInteger: return "int";
        case FieldKind::kFloat: return "float";
        case FieldKind::kString: return "string";
        case FieldKind::kEnum: return "enum";
        case FieldKind::kStruct: return "struct";
        case FieldKind::kVector: return "vector";
        default: return "unsupported";
    }
}

std::int64_t ReadSigned(const unsigned char* address, std::int64_t size, bool is_signed) noexcept {
    switch (size) {
        case 1: return is_signed ? *reinterpret_cast<const std::int8_t*>(address)
                                 : *reinterpret_cast<const std::uint8_t*>(address);
        case 2: return is_signed ? *reinterpret_cast<const std::int16_t*>(address)
                                 : *reinterpret_cast<const std::uint16_t*>(address);
        case 4: return is_signed ? *reinterpret_cast<const std::int32_t*>(address)
                                 : *reinterpret_cast<const std::uint32_t*>(address);
        default: return *reinterpret_cast<const std::int64_t*>(address);
    }
}

void WriteInteger(unsigned char* address, std::int64_t size, std::int64_t value) noexcept {
    switch (size) {
        case 1: *reinterpret_cast<std::int8_t*>(address) = static_cast<std::int8_t>(value); break;
        case 2: *reinterpret_cast<std::int16_t*>(address) = static_cast<std::int16_t>(value); break;
        case 4: *reinterpret_cast<std::int32_t*>(address) = static_cast<std::int32_t>(value); break;
        default: *reinterpret_cast<std::int64_t*>(address) = value; break;
    }
}

bool IntegerIsSigned(const unsigned char* integer_type) noexcept {
    return *reinterpret_cast<const bool*>(integer_type + kTypeInfoVariant);
}

void WriteValue(JsonWriter& json, const unsigned char* type_info, const unsigned char* address) noexcept {
    const auto* base = BaseType(type_info);
    const auto size = TypeSize(base);
    switch (KindOf(type_info)) {
        case FieldKind::kBool:
            json.Raw(*address != 0 ? "true" : "false");
            return;
        case FieldKind::kInteger: {
            const auto is_signed = IntegerIsSigned(base);
            if (!is_signed && size == 8) {
                json.Unsigned(*reinterpret_cast<const std::uint64_t*>(address));
            } else {
                json.Integer(ReadSigned(address, size, is_signed));
            }
            return;
        }
        case FieldKind::kFloat:
            json.Real(size == 4 ? *reinterpret_cast<const float*>(address)
                                : *reinterpret_cast<const double*>(address));
            return;
        case FieldKind::kString:
            WriteOdinString(json, reinterpret_cast<const OdinString*>(address));
            return;
        case FieldKind::kVector: {
            const auto* element = VariantPointer(base, 0x00);
            const auto element_size = *reinterpret_cast<const std::int64_t*>(base + kTypeInfoVariant + 0x08);
            const auto count = *reinterpret_cast<const std::int64_t*>(base + kTypeInfoVariant + 0x10);
            json.Raw("[");
            for (std::int64_t index = 0; index < count; ++index) {
                if (index != 0) {
                    json.Raw(",");
                }
                WriteValue(json, element, address + index * element_size);
            }
            json.Raw("]");
            return;
        }
        case FieldKind::kEnum: {
            const auto* backing = BaseType(VariantPointer(base, 0x00));
            const auto value = ReadSigned(address, size, IntegerIsSigned(backing));
            const auto* names = reinterpret_cast<const OdinString*>(VariantPointer(base, 0x08));
            const auto name_count = *reinterpret_cast<const std::int64_t*>(base + kTypeInfoVariant + 0x10);
            const auto* values = reinterpret_cast<const std::int64_t*>(VariantPointer(base, 0x18));
            const auto value_count = *reinterpret_cast<const std::int64_t*>(base + kTypeInfoVariant + 0x20);
            if (name_count == value_count && name_count > 0 && name_count < 4096 &&
                IsMapped(names, static_cast<std::size_t>(name_count) * sizeof(OdinString), false) &&
                IsMapped(values, static_cast<std::size_t>(value_count) * sizeof(std::int64_t), false)) {
                for (std::int64_t index = 0; index < name_count; ++index) {
                    if (values[index] == value) {
                        WriteOdinString(json, &names[index]);
                        return;
                    }
                }
            }
            json.Integer(value);
            return;
        }
        default:
            json.Raw("null");
    }
}

constexpr std::ptrdiff_t kParameterInfoLabelOffset = 0x10;
const unsigned char* FindParameterInfo(const unsigned char* node, std::string_view name, std::int64_t* index) noexcept;
bool IsParameterAutomated(const unsigned char* node, std::int64_t index) noexcept;

// Lists supported fields, expanding nested structs as dotted paths. Fields
// that are registered LiquiGen parameters also report their UI label and
// whether keyframe automation drives them.
void WriteFields(
    JsonWriter& json,
    const unsigned char* node,
    const unsigned char* struct_type,
    const unsigned char* address,
    const char* prefix,
    int depth,
    bool* first) noexcept {
    StructFields fields{};
    if (depth > 3 || !GetStructFields(struct_type, &fields)) {
        return;
    }
    for (std::int32_t index = 0; index < fields.count; ++index) {
        const auto& name = fields.names[index];
        if (!IsReadableString(&name, 128) || name.size == 0) {
            continue;
        }
        char path[256]{};
        sprintf_s(path, "%s%s%.*s", prefix, prefix[0] != '\0' ? "." : "",
                  static_cast<int>(name.size), name.data);
        const auto* field_type = fields.types[index];
        const auto* field_address = address + fields.offsets[index];
        const auto kind = KindOf(field_type);
        if (kind == FieldKind::kStruct) {
            WriteFields(json, node, BaseType(field_type), field_address, path, depth + 1, first);
            continue;
        }
        if (kind == FieldKind::kUnsupported) {
            continue;
        }
        json.Raw(*first ? "{\"name\":" : ",{\"name\":");
        *first = false;
        json.String(path);
        json.Raw(",\"kind\":\"");
        json.Raw(KindName(kind));
        json.Raw("\",\"value\":");
        WriteValue(json, field_type, field_address);
        std::int64_t parameter_index = -1;
        if (const auto* info = FindParameterInfo(node, path, &parameter_index)) {
            json.Raw(",\"label\":");
            WriteOdinString(json, reinterpret_cast<const OdinString*>(info + kParameterInfoLabelOffset));
            json.Raw(",\"automated\":");
            json.Raw(IsParameterAutomated(node, parameter_index) ? "true" : "false");
        }
        json.Raw("}");
    }
}

// Parameter registry: the node's info (node+0x20) holds a slice of
// Parameter_Info records (0xE0 bytes: name, label, description, unit, ...)
// in the order LiquiGen saves parameters. Node.parameter_automation
// (map[int]Automation at node+0x98) is keyed by the index into that slice.
constexpr std::ptrdiff_t kNodeInfoParametersOffset = 0x110;
constexpr std::size_t kParameterInfoStride = 0xE0;
constexpr std::ptrdiff_t kNodeAutomationOffset = 0x98;
constexpr std::size_t kAutomationCellBytes = 0x100;  // Automation (0xC8) padded to 64-byte cells
constexpr std::ptrdiff_t kAutomationDisabledOffset = 0xC0;

const unsigned char* FindParameterInfo(const unsigned char* node, std::string_view name, std::int64_t* index) noexcept {
    const auto* info = *reinterpret_cast<unsigned char* const*>(node + kNodeInfoOffset);
    if (!IsMapped(info, kNodeInfoParametersOffset + 16, false)) {
        return nullptr;
    }
    const auto* entries = *reinterpret_cast<unsigned char* const*>(info + kNodeInfoParametersOffset);
    const auto count = *reinterpret_cast<const std::int64_t*>(info + kNodeInfoParametersOffset + 8);
    if (count <= 0 || count > 4096 ||
        !IsMapped(entries, static_cast<std::size_t>(count) * kParameterInfoStride, false)) {
        return nullptr;
    }
    for (std::int64_t position = 0; position < count; ++position) {
        const auto* entry = entries + position * kParameterInfoStride;
        const auto* entry_name = reinterpret_cast<const OdinString*>(entry);
        if (IsReadableString(entry_name, 256) &&
            std::string_view(entry_name->data, static_cast<std::size_t>(entry_name->size)) == name) {
            *index = position;
            return entry;
        }
    }
    return nullptr;
}

// True when the parameter has enabled keyframe automation (a static write
// would be overwritten by the animation every frame).
bool IsParameterAutomated(const unsigned char* node, std::int64_t index) noexcept {
    const auto* map = reinterpret_cast<const CommandSet*>(node + kNodeAutomationOffset);
    const auto exponent = map->encoded_table & 0x3F;
    if (map->encoded_table == 0 || map->count <= 0 || exponent > 12) {
        return false;
    }
    const std::size_t capacity = std::size_t{1} << exponent;
    const auto* table = reinterpret_cast<const unsigned char*>(map->encoded_table & ~std::uintptr_t{0x3F});
    const std::size_t keys_bytes = (capacity * 8 + 63) & ~std::size_t{63};
    const std::size_t total = keys_bytes + capacity * kAutomationCellBytes + capacity * 8;
    if (!IsMapped(table, total, false)) {
        return false;
    }
    const auto* keys = reinterpret_cast<const std::int64_t*>(table);
    const auto* hashes = reinterpret_cast<const std::uint64_t*>(table + keys_bytes + capacity * kAutomationCellBytes);
    for (std::size_t slot = 0; slot < capacity; ++slot) {
        if (hashes[slot] != 0 && keys[slot] == index) {
            const auto* value = table + keys_bytes + slot * kAutomationCellBytes;
            return value[kAutomationDisabledOffset] == 0;
        }
    }
    return false;
}

// Base `Node` fields that are safe to edit; the rest are engine internals.
bool IsWritableNodeBaseField(std::string_view path) noexcept {
    return path == "node.label" || path == "node.disabled" || path == "node.bypassed" ||
           path == "node.on" || path == "node.pos";
}

bool ResolveField(
    const unsigned char* struct_type,
    unsigned char* address,
    std::string_view path,
    unsigned char** field_address,
    const unsigned char** field_type) noexcept;

// A Subgraph node's inner graph (subgraph_data.graph_ctx), or nullptr.
unsigned char* SubgraphOf(const NodeRef& node) noexcept {
    unsigned char* field = nullptr;
    const unsigned char* type = nullptr;
    if (!ResolveField(node.struct_type, node.node, "subgraph_data.graph_ctx", &field, &type) ||
        TypeTag(BaseType(type)) != kTagPointer) {
        return nullptr;
    }
    auto* graph = *reinterpret_cast<unsigned char**>(field);
    return IsMapped(graph, kGraphItemCountOffset + sizeof(std::int64_t), false) ? graph : nullptr;
}

constexpr int kMaximumNodePathDepth = 8;

// Node selector "i" (root graph) or "i/j/k" (descending into subgraph nodes).
// On success `graph` is the graph holding the addressed node and `index` its
// position; with `container_only` the whole path must name subgraph nodes and
// `graph` becomes the innermost subgraph (for listing its nodes).
bool ResolveNodePath(
    const ModuleView& module,
    std::string_view path,
    unsigned char** graph,
    std::int64_t* index,
    bool container_only = false) noexcept {
    auto* current = RootGraph(module);
    std::int64_t parts[kMaximumNodePathDepth]{};
    int count = 0;
    while (!path.empty()) {
        if (count == kMaximumNodePathDepth) {
            return false;
        }
        const auto slash = path.find('/');
        const auto part = path.substr(0, slash);
        std::int64_t value = 0;
        if (part.empty() || part.size() > 9) {
            return false;
        }
        for (const char digit : part) {
            if (digit < '0' || digit > '9') {
                return false;
            }
            value = value * 10 + (digit - '0');
        }
        parts[count++] = value;
        path = slash == std::string_view::npos ? std::string_view{} : path.substr(slash + 1);
    }
    const int descend = container_only ? count : count - 1;
    if (descend < 0 || (!container_only && count == 0)) {
        return false;
    }
    for (int level = 0; level < descend; ++level) {
        NodeRef node{};
        if (!ResolveNodeInGraph(module, current, parts[level], &node)) {
            return false;
        }
        current = SubgraphOf(node);
        if (current == nullptr) {
            return false;
        }
    }
    *graph = current;
    *index = container_only ? -1 : parts[count - 1];
    return current != nullptr;
}

bool ResolveNodeByPath(const ModuleView& module, std::string_view path, NodeRef* result) noexcept {
    unsigned char* graph = nullptr;
    std::int64_t index = -1;
    return ResolveNodePath(module, path, &graph, &index) &&
           ResolveNodeInGraph(module, graph, index, result);
}

bool ResolveField(
    const unsigned char* struct_type,
    unsigned char* address,
    std::string_view path,
    unsigned char** field_address,
    const unsigned char** field_type) noexcept {
    const auto* current_type = struct_type;
    auto* current_address = address;
    while (!path.empty()) {
        const auto dot = path.find('.');
        const auto segment = path.substr(0, dot);
        StructFields fields{};
        if (!GetStructFields(BaseType(current_type), &fields)) {
            return false;
        }
        bool found = false;
        for (std::int32_t index = 0; index < fields.count; ++index) {
            const auto& name = fields.names[index];
            if (IsReadableString(&name, 128) &&
                std::string_view(name.data, static_cast<std::size_t>(name.size)) == segment) {
                current_type = fields.types[index];
                current_address += fields.offsets[index];
                found = true;
                break;
            }
        }
        if (!found) {
            return false;
        }
        path = dot == std::string_view::npos ? std::string_view{} : path.substr(dot + 1);
    }
    *field_address = current_address;
    *field_type = current_type;
    return true;
}

struct ParameterRequest {
    std::int64_t node_index = -1;
    char node_path[64]{};
    char field[256]{};
    char value[kMaximumPayloadBytes]{};
    std::size_t value_size = 0;
};

bool ParseParameterRequest(const char* payload, std::size_t size, ParameterRequest* request) noexcept {
    if (payload == nullptr || size == 0 || size >= kMaximumPayloadBytes) {
        return false;
    }
    const std::string_view text(payload, size);
    const auto first = text.find(kFieldSeparator);
    const auto second = first == std::string_view::npos
                            ? std::string_view::npos
                            : text.find(kFieldSeparator, first + 1);
    if (first == std::string_view::npos || second == std::string_view::npos) {
        return false;
    }
    // Node selector: "-1" (none), "i" (root graph) or "i/j/..." (subgraphs).
    if (first == 0 || first >= sizeof(request->node_path)) {
        return false;
    }
    const auto selector = text.substr(0, first);
    if (selector == "-1") {
        request->node_path[0] = '\0';
        request->node_index = -1;
    } else {
        for (const char character : selector) {
            if ((character < '0' || character > '9') && character != '/') {
                return false;
            }
        }
        std::memcpy(request->node_path, selector.data(), selector.size());
        request->node_path[selector.size()] = '\0';
        char* end = nullptr;
        request->node_index = _strtoi64(request->node_path, &end, 10);
    }
    const auto field = text.substr(first + 1, second - first - 1);
    const auto value = text.substr(second + 1);
    if (field.size() >= sizeof(request->field)) {
        return false;
    }
    std::memcpy(request->field, field.data(), field.size());
    request->field[field.size()] = '\0';
    std::memcpy(request->value, value.data(), value.size());
    request->value[value.size()] = '\0';
    request->value_size = value.size();
    return true;
}

void WriteError(JsonWriter& json, const char* code, const char* detail = nullptr) noexcept {
    json.Raw("{\"error\":");
    json.String(code);
    if (detail != nullptr) {
        json.Raw(",\"detail\":");
        json.String(detail);
    }
    json.Raw("}");
}

// Lists the root graph, or with a path the graph inside that subgraph node.
// Every entry carries "path" (the selector to address it) and, for subgraph
// nodes, "subgraph": true.
BridgeStatus ListNodes(const ModuleView& module, const char* container, JsonWriter& json) noexcept {
    unsigned char* graph = RootGraph(module);
    std::int64_t ignored = -1;
    if (container != nullptr && container[0] != '\0' &&
        !ResolveNodePath(module, container, &graph, &ignored, true)) {
        WriteError(json, "subgraph_not_found", container);
        return BridgeStatus::kInvalidParameter;
    }
    unsigned char** nodes = nullptr;
    std::int64_t count = 0;
    if (!NodesOfGraph(graph, &nodes, &count)) {
        WriteError(json, "graph_unavailable");
        return BridgeStatus::kProfileMismatch;
    }
    const bool nested = container != nullptr && container[0] != '\0';
    json.Raw("{\"graph\":");
    json.String(nested ? container : "root");
    json.Raw(",\"count\":");
    json.Integer(count);
    json.Raw(",\"nodes\":[");
    for (std::int64_t index = 0; index < count; ++index) {
        NodeRef node{};
        if (index != 0) {
            json.Raw(",");
        }
        json.Raw("{");
        if (ResolveNodeInGraph(module, graph, index, &node)) {
            WriteNodeSummary(json, index, node);
            if (SubgraphOf(node) != nullptr) {
                json.Raw(",\"subgraph\":true");
            }
        } else {
            json.Raw("\"index\":");
            json.Integer(index);
            json.Raw(",\"error\":\"unresolved_type\"");
        }
        char path[96]{};
        if (nested) {
            sprintf_s(path, "%s/%lld", container, static_cast<long long>(index));
        } else {
            sprintf_s(path, "%lld", static_cast<long long>(index));
        }
        json.Raw(",\"path\":");
        json.String(path);
        json.Raw("}");
    }
    json.Raw("]}");
    return BridgeStatus::kConsumed;
}

BridgeStatus GetNodeParameters(
    const ModuleView& module,
    const ParameterRequest& request,
    JsonWriter& json) noexcept {
    NodeRef node{};
    if (!ResolveNodeByPath(module, request.node_path, &node)) {
        WriteError(json, "node_not_found");
        return BridgeStatus::kInvalidParameter;
    }
    json.Raw("{\"path\":");
    json.String(request.node_path);
    json.Raw(",");
    WriteNodeSummary(json, request.node_index, node);
    json.Raw(",\"fields\":[");
    bool first = true;
    WriteFields(json, node.node, node.struct_type, node.node, "", 0, &first);
    json.Raw("]}");
    return BridgeStatus::kConsumed;
}

// Validates node, field and value without touching host state.
BridgeStatus CheckParameterWrite(
    const ModuleView& module,
    const ParameterRequest& request,
    NodeRef* node,
    unsigned char** field_address,
    const unsigned char** field_type,
    JsonWriter& json) noexcept {
    if (!ResolveNodeByPath(module, request.node_path, node)) {
        WriteError(json, "node_not_found");
        return BridgeStatus::kInvalidParameter;
    }
    const std::string_view path(request.field);
    if (path.substr(0, 5) == "node." && !IsWritableNodeBaseField(path)) {
        WriteError(json, "field_read_only", "only node.label/disabled/bypassed/on are writable");
        return BridgeStatus::kInvalidParameter;
    }
    if (!ResolveField(node->struct_type, node->node, path, field_address, field_type)) {
        WriteError(json, "field_not_found", request.field);
        return BridgeStatus::kInvalidParameter;
    }
    const auto kind = KindOf(*field_type);
    if (kind == FieldKind::kUnsupported || kind == FieldKind::kStruct) {
        WriteError(json, "unsupported_field_type", KindName(kind));
        return BridgeStatus::kInvalidParameter;
    }
    std::int64_t parameter_index = -1;
    if (FindParameterInfo(node->node, path, &parameter_index) != nullptr &&
        IsParameterAutomated(node->node, parameter_index)) {
        WriteError(json, "parameter_automated",
                   "keyframes drive this parameter; edit them with edit_live_graph set_keyframes/clear_keyframes");
        return BridgeStatus::kInvalidParameter;
    }
    return BridgeStatus::kConsumed;
}

bool EqualsIgnoreCase(std::string_view left, std::string_view right) noexcept {
    if (left.size() != right.size()) {
        return false;
    }
    for (std::size_t index = 0; index < left.size(); ++index) {
        auto a = left[index];
        auto b = right[index];
        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
        if (a != b) {
            return false;
        }
    }
    return true;
}

// Parses `text` for one scalar field (bool/int/float/enum) and stores it.
// Returns nullptr on success or a short error description.
const char* StoreScalar(
    FieldKind kind, const unsigned char* type, unsigned char* address, std::string_view text) noexcept {
    char buffer[128]{};
    if (text.empty() || text.size() >= sizeof(buffer)) {
        return "value is empty or too long";
    }
    std::memcpy(buffer, text.data(), text.size());
    const auto* base = BaseType(type);
    const auto size = TypeSize(base);
    char* end = nullptr;
    switch (kind) {
        case FieldKind::kBool:
            if (EqualsIgnoreCase(text, "true") || text == "1") {
                *address = 1;
            } else if (EqualsIgnoreCase(text, "false") || text == "0") {
                *address = 0;
            } else {
                return "expected true/false";
            }
            return nullptr;
        case FieldKind::kInteger: {
            const auto parsed = _strtoi64(buffer, &end, 0);
            if (end == buffer || *end != '\0') {
                return "expected an integer";
            }
            WriteInteger(address, size, parsed);
            return nullptr;
        }
        case FieldKind::kFloat: {
            const auto parsed = std::strtod(buffer, &end);
            if (end == buffer || *end != '\0' || parsed != parsed) {
                return "expected a number";
            }
            if (size == 4) {
                *reinterpret_cast<float*>(address) = static_cast<float>(parsed);
            } else {
                *reinterpret_cast<double*>(address) = parsed;
            }
            return nullptr;
        }
        case FieldKind::kEnum: {
            const auto* names = reinterpret_cast<const OdinString*>(VariantPointer(base, 0x08));
            const auto count = *reinterpret_cast<const std::int64_t*>(base + kTypeInfoVariant + 0x10);
            const auto* values = reinterpret_cast<const std::int64_t*>(VariantPointer(base, 0x18));
            if (count <= 0 || count >= 4096 ||
                !IsMapped(names, static_cast<std::size_t>(count) * sizeof(OdinString), false) ||
                !IsMapped(values, static_cast<std::size_t>(count) * sizeof(std::int64_t), false)) {
                return "enum metadata unavailable";
            }
            const auto numeric = _strtoi64(buffer, &end, 0);
            const bool is_number = end != buffer && *end == '\0';
            for (std::int64_t index = 0; index < count; ++index) {
                if ((IsReadableString(&names[index], 256) &&
                     EqualsIgnoreCase(
                         std::string_view(names[index].data, static_cast<std::size_t>(names[index].size)),
                         text)) ||
                    (is_number && values[index] == numeric)) {
                    WriteInteger(address, size, values[index]);
                    return nullptr;
                }
            }
            return "not a member of the enum";
        }
        default:
            return "unsupported element type";
    }
}

// Runs on the UI thread inside the menu detour; `context` is the live Odin
// context whose first member is context.allocator.
BridgeStatus ApplyParameterWrite(
    const ModuleView& module,
    const ParameterRequest& request,
    StringAssignFunction assign,
    void* context,
    JsonWriter& json) noexcept {
    NodeRef node{};
    unsigned char* address = nullptr;
    const unsigned char* type = nullptr;
    char scratch[512]{};
    JsonWriter check(scratch, sizeof(scratch));
    if (CheckParameterWrite(module, request, &node, &address, &type, check) != BridgeStatus::kConsumed) {
        json.Raw(scratch, check.Size());
        return BridgeStatus::kInvalidParameter;
    }
    const auto* base = BaseType(type);
    const auto size = TypeSize(base);
    const auto kind = KindOf(type);
    const std::string_view text(request.value, request.value_size);

    char old_value[2048]{};
    JsonWriter old_json(old_value, sizeof(old_value));
    WriteValue(old_json, type, address);

    (void)size;
    switch (kind) {
        case FieldKind::kBool:
        case FieldKind::kInteger:
        case FieldKind::kFloat:
        case FieldKind::kEnum:
            if (const auto* error = StoreScalar(kind, type, address, text)) {
                WriteError(json, "invalid_value", error);
                return BridgeStatus::kInvalidParameter;
            }
            break;
        case FieldKind::kVector: {
            // "x,y,z" or "[x, y, z]"; every element is validated before any
            // byte of the host field changes.
            const auto* element = VariantPointer(base, 0x00);
            const auto element_size = *reinterpret_cast<const std::int64_t*>(base + kTypeInfoVariant + 0x08);
            const auto count = *reinterpret_cast<const std::int64_t*>(base + kTypeInfoVariant + 0x10);
            const auto element_kind = KindOf(element);
            unsigned char staged[kMaximumVectorBytes]{};
            std::memcpy(staged, address, static_cast<std::size_t>(element_size * count));
            auto rest = text;
            while (!rest.empty() && (rest.front() == '[' || rest.front() == ' ')) rest.remove_prefix(1);
            while (!rest.empty() && (rest.back() == ']' || rest.back() == ' ')) rest.remove_suffix(1);
            std::int64_t written = 0;
            while (written < count) {
                const auto comma = rest.find(',');
                auto part = rest.substr(0, comma);
                while (!part.empty() && part.front() == ' ') part.remove_prefix(1);
                while (!part.empty() && part.back() == ' ') part.remove_suffix(1);
                if (part.empty()) {
                    break;
                }
                if (const auto* error =
                        StoreScalar(element_kind, element, staged + written * element_size, part)) {
                    WriteError(json, "invalid_value", error);
                    return BridgeStatus::kInvalidParameter;
                }
                ++written;
                if (comma == std::string_view::npos) {
                    rest = {};
                    break;
                }
                rest = rest.substr(comma + 1);
            }
            if (written != count || !rest.empty()) {
                WriteError(json, "invalid_value", "vector needs exactly one value per component");
                return BridgeStatus::kInvalidParameter;
            }
            std::memcpy(address, staged, static_cast<std::size_t>(element_size * count));
            break;
        }
        case FieldKind::kString: {
            if (assign == nullptr || context == nullptr ||
                !IsMapped(context, 2 * sizeof(void*), false)) {
                WriteError(json, "string_assign_unavailable");
                return BridgeStatus::kProfileMismatch;
            }
            const OdinString source{request.value, static_cast<std::int64_t>(request.value_size)};
            assign(reinterpret_cast<OdinString*>(address), &source, context, context);
            break;
        }
        default:
            WriteError(json, "unsupported_field_type");
            return BridgeStatus::kInvalidParameter;
    }
    json.Raw("{");
    WriteNodeSummary(json, request.node_index, node);
    json.Raw(",\"field\":");
    json.String(request.field);
    json.Raw(",\"kind\":\"");
    json.Raw(KindName(kind));
    json.Raw("\",\"old\":");
    json.Raw(old_value, old_json.Size());
    json.Raw(",\"new\":");
    WriteValue(json, type, address);
    json.Raw("}");
    return BridgeStatus::kConsumed;
}

// Minimal Odin `runtime.Context`: allocator and temp_allocator lead the
// struct; the remaining members stay zero (default assertion/logger procs).
struct alignas(16) SyntheticContext {
    void* allocator_procedure;
    void* allocator_data;
    void* temp_allocator_procedure;
    void* temp_allocator_data;
    unsigned char remainder[0x100];
};

// Node.inputs is a [dynamic] array (data, len, cap, allocator); its allocator
// is the one that owns the node's strings (verified: Odin heap allocator).
constexpr std::ptrdiff_t kNodeInputsAllocatorOffset = 0x28 + 0x18;

bool AllocatorFromNode(const ModuleView& module, const unsigned char* node, SyntheticContext* context) noexcept {
    auto* procedure = *reinterpret_cast<unsigned char* const*>(node + kNodeInputsAllocatorOffset);
    auto* data = *reinterpret_cast<void* const*>(node + kNodeInputsAllocatorOffset + 8);
    if (procedure < module.text || procedure >= module.text + module.text_size) {
        return false;
    }
    *context = SyntheticContext{};
    context->allocator_procedure = procedure;
    context->allocator_data = data;
    context->temp_allocator_procedure = procedure;
    context->temp_allocator_data = data;
    return true;
}

// Nodes without inputs never initialised that array's allocator; every node
// shares the same heap allocator, so fall back to any node that has one.
bool BuildNodeAllocatorContext(
    const ModuleView& module,
    const NodeRef& node,
    SyntheticContext* context) noexcept {
    if (AllocatorFromNode(module, node.node, context)) {
        return true;
    }
    unsigned char** nodes = nullptr;
    std::int64_t count = 0;
    if (!GetGraphNodes(module, &nodes, &count)) {
        return false;
    }
    for (std::int64_t index = 0; index < count; ++index) {
        if (IsMapped(nodes[index], kNodeBaseBytes, false) &&
            AllocatorFromNode(module, nodes[index], context)) {
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// Node selection (graph widget state)
//
// The node-graph widget keeps its state in ui.basic_state (jui RTTI field at
// ui+0x1378, map[id] -> {state, typeid}); the graph view state starts with the
// graph pointer. Selection is changed through jui's own
// set_selection(view, []Item, clear, context), exactly like "select-all",
// with Item = {node pointer, kind 1}.
// ---------------------------------------------------------------------------

constexpr std::ptrdiff_t kUiBasicStateOffset = 0x1378;
constexpr std::ptrdiff_t kGraphViewOffset = 0x18;
constexpr std::ptrdiff_t kGraphViewSelectionOffset = 0x20;  // map inside the view
constexpr std::uint64_t kSelectionItemNode = 1;
constexpr std::size_t kMaximumSelection = 256;

struct SelectionItem {
    void* object;
    std::uint64_t kind;
};

struct SelectionSlice {
    SelectionItem* data;
    std::int64_t count;
};

using SetSelectionFunction = void (*)(void*, const SelectionSlice*, bool, void*);
constexpr unsigned char kSetSelectionPattern[] = {
    0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x53, 0x48, 0x83,
    0xEC, 0x50, 0x4C, 0x89, 0xCE, 0x48, 0x89, 0xCF, 0x4C, 0x8B, 0x3A, 0x4C, 0x8B,
    0x62, 0x08, 0x45, 0x84, 0xC0, 0x74, 0x09, 0x48, 0x8D, 0x4F, 0x20, 0xE8,
};
constexpr char kSetSelectionMask[] = "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx";

unsigned char* FindGraphViewState(const ModuleView& module) noexcept {
    auto** app_state_slot = FindAppStateSlot(module);
    auto** project_slot = FindProjectSlot(module);
    if (app_state_slot == nullptr || project_slot == nullptr ||
        !IsMapped(*app_state_slot, kUiContextOffset + sizeof(void*), false) ||
        !IsMapped(*project_slot, sizeof(void*), false)) {
        return nullptr;
    }
    auto* ui = *reinterpret_cast<unsigned char**>(
        static_cast<unsigned char*>(*app_state_slot) + kUiContextOffset);
    void* graph = *reinterpret_cast<void**>(*project_slot);
    if (!IsMapped(ui, kUiBasicStateOffset + sizeof(CommandSet), false) || graph == nullptr) {
        return nullptr;
    }
    const auto* map = reinterpret_cast<const CommandSet*>(ui + kUiBasicStateOffset);
    const auto exponent = map->encoded_table & 0x3F;
    if (map->encoded_table == 0 || exponent > 16) {
        return nullptr;
    }
    const std::size_t capacity = std::size_t{1} << exponent;
    auto* table = reinterpret_cast<unsigned char*>(map->encoded_table & ~std::uintptr_t{0x3F});
    // keys: u64 ids, values: 16 bytes ({state pointer, typeid}), then hashes.
    if (!IsMapped(table, capacity * (8 + 16 + 8), false)) {
        return nullptr;
    }
    const auto* values = table + capacity * 8;
    const auto* hashes = reinterpret_cast<const std::uint64_t*>(table + capacity * 24);
    for (std::size_t index = 0; index < capacity; ++index) {
        if (hashes[index] == 0) {
            continue;
        }
        auto* state = *reinterpret_cast<unsigned char* const*>(values + index * 16);
        if (IsMapped(state, kGraphViewOffset + kGraphViewSelectionOffset + sizeof(CommandSet), true) &&
            *reinterpret_cast<void* const*>(state) == graph) {
            return state;
        }
    }
    return nullptr;
}

std::int64_t GraphSelectionCount(const ModuleView& module) noexcept {
    auto* view_state = FindGraphViewState(module);
    if (view_state == nullptr) {
        return -1;
    }
    return reinterpret_cast<const CommandSet*>(
               view_state + kGraphViewOffset + kGraphViewSelectionOffset)
        ->count;
}

BridgeStatus SelectNodes(const ModuleView& module, const ParameterRequest& request, JsonWriter& json) noexcept {
    auto* set_selection = reinterpret_cast<SetSelectionFunction>(FindPattern(
        module.text, module.text_size, kSetSelectionPattern, kSetSelectionMask,
        sizeof(kSetSelectionPattern)));
    auto* view_state = FindGraphViewState(module);
    if (set_selection == nullptr || view_state == nullptr) {
        WriteError(json, "graph_view_unavailable", "open the node graph at least once");
        return BridgeStatus::kProfileMismatch;
    }
    static SelectionItem items[kMaximumSelection];
    std::int64_t count = 0;
    std::int64_t indices[kMaximumSelection]{};
    NodeRef first_node{};
    const char* cursor = request.value;
    while (*cursor != '\0') {
        while (*cursor == ',' || *cursor == ' ') {
            ++cursor;
        }
        if (*cursor == '\0') {
            break;
        }
        char* end = nullptr;
        const auto index = _strtoi64(cursor, &end, 10);
        NodeRef node{};
        if (end == cursor || count >= static_cast<std::int64_t>(kMaximumSelection) ||
            !ResolveNode(module, index, &node)) {
            WriteError(json, "node_not_found", cursor);
            return BridgeStatus::kInvalidParameter;
        }
        if (count == 0) {
            first_node = node;
        }
        items[count] = SelectionItem{node.node, kSelectionItemNode};
        indices[count] = index;
        ++count;
        cursor = end;
    }
    // Map growth uses the map's own allocator; the context only needs a valid
    // allocator, taken from a node (or the first node of the graph).
    if (first_node.node == nullptr && !ResolveNode(module, 0, &first_node)) {
        WriteError(json, "graph_empty");
        return BridgeStatus::kInvalidParameter;
    }
    SyntheticContext context{};
    if (!BuildNodeAllocatorContext(module, first_node, &context)) {
        WriteError(json, "allocator_unavailable");
        return BridgeStatus::kProfileMismatch;
    }
    const SelectionSlice slice{items, count};
    set_selection(view_state + kGraphViewOffset, &slice, true, &context);
    const auto* selection = reinterpret_cast<const CommandSet*>(
        view_state + kGraphViewOffset + kGraphViewSelectionOffset);
    json.Raw("{\"selection_count\":");
    json.Integer(selection->count);
    json.Raw(",\"selected\":[");
    for (std::int64_t index = 0; index < count; ++index) {
        NodeRef node{};
        json.Raw(index == 0 ? "{" : ",{");
        if (ResolveNode(module, indices[index], &node)) {
            WriteNodeSummary(json, indices[index], node);
        }
        json.Raw("}");
    }
    json.Raw("]}");
    return selection->count == count ? BridgeStatus::kConsumed : BridgeStatus::kNotConsumed;
}

ParameterRequest g_parameter_request{};

volatile unsigned char* FindTransportPlaying(const ModuleView& module) noexcept {
    auto* match = FindPattern(
        module.text,
        module.text_size,
        kTransportStatePattern,
        kTransportStateMask,
        sizeof(kTransportStatePattern));
    if (match == nullptr) {
        return nullptr;
    }
    std::int32_t displacement = 0;
    std::memcpy(&displacement, match + 3, sizeof(displacement));
    auto** slot = reinterpret_cast<unsigned char**>(match + 7 + displacement);
    if (!IsMapped(slot, sizeof(void*), false) || *slot == nullptr ||
        !IsMapped(*slot + kTransportPlayingOffset, 1, true)) {
        return nullptr;
    }
    return *slot + kTransportPlayingOffset;
}

bool IsTransportCommand(CommandId id) noexcept {
    return id == CommandId::kPlayTimeline || id == CommandId::kPauseTimeline;
}

// Play/pause are acknowledged only when the host's playing flag reaches the
// requested state; "pause" is a toggle in 1.2.0, so it is never sent while
// already paused.
bool TransportReached(CommandId id) noexcept {
    if (g_transport_playing == nullptr) {
        return false;
    }
    const auto playing = *g_transport_playing != 0;
    return id == CommandId::kPlayTimeline ? playing : !playing;
}

void RestoreMenuDetour() noexcept {
    if (g_menu_function != nullptr && g_menu_patch_bytes != 0) {
        DWORD previous = 0;
        if (VirtualProtect(
                g_menu_function,
                g_menu_patch_bytes,
                PAGE_EXECUTE_READWRITE,
                &previous)) {
            std::memcpy(g_menu_function, g_menu_original, g_menu_patch_bytes);
            FlushInstructionCache(GetCurrentProcess(), g_menu_function, g_menu_patch_bytes);
            DWORD ignored = 0;
            VirtualProtect(g_menu_function, g_menu_patch_bytes, previous, &ignored);
        }
    }
    g_menu_function = nullptr;
    g_menu_patch_bytes = 0;
    g_menu_ui_from_app_state = false;
    if (g_menu_trampoline != nullptr) {
        VirtualFree(reinterpret_cast<void*>(g_menu_trampoline), 0, MEM_RELEASE);
        g_menu_trampoline = nullptr;
    }
}

void CompleteMenuDispatch(BridgeStatus status) noexcept {
    const auto id = static_cast<CommandId>(InterlockedExchange(&g_menu_command_id, 0));
    const auto nonce = g_menu_nonce;
    RestoreMenuDetour();
    PublishBridgeStatus(id, nonce, status, static_cast<std::uint32_t>(g_menu_attempts));
    g_menu_nonce = 0;
    g_menu_command_data = nullptr;
    g_menu_command_size = 0;
    g_menu_deadline = 0;
    g_menu_attempts = 0;
    g_menu_window = nullptr;
    g_transport_playing = nullptr;
}

void EnsureMenuDispatchCanRun(std::uint64_t nonce) noexcept {
    if (nonce != 0 && nonce == g_menu_nonce && g_menu_window != nullptr) {
        InvalidateRect(g_menu_window, nullptr, FALSE);
    }
}

void CancelMenuDispatch(std::uint64_t nonce) noexcept {
    if (nonce != 0 && nonce == g_menu_nonce && g_menu_command_id != 0) {
        CompleteMenuDispatch(BridgeStatus::kNotConsumed);
    }
}

// Project timeline (project+0x40 current time in seconds; settings at +0x50
// hold loop_region, loop and frames_per_second).
constexpr std::ptrdiff_t kProjectTimeOffset = 0x40;
constexpr std::ptrdiff_t kProjectLoopRegionOffset = 0x50;
constexpr std::ptrdiff_t kProjectLoopOffset = 0x60;
constexpr std::ptrdiff_t kProjectFpsOffset = 0x68;

// play_timeline is confirmed only after playback survives a few frames: the
// Export tab's preview forces playing back off later in the same frame.
constexpr int kPlayVerifyFrames = 3;
int g_menu_verify_frames = 0;

// seek_frame: drive LiquiGen's own "reset" / "step-once" commands frame by
// frame until the timeline reaches the requested frame.
std::int64_t g_seek_target = -1;
bool g_seek_reset_pending = false;
const volatile double* g_seek_time = nullptr;
const volatile double* g_seek_fps = nullptr;
constexpr std::string_view kSeekResetCommand = "reset";
constexpr std::string_view kSeekStepCommand = "step-once";
const char* g_seek_reset_literal = nullptr;
const char* g_seek_step_literal = nullptr;

std::int64_t TimelineFrame(double time, double fps) noexcept {
    const auto scaled = time * fps;
    return static_cast<std::int64_t>(scaled < 0 ? scaled - 0.5 : scaled + 0.5);
}

void SeekFrameStep(
    CommandSet* command_set,
    MenuFunction original,
    void* ui_context,
    void* a2,
    void* a3,
    void* a4) noexcept {
    const double fps = *g_seek_fps;
    if (!(fps > 0.0 && fps < 1000.0) || !IsUsableCommandSet(command_set)) {
        original(ui_context, a2, a3, a4);
        CompleteMenuDispatch(BridgeStatus::kProfileMismatch);
        return;
    }
    if (!g_seek_reset_pending) {
        const auto frame = TimelineFrame(*g_seek_time, fps);
        if (frame == g_seek_target) {
            original(ui_context, a2, a3, a4);
            CompleteMenuDispatch(BridgeStatus::kConsumed);
            return;
        }
        if (frame > g_seek_target) {
            g_seek_reset_pending = true;
        }
    }
    // Literals are not NUL-terminated in general ("reset" may sit inside a
    // longer string), so pass the exact command lengths.
    if (g_seek_reset_pending) {
        InsertCommand(command_set, g_seek_reset_literal, kSeekResetCommand.size());
    } else {
        InsertCommand(command_set, g_seek_step_literal, kSeekStepCommand.size());
    }
    original(ui_context, a2, a3, a4);
    if (g_seek_reset_pending && TimelineFrame(*g_seek_time, fps) == 0) {
        g_seek_reset_pending = false;
    }
    ++g_menu_attempts;
}

void MenuDispatchHook(void* ui_context, void* a2, void* a3, void* a4) noexcept {
    const auto original = g_menu_trampoline;
    const auto id = static_cast<CommandId>(g_menu_command_id);
    if (original == nullptr || id == CommandId::kInvalid) {
        if (original != nullptr) {
            original(ui_context, a2, a3, a4);
        }
        return;
    }
    if (g_menu_verify_frames > 0) {
        original(ui_context, a2, a3, a4);
        if (!TransportReached(id)) {
            CompleteMenuDispatch(BridgeStatus::kNotConsumed);
        } else if (--g_menu_verify_frames == 0) {
            CompleteMenuDispatch(BridgeStatus::kConsumed);
        }
        return;
    }
    auto* ui_bytes = static_cast<unsigned char*>(ui_context);
    if (g_menu_ui_from_app_state) {
        ui_bytes = IsMapped(ui_bytes, kUiContextOffset + sizeof(void*), false)
                       ? *reinterpret_cast<unsigned char**>(ui_bytes + kUiContextOffset)
                       : nullptr;
    }
    auto* command_set = IsMapped(ui_bytes, kTriggeredCommandsOffset + sizeof(CommandSet), true)
                            ? reinterpret_cast<CommandSet*>(ui_bytes + kTriggeredCommandsOffset)
                            : nullptr;
    if (id == CommandId::kSeekFrame) {
        SeekFrameStep(command_set, original, ui_context, a2, a3, a4);
        return;
    }
    BridgeStatus status = BridgeStatus::kPending;
    bool inserted_now = false;
    if (!IsUsableCommandSet(command_set)) {
        status = BridgeStatus::kMapUnavailable;
    } else {
        const auto insertion = InsertCommand(command_set, g_menu_command_data, g_menu_command_size);
        if (insertion == InsertResult::kInserted) {
            inserted_now = true;
        } else if (insertion != InsertResult::kAlreadyPresent) {
            status = insertion == InsertResult::kFull ? BridgeStatus::kMapFull
                                                      : BridgeStatus::kMapUnavailable;
        }
    }

    original(ui_context, a2, a3, a4);

    if (status != BridgeStatus::kPending) {
        CompleteMenuDispatch(status);
        return;
    }
    const auto command = HostCommandName(id);
    const auto consumed = inserted_now && !ContainsCommand(command_set, command);
    if (consumed) {
        if (IsTransportCommand(id) && !TransportReached(id)) {
            CompleteMenuDispatch(BridgeStatus::kNotConsumed);
        } else if (id == CommandId::kPlayTimeline) {
            g_menu_verify_frames = kPlayVerifyFrames;  // confirm on later frames
        } else {
            CompleteMenuDispatch(BridgeStatus::kConsumed);
        }
        return;
    }
    if (inserted_now) {
        EraseCommand(command_set, command);
    }
    ++g_menu_attempts;
    if (g_menu_attempts >= 240 || GetTickCount64() >= g_menu_deadline) {
        CompleteMenuDispatch(BridgeStatus::kNotConsumed);
    }
}

BridgeStatus BeginMenuDispatch(
    const ModuleView& module,
    CommandId id,
    std::uint64_t nonce,
    HWND window,
    std::int64_t seek_target = -1) noexcept {
    if (InterlockedCompareExchange(&g_menu_command_id, static_cast<LONG>(id), 0) != 0) {
        return BridgeStatus::kAlreadyPending;
    }
    g_menu_verify_frames = 0;
    if (id == CommandId::kSeekFrame) {
        auto** project_slot = FindProjectSlot(module);
        g_seek_reset_literal = FindCommandLiteral(module, kSeekResetCommand);
        g_seek_step_literal = FindCommandLiteral(module, kSeekStepCommand);
        if (seek_target < 0 || project_slot == nullptr ||
            !IsMapped(*project_slot, kProjectFpsOffset + sizeof(double), false) ||
            g_seek_reset_literal == nullptr || g_seek_step_literal == nullptr) {
            InterlockedExchange(&g_menu_command_id, 0);
            return seek_target < 0 ? BridgeStatus::kInvalidParameter : BridgeStatus::kProfileMismatch;
        }
        g_seek_time = reinterpret_cast<const volatile double*>(*project_slot + kProjectTimeOffset);
        g_seek_fps = reinterpret_cast<const volatile double*>(*project_slot + kProjectFpsOffset);
        g_seek_target = seek_target;
        g_seek_reset_pending = false;
    }
    const auto fail = [](BridgeStatus status) noexcept {
        InterlockedExchange(&g_menu_command_id, 0);
        g_transport_playing = nullptr;
        return status;
    };
    const bool frame_target = UsesFrameDispatch(id);
    auto* target = frame_target
                       ? FindPattern(
                             module.text,
                             module.text_size,
                             kProjectFramePattern,
                             kProjectFrameMask,
                             sizeof(kProjectFramePattern))
                       : FindPattern(
                             module.text,
                             module.text_size,
                             kMenuFunctionPattern,
                             kMenuFunctionMask,
                             sizeof(kMenuFunctionPattern));
    const auto patch_bytes = frame_target ? kProjectFramePatchBytes : kMenuFunctionPatchBytes;
    const auto command = HostCommandName(id);
    const auto* literal =
        id == CommandId::kSeekFrame ? g_seek_step_literal : FindCommandLiteral(module, command);
    auto* command_set = FindTriggeredCommandSet(module);
    if (target == nullptr || literal == nullptr || command_set == nullptr ||
        patch_bytes > kMaximumDispatchPatchBytes) {
        return fail(BridgeStatus::kProfileMismatch);
    }
    // open_project_path patches the same frame callback.
    if (frame_target && g_project_command_id != 0) {
        return fail(BridgeStatus::kAlreadyPending);
    }
    if (IsTransportCommand(id)) {
        g_transport_playing = FindTransportPlaying(module);
        if (g_transport_playing == nullptr) {
            return fail(BridgeStatus::kProfileMismatch);
        }
        if (TransportReached(id)) {
            // Already in the requested state; sending the "pause" toggle now
            // would start playback instead.
            InterlockedExchange(&g_menu_command_id, 0);
            g_transport_playing = nullptr;
            return BridgeStatus::kConsumed;
        }
    }
    if (ContainsCommand(command_set, command)) {
        return fail(BridgeStatus::kAlreadyPending);
    }
    HMODULE pinned = nullptr;
    if (!GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
            reinterpret_cast<LPCWSTR>(&MenuDispatchHook),
            &pinned)) {
        return fail(BridgeStatus::kInternalError);
    }
    auto* trampoline = static_cast<unsigned char*>(VirtualAlloc(
        nullptr,
        patch_bytes + 12,
        MEM_COMMIT | MEM_RESERVE,
        PAGE_EXECUTE_READWRITE));
    if (trampoline == nullptr) {
        return fail(BridgeStatus::kInternalError);
    }
    std::memcpy(g_menu_original, target, patch_bytes);
    std::memcpy(trampoline, g_menu_original, patch_bytes);
    auto* cursor = trampoline + patch_bytes;
    cursor[0] = 0x48;
    cursor[1] = 0xB8;
    const auto continuation = reinterpret_cast<std::uintptr_t>(target + patch_bytes);
    std::memcpy(cursor + 2, &continuation, sizeof(continuation));
    cursor[10] = 0xFF;
    cursor[11] = 0xE0;
    g_menu_trampoline = reinterpret_cast<MenuFunction>(trampoline);
    g_menu_function = target;
    g_menu_patch_bytes = patch_bytes;
    g_menu_ui_from_app_state = frame_target;
    g_menu_window = window;
    g_menu_nonce = nonce;
    g_menu_command_data = literal;
    g_menu_command_size = command.size();
    // Seeking advances one simulated frame per step; allow time proportional
    // to the distance (bounded by the client's own timeout).
    g_menu_deadline = GetTickCount64() +
                      (id == CommandId::kSeekFrame
                           ? (std::min)(static_cast<ULONGLONG>(60000),
                                        kGraphDispatchDeadlineMs +
                                            static_cast<ULONGLONG>(seek_target) * 500ULL)
                           : kGraphDispatchDeadlineMs);
    g_menu_attempts = 0;

    unsigned char patch[kMaximumDispatchPatchBytes]{};
    std::memset(patch, 0x90, sizeof(patch));
    patch[0] = 0x48;
    patch[1] = 0xB8;
    const auto hook = reinterpret_cast<std::uintptr_t>(&MenuDispatchHook);
    std::memcpy(patch + 2, &hook, sizeof(hook));
    patch[10] = 0xFF;
    patch[11] = 0xE0;
    DWORD previous = 0;
    if (!VirtualProtect(target, patch_bytes, PAGE_EXECUTE_READWRITE, &previous)) {
        g_menu_function = nullptr;
        RestoreMenuDetour();
        return fail(BridgeStatus::kInternalError);
    }
    std::memcpy(target, patch, patch_bytes);
    FlushInstructionCache(GetCurrentProcess(), target, patch_bytes);
    DWORD ignored = 0;
    VirtualProtect(target, patch_bytes, previous, &ignored);
    InvalidateRect(window, nullptr, FALSE);
    return BridgeStatus::kPending;
}

// ---------------------------------------------------------------------------
// Live state snapshot (read-only, message loop)
// ---------------------------------------------------------------------------

constexpr std::ptrdiff_t kProjectPathOffset = 0x28;
constexpr std::ptrdiff_t kNodeExportProgressOffset = 0x180;  // Node.export_progress (f64)

volatile char* FindHomeStateByte(const ModuleView& module) noexcept {
    auto* match = FindPattern(
        module.text,
        module.text_size,
        kProjectPaletteStatePattern,
        kProjectPaletteStateMask,
        sizeof(kProjectPaletteStatePattern));
    if (match == nullptr) {
        return nullptr;
    }
    std::int32_t compare_displacement = 0;
    std::int32_t store_displacement = 0;
    std::memcpy(&compare_displacement, match + 6, sizeof(compare_displacement));
    std::memcpy(&store_displacement, match + 14, sizeof(store_displacement));
    auto* compare_target = match + 11 + compare_displacement;
    auto* store_target = match + 18 + store_displacement;
    return compare_target == store_target && IsMapped(compare_target, 1, false)
               ? reinterpret_cast<volatile char*>(compare_target)
               : nullptr;
}

BridgeStatus GetLiveState(const ModuleView& module, JsonWriter& json) noexcept {
    json.Raw("{\"playing\":");
    const auto* playing = FindTransportPlaying(module);
    json.Raw(playing == nullptr ? "null" : (*playing != 0 ? "true" : "false"));
    json.Raw(",\"layout\":");
    const auto* layout = FindGraphLayoutSlot(module);
    if (layout != nullptr) {
        json.Integer(*layout);
        static const char* const kLayoutNames[] = {
            "default", "fullscreen_graph", "fullscreen_2", "fullscreen_3", "fullscreen_4"};
        json.Raw(",\"layout_name\":");
        json.String(*layout >= 0 && *layout <= 4 ? kLayoutNames[*layout] : "unknown");
    } else {
        json.Raw("null");
    }
    json.Raw(",\"home_screen\":");
    const auto* home = FindHomeStateByte(module);
    json.Raw(home == nullptr ? "null" : (*home != 0 ? "true" : "false"));
    json.Raw(",\"project\":");
    auto** project_slot = FindProjectSlot(module);
    const bool project_ok =
        project_slot != nullptr && IsMapped(*project_slot, kProjectFpsOffset + sizeof(double), false);
    if (project_ok) {
        json.Raw("{\"path\":");
        WriteOdinString(json, reinterpret_cast<const OdinString*>(*project_slot + kProjectPathOffset));
        json.Raw(",\"read_only\":");
        json.Raw((*project_slot)[kProjectReadOnlyOffset] != 0 ? "true" : "false");
        json.Raw("}");
    } else {
        json.Raw("null");
    }
    json.Raw(",\"timeline\":");
    if (project_ok) {
        const auto* project = *project_slot;
        const auto time = *reinterpret_cast<const double*>(project + kProjectTimeOffset);
        const auto fps = *reinterpret_cast<const double*>(project + kProjectFpsOffset);
        const auto* loop_region = reinterpret_cast<const double*>(project + kProjectLoopRegionOffset);
        json.Raw("{\"time\":");
        json.Real(time);
        json.Raw(",\"frame\":");
        if (fps > 0.0 && fps < 1000.0) {
            json.Integer(TimelineFrame(time, fps));
        } else {
            json.Raw("null");
        }
        json.Raw(",\"fps\":");
        json.Real(fps);
        json.Raw(",\"loop_region\":[");
        json.Real(loop_region[0]);
        json.Raw(",");
        json.Real(loop_region[1]);
        json.Raw("],\"loop\":");
        json.Raw(project[kProjectLoopOffset] != 0 ? "true" : "false");
        json.Raw("}");
    } else {
        json.Raw("null");
    }
    unsigned char** nodes = nullptr;
    std::int64_t count = 0;
    const bool graph = GetGraphNodes(module, &nodes, &count);
    json.Raw(",\"node_count\":");
    if (graph) {
        json.Integer(count);
    } else {
        json.Raw("null");
    }
    json.Raw(",\"export_nodes\":[");
    bool first = true;
    for (std::int64_t index = 0; graph && index < count; ++index) {
        NodeRef node{};
        if (!ResolveNode(module, index, &node)) {
            continue;
        }
        const auto* info = *reinterpret_cast<unsigned char* const*>(node.node + kNodeInfoOffset);
        if (!IsMapped(info, kGraphItemActiveOffset + 1, false) || info[kGraphItemActiveOffset] == 0) {
            continue;
        }
        json.Raw(first ? "{" : ",{");
        first = false;
        WriteNodeSummary(json, index, node);
        json.Raw(",\"export_progress\":");
        json.Real(*reinterpret_cast<const double*>(node.node + kNodeExportProgressOffset));
        unsigned char* field = nullptr;
        const unsigned char* field_type = nullptr;
        if (ResolveField(node.struct_type, node.node, "directory", &field, &field_type) &&
            KindOf(field_type) == FieldKind::kString) {
            json.Raw(",\"directory\":");
            WriteOdinString(json, reinterpret_cast<const OdinString*>(field));
        }
        json.Raw("}");
    }
    json.Raw("]}");
    return BridgeStatus::kConsumed;
}

// ---------------------------------------------------------------------------
// In-app dialogs (jui dialog_box)
//
// Every LiquiGen message box ("read-only", "Cannot Export", "Could not save",
// ...) goes through one global dialog state drawn each frame by
// dialog_draw(ui, &state, context). The detour runs right after that call and
// repeats its own push_id/lookup/pop_id sequence to find the "###dialog"
// popup window, so the id scope matches exactly. Closing sets window.open = 0,
// which is how jui closes popups; pressing a button also invokes the dialog's
// callback(user_data, button_index, context) exactly like a click.
// ---------------------------------------------------------------------------

// frame callback: mov rcx, [rbx+0x18]; lea rdx, [rip+state]; mov r8, rsi; call dialog_draw
constexpr unsigned char kDialogDrawCallPattern[] = {
    0x48, 0x8B, 0x4B, 0x18, 0x48, 0x8D, 0x15, 0x00, 0x00, 0x00, 0x00,
    0x49, 0x89, 0xF0, 0xE8, 0x00, 0x00, 0x00, 0x00,
};
constexpr char kDialogDrawCallMask[] = "xxxxxxx????xxxx????";
// push rsi/rdi/rbx; sub rsp, 0x90; mov rsi, r8
constexpr unsigned char kDialogDrawPrologue[] = {
    0x56, 0x57, 0x53, 0x48, 0x81, 0xEC, 0x90, 0x00, 0x00, 0x00, 0x4C, 0x89, 0xC6,
};
constexpr std::size_t kDialogDrawPatchBytes = sizeof(kDialogDrawPrologue);
constexpr std::uint64_t kWindowFindOnlyFlag = 0x100000000000ULL;
constexpr std::ptrdiff_t kWindowOpenOffset = 0x3C;
constexpr std::ptrdiff_t kDialogTitleOffset = 0x08;
constexpr std::ptrdiff_t kDialogMessageOffset = 0x18;
constexpr std::ptrdiff_t kDialogDescriptionOffset = 0x28;
constexpr std::ptrdiff_t kDialogIdOffset = 0x38;
constexpr std::ptrdiff_t kDialogButtonsOffset = 0x48;
constexpr std::ptrdiff_t kDialogCallbackOffset = 0x58;
constexpr std::ptrdiff_t kDialogUserDataOffset = 0x60;

using DialogDrawFunction = std::uintptr_t (*)(void*, void*, void*);
using PushIdFunction = void (*)(void*, void*, const void*, void*);
using PopIdFunction = void (*)(void*, const void*, void*);
using WindowLookupFunction = unsigned char* (*)(void*, const OdinString*, std::uint64_t, void*);
using DialogCallback = void (*)(void*, std::uintptr_t, void*);

unsigned char* g_dialog_function = nullptr;
DialogDrawFunction g_dialog_trampoline = nullptr;
unsigned char g_dialog_original[kDialogDrawPatchBytes]{};
unsigned char* g_dialog_state = nullptr;
PushIdFunction g_dialog_push_id = nullptr;
PopIdFunction g_dialog_pop_id = nullptr;
WindowLookupFunction g_dialog_lookup = nullptr;
const void* g_dialog_push_location = nullptr;
const void* g_dialog_pop_location = nullptr;
const OdinString* g_dialog_window_id = nullptr;
volatile LONG g_dialog_command_id = 0;
std::uint64_t g_dialog_nonce = 0;
ULONGLONG g_dialog_deadline = 0;
HWND g_dialog_window = nullptr;
char g_dialog_button[256]{};
std::size_t g_dialog_button_size = 0;
char g_dialog_response[16 * 1024]{};

unsigned char* RelativeTarget(unsigned char* instruction, std::size_t length) noexcept {
    std::int32_t displacement = 0;
    std::memcpy(&displacement, instruction + length - 4, sizeof(displacement));
    return instruction + length + displacement;
}

bool BytesAt(const unsigned char* address, std::initializer_list<unsigned char> bytes) noexcept {
    std::size_t index = 0;
    for (const auto value : bytes) {
        if (address[index++] != value) {
            return false;
        }
    }
    return true;
}

// Resolves the dialog draw function, its state and the helpers it calls.
bool ResolveDialogProfile(const ModuleView& module) noexcept {
    auto* call_site = FindPattern(
        module.text,
        module.text_size,
        kDialogDrawCallPattern,
        kDialogDrawCallMask,
        sizeof(kDialogDrawCallPattern));
    if (call_site == nullptr) {
        return false;
    }
    auto* state = RelativeTarget(call_site + 4, 7);
    auto* draw = RelativeTarget(call_site + 14, 5);
    if (draw < module.text || draw + 0x130 > module.text + module.text_size ||
        std::memcmp(draw, kDialogDrawPrologue, sizeof(kDialogDrawPrologue)) != 0 ||
        !BytesAt(draw + 0x13, {0x4C, 0x8D, 0x05}) || !BytesAt(draw + 0x1A, {0x49, 0x89, 0xF1}) ||
        draw[0x1D] != 0xE8 || !BytesAt(draw + 0xF0, {0x48, 0x8D, 0x15}) ||
        !BytesAt(draw + 0xF7, {0x49, 0xB8}) || draw[0x107] != 0xE8 ||
        !BytesAt(draw + 0x11C, {0x48, 0x8D, 0x15}) || draw[0x129] != 0xE8 ||
        !IsMapped(state, kDialogUserDataOffset + sizeof(void*), true)) {
        return false;
    }
    std::uint64_t flags = 0;
    std::memcpy(&flags, draw + 0xF9, sizeof(flags));
    auto* window_id = reinterpret_cast<const OdinString*>(RelativeTarget(draw + 0xF0, 7));
    if (flags != kWindowFindOnlyFlag || !IsReadableString(window_id, 64)) {
        return false;
    }
    g_dialog_function = draw;
    g_dialog_state = state;
    g_dialog_push_location = RelativeTarget(draw + 0x13, 7);
    g_dialog_push_id = reinterpret_cast<PushIdFunction>(RelativeTarget(draw + 0x1D, 5));
    g_dialog_window_id = window_id;
    g_dialog_lookup = reinterpret_cast<WindowLookupFunction>(RelativeTarget(draw + 0x107, 5));
    g_dialog_pop_location = RelativeTarget(draw + 0x11C, 7);
    g_dialog_pop_id = reinterpret_cast<PopIdFunction>(RelativeTarget(draw + 0x129, 5));
    return true;
}

void RestoreDialogDetour() noexcept {
    if (g_dialog_function != nullptr && g_dialog_trampoline != nullptr) {
        DWORD previous = 0;
        if (VirtualProtect(g_dialog_function, kDialogDrawPatchBytes, PAGE_EXECUTE_READWRITE, &previous)) {
            std::memcpy(g_dialog_function, g_dialog_original, kDialogDrawPatchBytes);
            FlushInstructionCache(GetCurrentProcess(), g_dialog_function, kDialogDrawPatchBytes);
            DWORD ignored = 0;
            VirtualProtect(g_dialog_function, kDialogDrawPatchBytes, previous, &ignored);
        }
    }
    if (g_dialog_trampoline != nullptr) {
        VirtualFree(reinterpret_cast<void*>(g_dialog_trampoline), 0, MEM_RELEASE);
        g_dialog_trampoline = nullptr;
    }
}

void CompleteDialog(BridgeStatus status, std::size_t response_size) noexcept {
    const auto id = static_cast<CommandId>(InterlockedExchange(&g_dialog_command_id, 0));
    const auto nonce = g_dialog_nonce;
    RestoreDialogDetour();
    PublishBridgeStatus(
        id, nonce, status, 0, 0, 0,
        response_size != 0 ? g_dialog_response : nullptr, response_size);
    g_dialog_nonce = 0;
    g_dialog_deadline = 0;
    g_dialog_window = nullptr;
}

void CancelDialog(std::uint64_t nonce) noexcept {
    if (nonce != 0 && nonce == g_dialog_nonce && g_dialog_command_id != 0) {
        CompleteDialog(BridgeStatus::kNotConsumed, 0);
    }
}

std::uintptr_t DialogDrawHook(void* ui, void* state, void* context) noexcept {
    const auto original = g_dialog_trampoline;
    if (original == nullptr) {
        return 0;
    }
    const auto result = original(ui, state, context);
    const auto id = static_cast<CommandId>(g_dialog_command_id);
    if ((id != CommandId::kGetDialog && id != CommandId::kDismissDialog) ||
        state != g_dialog_state) {
        return result;
    }
    // Same id scope and lookup as dialog_draw's own "is it still open" check.
    g_dialog_push_id(ui, state, g_dialog_push_location, context);
    auto* window = g_dialog_lookup(ui, g_dialog_window_id, kWindowFindOnlyFlag, context);
    g_dialog_pop_id(ui, g_dialog_pop_location, context);
    const bool open = window != nullptr && IsMapped(window + kWindowOpenOffset, 1, true) &&
                      window[kWindowOpenOffset] != 0;

    auto* dialog = static_cast<unsigned char*>(state);
    JsonWriter json(g_dialog_response, sizeof(g_dialog_response));
    json.Raw("{\"open\":");
    json.Raw(open ? "true" : "false");
    json.Raw(",\"title\":");
    WriteOdinString(json, reinterpret_cast<const OdinString*>(dialog + kDialogTitleOffset));
    json.Raw(",\"message\":");
    WriteOdinString(json, reinterpret_cast<const OdinString*>(dialog + kDialogMessageOffset));
    json.Raw(",\"description\":");
    WriteOdinString(json, reinterpret_cast<const OdinString*>(dialog + kDialogDescriptionOffset));
    json.Raw(",\"id\":");
    WriteOdinString(json, reinterpret_cast<const OdinString*>(dialog + kDialogIdOffset));
    json.Raw(",\"buttons\":[");
    const auto* buttons = *reinterpret_cast<const OdinString* const*>(dialog + kDialogButtonsOffset);
    const auto button_count = *reinterpret_cast<const std::int64_t*>(dialog + kDialogButtonsOffset + 8);
    const bool buttons_ok = button_count >= 0 && button_count <= 16 &&
                            (button_count == 0 ||
                             IsMapped(buttons, static_cast<std::size_t>(button_count) * sizeof(OdinString), false));
    for (std::int64_t index = 0; buttons_ok && index < button_count; ++index) {
        if (index != 0) {
            json.Raw(",");
        }
        WriteOdinString(json, &buttons[index]);
    }
    json.Raw("]");

    BridgeStatus status = BridgeStatus::kConsumed;
    if (id == CommandId::kDismissDialog) {
        json.Raw(",\"pressed\":");
        if (!open) {
            json.Raw("null,\"error\":\"no_dialog_open\"");
            status = BridgeStatus::kNotConsumed;
        } else {
            std::int64_t pressed = -1;
            const std::string_view wanted(g_dialog_button, g_dialog_button_size);
            if (!wanted.empty()) {
                for (std::int64_t index = 0; buttons_ok && index < button_count; ++index) {
                    if (IsReadableString(&buttons[index], 256) &&
                        EqualsIgnoreCase(
                            std::string_view(buttons[index].data, static_cast<std::size_t>(buttons[index].size)),
                            wanted)) {
                        pressed = index;
                        break;
                    }
                }
            }
            if (!wanted.empty() && pressed < 0) {
                json.Raw("null,\"error\":\"button_not_found\"");
                status = BridgeStatus::kInvalidParameter;
            } else {
                window[kWindowOpenOffset] = 0;  // jui close_popup
                if (pressed >= 0) {
                    WriteOdinString(json, &buttons[pressed]);
                    auto callback = *reinterpret_cast<DialogCallback*>(dialog + kDialogCallbackOffset);
                    auto* user_data = *reinterpret_cast<void**>(dialog + kDialogUserDataOffset);
                    if (callback != nullptr) {
                        callback(user_data, static_cast<std::uintptr_t>(pressed), context);
                    }
                } else {
                    json.Raw("null");
                }
            }
        }
    }
    json.Raw("}");
    CompleteDialog(status, json.Overflowed() ? 0 : json.Size());
    return result;
}

BridgeStatus BeginDialogOperation(
    const ModuleView& module,
    CommandId id,
    std::uint64_t nonce,
    HWND window,
    const char* button,
    std::size_t button_size) noexcept {
    if (button_size >= sizeof(g_dialog_button)) {
        return BridgeStatus::kInvalidParameter;
    }
    if (InterlockedCompareExchange(&g_dialog_command_id, static_cast<LONG>(id), 0) != 0) {
        return BridgeStatus::kAlreadyPending;
    }
    if (!ResolveDialogProfile(module)) {
        InterlockedExchange(&g_dialog_command_id, 0);
        return BridgeStatus::kProfileMismatch;
    }
    HMODULE pinned = nullptr;
    if (!GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
            reinterpret_cast<LPCWSTR>(&DialogDrawHook),
            &pinned)) {
        InterlockedExchange(&g_dialog_command_id, 0);
        return BridgeStatus::kInternalError;
    }
    auto* trampoline = static_cast<unsigned char*>(VirtualAlloc(
        nullptr, kDialogDrawPatchBytes + 12, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (trampoline == nullptr) {
        InterlockedExchange(&g_dialog_command_id, 0);
        return BridgeStatus::kInternalError;
    }
    if (button_size != 0) {
        std::memcpy(g_dialog_button, button, button_size);
    }
    g_dialog_button[button_size] = '\0';
    g_dialog_button_size = button_size;
    std::memcpy(g_dialog_original, g_dialog_function, kDialogDrawPatchBytes);
    std::memcpy(trampoline, g_dialog_original, kDialogDrawPatchBytes);
    auto* cursor = trampoline + kDialogDrawPatchBytes;
    cursor[0] = 0x48;
    cursor[1] = 0xB8;
    const auto continuation = reinterpret_cast<std::uintptr_t>(g_dialog_function + kDialogDrawPatchBytes);
    std::memcpy(cursor + 2, &continuation, sizeof(continuation));
    cursor[10] = 0xFF;
    cursor[11] = 0xE0;
    g_dialog_trampoline = reinterpret_cast<DialogDrawFunction>(trampoline);
    g_dialog_nonce = nonce;
    g_dialog_window = window;
    g_dialog_deadline = GetTickCount64() + kGraphDispatchDeadlineMs;

    unsigned char patch[kDialogDrawPatchBytes]{};
    std::memset(patch, 0x90, sizeof(patch));
    patch[0] = 0x48;
    patch[1] = 0xB8;
    const auto hook = reinterpret_cast<std::uintptr_t>(&DialogDrawHook);
    std::memcpy(patch + 2, &hook, sizeof(hook));
    patch[10] = 0xFF;
    patch[11] = 0xE0;
    DWORD previous = 0;
    if (!VirtualProtect(g_dialog_function, kDialogDrawPatchBytes, PAGE_EXECUTE_READWRITE, &previous)) {
        VirtualFree(trampoline, 0, MEM_RELEASE);
        g_dialog_trampoline = nullptr;
        InterlockedExchange(&g_dialog_command_id, 0);
        return BridgeStatus::kInternalError;
    }
    std::memcpy(g_dialog_function, patch, sizeof(patch));
    FlushInstructionCache(GetCurrentProcess(), g_dialog_function, sizeof(patch));
    DWORD ignored = 0;
    VirtualProtect(g_dialog_function, kDialogDrawPatchBytes, previous, &ignored);
    InvalidateRect(window, nullptr, FALSE);
    return BridgeStatus::kPending;
}

// ---------------------------------------------------------------------------
// Profile self-test (read-only): resolves every signature, slot and literal
// the bridge depends on, so a LiquiGen update shows exactly what moved.
// ---------------------------------------------------------------------------

BridgeStatus Probe(const ModuleView& module, JsonWriter& json) noexcept {
    bool all = true;
    bool first = true;
    const auto check = [&](const char* name, bool ok) noexcept {
        json.Raw(first ? "\"" : ",\"");
        first = false;
        json.Raw(name);
        json.Raw(ok ? "\":true" : "\":false");
        all = all && ok;
    };
    json.Raw("{\"profile\":\"liquigen-1.2.0\",\"checks\":{");
    auto* graph_consumer = FindPattern(
        module.text, module.text_size, kGraphConsumerPattern, kGraphConsumerMask,
        sizeof(kGraphConsumerPattern));
    check("app_state_slot", FindAppStateSlot(module) != nullptr);
    check("triggered_command_set", FindTriggeredCommandSet(module) != nullptr);
    check("graph_consumer", graph_consumer != nullptr);
    check("graph_command_guard",
          graph_consumer != nullptr && FindGraphCommandGuard(module, graph_consumer) != nullptr);
    check("graph_layout_slot", FindGraphLayoutSlot(module) != nullptr);
    check("menu_function", FindPattern(module.text, module.text_size, kMenuFunctionPattern,
                                       kMenuFunctionMask, sizeof(kMenuFunctionPattern)) != nullptr);
    check("frame_function", FindPattern(module.text, module.text_size, kProjectFramePattern,
                                        kProjectFrameMask, sizeof(kProjectFramePattern)) != nullptr);
    check("project_loader", FindPattern(module.text, module.text_size, kProjectLoaderPattern,
                                        kProjectLoaderMask, sizeof(kProjectLoaderPattern)) != nullptr);
    check("project_saver", FindPattern(module.text, module.text_size, kProjectSaverPattern,
                                       kProjectSaverMask, sizeof(kProjectSaverPattern)) != nullptr);
    check("home_state", FindHomeStateByte(module) != nullptr);
    check("project_slot", FindProjectSlot(module) != nullptr);
    check("transport_state", FindTransportPlaying(module) != nullptr);
    check("string_assign", FindPattern(module.text, module.text_size, kStringAssignPattern,
                                       kStringAssignMask, sizeof(kStringAssignPattern)) != nullptr);
    check("dialog_profile", ResolveDialogProfile(module));
    check("type_table", module.type_info != nullptr && module.type_info_size != 0);
    unsigned char** nodes = nullptr;
    std::int64_t count = 0;
    const bool graph = GetGraphNodes(module, &nodes, &count);
    check("project_graph", graph);
    NodeRef node{};
    check("node_rtti", graph && (count == 0 || ResolveNode(module, 0, &node)));
    json.Raw("},\"missing_literals\":[");
    bool first_literal = true;
    for (const auto& command : kCommands) {
        if (command.host_name.empty() || FindCommandLiteral(module, command.host_name) != nullptr) {
            continue;
        }
        json.Raw(first_literal ? "" : ",");
        first_literal = false;
        json.String(command.host_name.data(), command.host_name.size());
        all = false;
    }
    json.Raw("],\"ok\":");
    json.Raw(all ? "true" : "false");
    json.Raw("}");
    return all ? BridgeStatus::kConsumed : BridgeStatus::kProfileMismatch;
}

BridgeStatus Inject(CommandId id) noexcept {
    const auto command = HostCommandName(id);
    if (command.empty()) {
        return BridgeStatus::kUnknownCommand;
    }
    ModuleView module{};
    if (!GetLiquiGenModule(&module)) {
        return BridgeStatus::kInvalidTarget;
    }
    auto** app_state_slot = FindAppStateSlot(module);
    if (app_state_slot == nullptr) {
        return BridgeStatus::kProfileMismatch;
    }
    if (!IsMapped(app_state_slot, sizeof(void*), false) || *app_state_slot == nullptr ||
        !IsMapped(*app_state_slot, kUiContextOffset + sizeof(void*), false)) {
        return BridgeStatus::kProfileMismatch;
    }
    auto* app_state = reinterpret_cast<unsigned char*>(*app_state_slot);
    auto* ui_context = *reinterpret_cast<unsigned char**>(app_state + kUiContextOffset);
    if (!IsMapped(ui_context, kTriggeredCommandsOffset + sizeof(CommandSet), true)) {
        return BridgeStatus::kMapUnavailable;
    }
    auto* command_set = reinterpret_cast<CommandSet*>(ui_context + kTriggeredCommandsOffset);
    if (!IsUsableCommandSet(command_set)) {
        return BridgeStatus::kMapUnavailable;
    }
    const auto* stable_command = FindCommandLiteral(module, command);
    if (stable_command == nullptr) {
        return BridgeStatus::kProfileMismatch;
    }
    switch (InsertCommand(command_set, stable_command, command.size())) {
        case InsertResult::kInserted:
            return BridgeStatus::kInjected;
        case InsertResult::kAlreadyPresent:
            return BridgeStatus::kAlreadyPending;
        case InsertResult::kFull:
            return BridgeStatus::kMapFull;
        case InsertResult::kUnavailable:
            return BridgeStatus::kMapUnavailable;
        case InsertResult::kInvalid:
            return BridgeStatus::kInternalError;
    }
    return BridgeStatus::kInternalError;
}

void ProcessBridgeMessage(HWND window, CommandId id, std::uint64_t nonce) noexcept {
    wchar_t mapping_name[192]{};
    wchar_t event_name[192]{};
    MakeObjectName(mapping_name, ARRAYSIZE(mapping_name), GetCurrentProcessId(), nonce, L"state");
    MakeObjectName(event_name, ARRAYSIZE(event_name), GetCurrentProcessId(), nonce, L"event");
    const auto mapping = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, mapping_name);
    if (mapping == nullptr) {
        return;
    }
    auto* state = static_cast<SharedState*>(
        MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SharedState)));
    if (state == nullptr) {
        CloseHandle(mapping);
        return;
    }
    if (state->magic == kBridgeMagic && state->abi_version == kBridgeAbiVersion &&
        state->status == static_cast<LONG>(BridgeStatus::kPending) &&
        state->command_id == static_cast<std::uint32_t>(id)) {
        const bool read_only = id == CommandId::kListNodes || id == CommandId::kGetNodeParameters ||
                               id == CommandId::kGetLiveState || id == CommandId::kProbe;
        if (!IsParameterCommand(id) && IsIconic(window)) {
            InterlockedExchange(
                &state->status,
                static_cast<LONG>(BridgeStatus::kWindowMinimized));
        } else if (read_only) {
            // Read-only; runs here on the UI thread between frames.
            ParameterRequest request{};
            // list_nodes takes an optional subgraph path; get_node_parameters
            // a node path. Snapshot commands carry no request.
            const bool needs_request =
                id == CommandId::kGetNodeParameters || id == CommandId::kListNodes;
            const bool parsed = !needs_request ||
                                ParseParameterRequest(
                                    state->payload.data(), state->payload_size, &request);
            JsonWriter json(state->payload.data(), state->payload.size());
            ModuleView module{};
            BridgeStatus status = BridgeStatus::kInvalidTarget;
            if (!GetLiquiGenModule(&module)) {
                WriteError(json, "invalid_target");
            } else if (!parsed) {
                WriteError(json, "invalid_request");
                status = BridgeStatus::kInvalidParameter;
            } else if (id == CommandId::kListNodes) {
                status = ListNodes(module, request.node_path, json);
            } else if (id == CommandId::kGetLiveState) {
                status = GetLiveState(module, json);
            } else if (id == CommandId::kProbe) {
                status = Probe(module, json);
            } else {
                status = GetNodeParameters(module, request, json);
            }
            state->payload_size = json.Overflowed() ? 0 : static_cast<std::uint32_t>(json.Size());
            state->reserved = 0;
            InterlockedExchange(&state->status, static_cast<LONG>(status));
        } else if (id == CommandId::kSelectNodes) {
            ParameterRequest request{};
            const bool parsed = ParseParameterRequest(
                state->payload.data(), state->payload_size, &request);
            JsonWriter json(state->payload.data(), state->payload.size());
            ModuleView module{};
            BridgeStatus status = BridgeStatus::kInvalidTarget;
            if (!GetLiquiGenModule(&module)) {
                WriteError(json, "invalid_target");
            } else if (!parsed) {
                WriteError(json, "invalid_request");
                status = BridgeStatus::kInvalidParameter;
            } else {
                status = SelectNodes(module, request, json);
            }
            state->payload_size = json.Overflowed() ? 0 : static_cast<std::uint32_t>(json.Size());
            state->reserved = 0;
            InterlockedExchange(&state->status, static_cast<LONG>(status));
        } else if (id == CommandId::kSetNodeParameter) {
            // Runs here, on the UI thread between frames (no rendered frame or
            // visible window required). Node strings are owned by Odin's heap
            // allocator, recorded in every node's dynamic arrays; a context
            // carrying that allocator lets LiquiGen's own assign helper clone
            // the new value and free the old one exactly as the UI does.
            auto* request = &g_parameter_request;
            *request = ParameterRequest{};
            const bool parsed = ParseParameterRequest(
                state->payload.data(), state->payload_size, request);
            JsonWriter json(state->payload.data(), state->payload.size());
            ModuleView module{};
            BridgeStatus status = BridgeStatus::kInvalidTarget;
            NodeRef node{};
            if (!GetLiquiGenModule(&module)) {
                WriteError(json, "invalid_target");
            } else if (!parsed) {
                WriteError(json, "invalid_request");
                status = BridgeStatus::kInvalidParameter;
            } else if (!ResolveNodeByPath(module, request->node_path, &node)) {
                WriteError(json, "node_not_found");
                status = BridgeStatus::kInvalidParameter;
            } else {
                auto* assign = reinterpret_cast<StringAssignFunction>(FindPattern(
                    module.text,
                    module.text_size,
                    kStringAssignPattern,
                    kStringAssignMask,
                    sizeof(kStringAssignPattern)));
                // The context (allocator) is only used for string fields;
                // ApplyParameterWrite reports if a string needs one and none exists.
                SyntheticContext context{};
                const bool have_context = BuildNodeAllocatorContext(module, node, &context);
                status = ApplyParameterWrite(
                    module, *request, assign, have_context ? &context : nullptr, json);
            }
            state->payload_size = json.Overflowed() ? 0 : static_cast<std::uint32_t>(json.Size());
            state->reserved = 0;
            InterlockedExchange(&state->status, static_cast<LONG>(status));
        } else if (IsProjectPaletteStateCommand(id)) {
            ModuleView module{};
            const auto status = GetLiquiGenModule(&module)
                                    ? SetProjectPaletteState(module, id, window)
                                    : BridgeStatus::kInvalidTarget;
            state->reserved = status == BridgeStatus::kConsumed ? 1U : 0U;
            InterlockedExchange(&state->status, static_cast<LONG>(status));
        } else if (id == CommandId::kGetDialog || id == CommandId::kDismissDialog) {
            ModuleView module{};
            const auto button_size = id == CommandId::kDismissDialog ? state->payload_size : 0U;
            const auto status = GetLiquiGenModule(&module)
                                    ? BeginDialogOperation(
                                          module, id, nonce, window,
                                          state->payload.data(), button_size)
                                    : BridgeStatus::kInvalidTarget;
            if (status == BridgeStatus::kPending) {
                UnmapViewOfFile(state);
                CloseHandle(mapping);
                return;
            }
            state->payload_size = 0;
            InterlockedExchange(&state->status, static_cast<LONG>(status));
        } else if (id == CommandId::kProjectOpenPath || id == CommandId::kSaveProjectAs) {
            ModuleView module{};
            const auto status = GetLiquiGenModule(&module)
                                    ? BeginProjectOpen(
                                          module,
                                          id,
                                          nonce,
                                          window,
                                          state->payload.data(),
                                          state->payload_size)
                                    : BridgeStatus::kInvalidTarget;
            if (status == BridgeStatus::kPending) {
                UnmapViewOfFile(state);
                CloseHandle(mapping);
                return;
            }
            InterlockedExchange(&state->status, static_cast<LONG>(status));
        } else if (UsesMenuDispatch(id) || UsesFrameDispatch(id)) {
            std::int64_t seek_target = -1;
            if (id == CommandId::kSeekFrame && state->payload_size > 0 && state->payload_size < 24) {
                char digits[24]{};
                std::memcpy(digits, state->payload.data(), state->payload_size);
                char* end = nullptr;
                const auto parsed = _strtoi64(digits, &end, 10);
                if (end != digits && *end == '\0' && parsed >= 0 && parsed <= 1000000) {
                    seek_target = parsed;
                }
            }
            ModuleView module{};
            const auto status = GetLiquiGenModule(&module)
                                    ? BeginMenuDispatch(module, id, nonce, window, seek_target)
                                    : BridgeStatus::kInvalidTarget;
            if (status == BridgeStatus::kPending) {
                UnmapViewOfFile(state);
                CloseHandle(mapping);
                return;
            }
            state->reserved = 0;
            InterlockedExchange(&state->status, static_cast<LONG>(status));
        } else if (UsesGraphDispatch(id)) {
            ModuleView module{};
            const auto status = GetLiquiGenModule(&module)
                                    ? BeginGraphDispatch(module, id, nonce, window)
                                    : BridgeStatus::kInvalidTarget;
            if (status == BridgeStatus::kPending) {
                UnmapViewOfFile(state);
                CloseHandle(mapping);
                return;
            }
            InterlockedExchange(&state->status, static_cast<LONG>(status));
        } else {
            const auto status = Inject(id);
            InterlockedExchange(&state->status, static_cast<LONG>(status));
        }
    }
    const auto event = OpenEventW(EVENT_MODIFY_STATE, FALSE, event_name);
    if (event != nullptr) {
        SetEvent(event);
        CloseHandle(event);
    }
    UnmapViewOfFile(state);
    CloseHandle(mapping);
}

}  // namespace
}  // namespace liquigen::command_bridge

extern "C" __declspec(dllexport) LRESULT CALLBACK LiquiGenCommandHookProc(
    int code,
    WPARAM w_param,
    LPARAM l_param) {
    // A pending dispatch forces host state (fullscreen graph layout, focus
    // guard, triggered-command entries). Never leave that in place while the
    // window is minimized: roll back immediately instead of waiting out the
    // deadline.
    if (code >= 0 && liquigen::command_bridge::g_graph_command_id != 0) {
        if (liquigen::command_bridge::g_graph_window != nullptr &&
            IsIconic(liquigen::command_bridge::g_graph_window)) {
            liquigen::command_bridge::CompleteGraphDispatch(
                liquigen::command_bridge::BridgeStatus::kWindowMinimized);
        } else if (GetTickCount64() >= liquigen::command_bridge::g_graph_deadline) {
            liquigen::command_bridge::CompleteGraphDispatch(
                liquigen::command_bridge::BridgeStatus::kNotConsumed);
        }
    }
    if (code >= 0 && liquigen::command_bridge::g_dialog_command_id != 0) {
        if (liquigen::command_bridge::g_dialog_window != nullptr &&
            IsIconic(liquigen::command_bridge::g_dialog_window)) {
            liquigen::command_bridge::CompleteDialog(
                liquigen::command_bridge::BridgeStatus::kWindowMinimized, 0);
        } else if (GetTickCount64() >= liquigen::command_bridge::g_dialog_deadline) {
            liquigen::command_bridge::CompleteDialog(
                liquigen::command_bridge::BridgeStatus::kNotConsumed, 0);
        }
    }
    if (code >= 0 && liquigen::command_bridge::g_menu_command_id != 0) {
        if (liquigen::command_bridge::g_menu_window != nullptr &&
            IsIconic(liquigen::command_bridge::g_menu_window)) {
            liquigen::command_bridge::CompleteMenuDispatch(
                liquigen::command_bridge::BridgeStatus::kWindowMinimized);
        } else if (GetTickCount64() >= liquigen::command_bridge::g_menu_deadline) {
            liquigen::command_bridge::CompleteMenuDispatch(
                liquigen::command_bridge::BridgeStatus::kNotConsumed);
        }
    }
    if (code >= 0 && liquigen::command_bridge::g_project_command_id != 0) {
        if (liquigen::command_bridge::g_project_window != nullptr &&
            IsIconic(liquigen::command_bridge::g_project_window)) {
            liquigen::command_bridge::CompleteProjectOpen(
                liquigen::command_bridge::BridgeStatus::kWindowMinimized);
        } else if (GetTickCount64() >= liquigen::command_bridge::g_project_deadline) {
            liquigen::command_bridge::CompleteProjectOpen(
                liquigen::command_bridge::BridgeStatus::kNotConsumed);
        }
    }
    if (code >= 0 && w_param == PM_REMOVE && l_param != 0) {
        auto* message = reinterpret_cast<MSG*>(l_param);
        const auto bridge_message = RegisterWindowMessageW(
            liquigen::command_bridge::kMessageName);
        const auto wake_message = RegisterWindowMessageW(
            liquigen::command_bridge::kWakeMessageName);
        const auto cancel_message = RegisterWindowMessageW(
            liquigen::command_bridge::kCancelMessageName);
        if (bridge_message != 0 && message->message == bridge_message) {
            const auto id = static_cast<liquigen::command_bridge::CommandId>(message->wParam);
            const auto nonce = static_cast<std::uint64_t>(message->lParam);
            message->message = WM_NULL;
            liquigen::command_bridge::ProcessBridgeMessage(message->hwnd, id, nonce);
        } else if (wake_message != 0 && message->message == wake_message) {
            const auto nonce = static_cast<std::uint64_t>(message->lParam);
            message->message = WM_NULL;
            liquigen::command_bridge::EnsureGraphDispatchCanRun(nonce);
            liquigen::command_bridge::EnsureMenuDispatchCanRun(nonce);
            liquigen::command_bridge::EnsureProjectOpenCanRun(nonce);
        } else if (cancel_message != 0 && message->message == cancel_message) {
            const auto nonce = static_cast<std::uint64_t>(message->lParam);
            message->message = WM_NULL;
            liquigen::command_bridge::CancelGraphDispatch(nonce);
            liquigen::command_bridge::CancelMenuDispatch(nonce);
            liquigen::command_bridge::CancelDialog(nonce);
            liquigen::command_bridge::CancelProjectOpen(nonce);
        }
    }
    return CallNextHookEx(nullptr, code, w_param, l_param);
}
