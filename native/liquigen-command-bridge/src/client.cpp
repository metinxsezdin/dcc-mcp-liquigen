#include "bridge_contract.h"

#include <Windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>
#include <string_view>

namespace liquigen::command_bridge {
namespace {

using HookProcedure = LRESULT(CALLBACK*)(int, WPARAM, LPARAM);

struct Arguments {
    DWORD pid = 0;
    HWND hwnd = nullptr;
    CommandId command = CommandId::kInvalid;
    DWORD timeout_ms = 5000;
    std::wstring project_path;
    std::wstring node_path;  // "i" or "i/j/..." into subgraphs
    std::wstring field;
    std::wstring value;
    bool has_value = false;
};

// Node selector: digits separated by '/', e.g. "9" or "14/1" (subgraph child).
bool IsNodePath(std::wstring_view value) noexcept {
    if (value.empty() || value.size() > 48 || value.front() == L'/' || value.back() == L'/') {
        return false;
    }
    wchar_t previous = L'/';
    for (const wchar_t character : value) {
        const bool digit = character >= L'0' && character <= L'9';
        if (!digit && (character != L'/' || previous == L'/')) {
            return false;
        }
        previous = character;
    }
    return true;
}

bool ToUtf8(const std::wstring& text, std::string* result) noexcept {
    if (result == nullptr) {
        return false;
    }
    result->clear();
    if (text.empty()) {
        return true;
    }
    const auto size = WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()),
        nullptr, 0, nullptr, nullptr);
    if (size <= 0) {
        return false;
    }
    result->resize(static_cast<std::size_t>(size));
    return WideCharToMultiByte(
               CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()),
               result->data(), size, nullptr, nullptr) == size;
}

// "<node>\x1F<field>\x1F<value>" for parameter commands.
bool ParameterPayload(const Arguments& arguments, std::string* result) noexcept {
    std::string field;
    std::string value;
    if (!ToUtf8(arguments.field, &field) || !ToUtf8(arguments.value, &value)) {
        return false;
    }
    if (field.find(kFieldSeparator) != std::string::npos ||
        value.find(kFieldSeparator) != std::string::npos) {
        return false;
    }
    std::string node;
    if (!ToUtf8(arguments.node_path, &node)) {
        return false;
    }
    *result = node.empty() ? std::string("-1") : node;
    result->push_back(kFieldSeparator);
    result->append(field);
    result->push_back(kFieldSeparator);
    result->append(value);
    return result->size() < kMaximumPayloadBytes;
}

CommandId ParseCommand(std::wstring_view value) noexcept {
    for (const auto& command : kCommands) {
        std::wstring wide(command.semantic_name.begin(), command.semantic_name.end());
        if (value == wide) {
            return command.id;
        }
    }
    return CommandId::kInvalid;
}

bool ParseUnsigned(std::wstring_view value, unsigned long long* result) noexcept {
    if (value.empty() || result == nullptr) {
        return false;
    }
    wchar_t* end = nullptr;
    const std::wstring owned(value);
    const auto parsed = _wcstoui64(owned.c_str(), &end, 0);
    if (end == owned.c_str() || *end != L'\0') {
        return false;
    }
    *result = parsed;
    return true;
}

bool ParseArguments(int argc, wchar_t** argv, Arguments* result) noexcept {
    if (result == nullptr) {
        return false;
    }
    for (int index = 1; index < argc; ++index) {
        if (index + 1 >= argc) {
            return false;
        }
        const std::wstring_view option(argv[index]);
        const std::wstring_view value(argv[++index]);
        unsigned long long parsed = 0;
        if (option == L"--pid" && ParseUnsigned(value, &parsed) && parsed <= MAXDWORD) {
            result->pid = static_cast<DWORD>(parsed);
        } else if (option == L"--hwnd" && ParseUnsigned(value, &parsed)) {
            result->hwnd = reinterpret_cast<HWND>(static_cast<std::uintptr_t>(parsed));
        } else if (option == L"--command") {
            result->command = ParseCommand(value);
        } else if (option == L"--timeout-ms" && ParseUnsigned(value, &parsed) &&
                   parsed >= 100 && parsed <= 60000) {
            result->timeout_ms = static_cast<DWORD>(parsed);
        } else if (option == L"--project-path" && !value.empty()) {
            result->project_path = value;
        } else if (option == L"--node" && IsNodePath(value)) {
            result->node_path = value;
        } else if (option == L"--field" && !value.empty()) {
            result->field = value;
        } else if (option == L"--value") {
            result->value = value;
            result->has_value = true;
        } else {
            return false;
        }
    }
    const auto requires_path = result->command == CommandId::kProjectOpenPath ||
                               result->command == CommandId::kSaveProjectAs;
    if (result->command == CommandId::kSetNodeParameter &&
        (result->node_path.empty() || result->field.empty() || !result->has_value)) {
        return false;
    }
    if (result->command == CommandId::kGetNodeParameters && result->node_path.empty()) {
        return false;
    }
    return result->pid != 0 && result->hwnd != nullptr &&
           result->command != CommandId::kInvalid &&
           requires_path == !result->project_path.empty();
}

bool ProjectPathPayload(const std::wstring& path, std::string* result) noexcept {
    if (result == nullptr || path.empty()) {
        return false;
    }
    wchar_t resolved[32768]{};
    const auto length = GetFullPathNameW(path.c_str(), ARRAYSIZE(resolved), resolved, nullptr);
    if (length == 0 || length >= ARRAYSIZE(resolved)) {
        return false;
    }
    const auto attributes = GetFileAttributesW(resolved);
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return false;
    }
    const auto* extension = wcsrchr(resolved, L'.');
    if (extension == nullptr || _wcsicmp(extension, L".liquigen") != 0) {
        return false;
    }
    const auto utf8_size = WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, resolved, -1, nullptr, 0, nullptr, nullptr);
    if (utf8_size <= 1 || static_cast<std::size_t>(utf8_size) > kMaximumPayloadBytes) {
        return false;
    }
    result->resize(static_cast<std::size_t>(utf8_size));
    const auto converted = WideCharToMultiByte(
        CP_UTF8,
        WC_ERR_INVALID_CHARS,
        resolved,
        -1,
        result->data(),
        utf8_size,
        nullptr,
        nullptr);
    if (converted != utf8_size) {
        result->clear();
        return false;
    }
    result->resize(static_cast<std::size_t>(utf8_size - 1));
    return true;
}

// save_project_as target: absolute .liquigen path in an existing directory.
// An existing file is refused so a copy never silently replaces a project.
bool SaveProjectPayload(const std::wstring& path, std::string* result) noexcept {
    if (result == nullptr || path.empty()) {
        return false;
    }
    wchar_t resolved[32768]{};
    const auto length = GetFullPathNameW(path.c_str(), ARRAYSIZE(resolved), resolved, nullptr);
    if (length == 0 || length >= ARRAYSIZE(resolved)) {
        return false;
    }
    const auto* extension = wcsrchr(resolved, L'.');
    if (extension == nullptr || _wcsicmp(extension, L".liquigen") != 0 ||
        GetFileAttributesW(resolved) != INVALID_FILE_ATTRIBUTES) {
        return false;
    }
    std::wstring directory(resolved);
    const auto slash = directory.find_last_of(L"\\/");
    if (slash == std::wstring::npos) {
        return false;
    }
    directory.resize(slash);
    const auto attributes = GetFileAttributesW(directory.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        return false;
    }
    return ToUtf8(std::wstring(resolved), result) && !result->empty() &&
           result->size() < kMaximumPayloadBytes;
}

// LiquiGen pins the hook module for its lifetime, which would lock the build
// output. Load a content-addressed copy instead: rebuilding never collides
// with a pinned module, and a changed build is picked up without restarting
// LiquiGen (a different file name is a different module).
std::wstring ContentAddressedHook(const std::wstring& source) {
    const auto file = CreateFileW(
        source.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return source;
    }
    std::uint64_t hash = 0xCBF29CE484222325ULL;
    unsigned char buffer[64 * 1024];
    bool ok = true;
    for (;;) {
        DWORD read = 0;
        if (ReadFile(file, buffer, sizeof(buffer), &read, nullptr) == FALSE) {
            ok = false;
            break;
        }
        if (read == 0) {
            break;
        }
        for (DWORD index = 0; index < read; ++index) {
            hash = (hash ^ buffer[index]) * 0x100000001B3ULL;
        }
    }
    CloseHandle(file);
    wchar_t local_app_data[MAX_PATH]{};
    const auto length = GetEnvironmentVariableW(L"LOCALAPPDATA", local_app_data, MAX_PATH);
    if (!ok || length == 0 || length >= MAX_PATH) {
        return source;
    }
    std::wstring directory = std::wstring(local_app_data) + L"\\dcc-mcp-liquigen";
    CreateDirectoryW(directory.c_str(), nullptr);
    directory += L"\\hooks";
    CreateDirectoryW(directory.c_str(), nullptr);
    wchar_t name[64]{};
    swprintf_s(name, L"\\dcc_mcp_liquigen_command_hook-%016llx.dll",
               static_cast<unsigned long long>(hash));
    const auto target = directory + name;
    if (GetFileAttributesW(target.c_str()) == INVALID_FILE_ATTRIBUTES &&
        !CopyFileW(source.c_str(), target.c_str(), TRUE) &&
        GetFileAttributesW(target.c_str()) == INVALID_FILE_ATTRIBUTES) {
        return source;
    }
    return target;
}

std::wstring HookPath() {
    // Prefer an explicitly configured bridge path, while retaining the
    // installed-client sibling as the development/default fallback.
    wchar_t configured[32768]{};
    const auto configured_length = GetEnvironmentVariableW(
        L"DCC_MCP_LIQUIGEN_COMMAND_HOOK_DLL", configured, ARRAYSIZE(configured));
    if (configured_length > 0 && configured_length < ARRAYSIZE(configured)) {
        const auto attributes = GetFileAttributesW(configured);
        if (attributes != INVALID_FILE_ATTRIBUTES &&
            (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            return std::wstring(configured);
        }
        return {};
    }
    wchar_t path[32768]{};
    const auto length = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
    if (length == 0 || length >= ARRAYSIZE(path)) {
        return {};
    }
    wchar_t* slash = wcsrchr(path, L'\\');
    if (slash == nullptr) {
        return {};
    }
    *(slash + 1) = L'\0';
    return std::wstring(path) + L"dcc_mcp_liquigen_command_hook.dll";
}

bool IsLiquiGenProcess(DWORD pid) noexcept {
    const auto process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (process == nullptr) {
        return false;
    }
    wchar_t path[32768]{};
    DWORD length = ARRAYSIZE(path);
    const auto ok = QueryFullProcessImageNameW(process, 0, path, &length);
    CloseHandle(process);
    if (!ok) {
        return false;
    }
    const wchar_t* name = path;
    for (const wchar_t* cursor = path; *cursor != L'\0'; ++cursor) {
        if (*cursor == L'\\' || *cursor == L'/') {
            name = cursor + 1;
        }
    }
    return _wcsicmp(name, L"LiquiGen.exe") == 0;
}

const char* StatusName(BridgeStatus status) noexcept {
    switch (status) {
        case BridgeStatus::kInjected:
            return "injected";
        case BridgeStatus::kAlreadyPending:
            return "already_pending";
        case BridgeStatus::kConsumed:
            return "consumed";
        case BridgeStatus::kProfileMismatch:
            return "profile_mismatch";
        case BridgeStatus::kInvalidTarget:
            return "invalid_target";
        case BridgeStatus::kMapUnavailable:
            return "command_map_unavailable";
        case BridgeStatus::kMapFull:
            return "command_map_full";
        case BridgeStatus::kUnknownCommand:
            return "unknown_command";
        case BridgeStatus::kInternalError:
            return "internal_error";
        case BridgeStatus::kNotConsumed:
            return "not_consumed";
        case BridgeStatus::kWindowMinimized:
            return "window_minimized";
        case BridgeStatus::kInvalidParameter:
            return "invalid_parameter";
        case BridgeStatus::kPending:
            return "timeout";
        case BridgeStatus::kEmpty:
            return "empty";
    }
    return "unknown";
}

struct NativeDialogSearch {
    DWORD pid;
    int closed;
    std::string titles;
};

BOOL CALLBACK CloseNativeDialog(HWND window, LPARAM parameter) {
    auto* search = reinterpret_cast<NativeDialogSearch*>(parameter);
    DWORD owner = 0;
    GetWindowThreadProcessId(window, &owner);
    wchar_t class_name[64]{};
    if (owner != search->pid || !IsWindowVisible(window) ||
        GetClassNameW(window, class_name, ARRAYSIZE(class_name)) == 0 ||
        wcscmp(class_name, L"#32770") != 0) {
        return TRUE;
    }
    wchar_t title[256]{};
    GetWindowTextW(window, title, ARRAYSIZE(title));
    std::string utf8;
    ToUtf8(title, &utf8);
    std::string escaped;
    for (const char value : utf8) {
        if (value == '"' || value == '\\') {
            escaped.push_back('\\');
        }
        if (static_cast<unsigned char>(value) >= 0x20) {
            escaped.push_back(value);
        }
    }
    search->titles += (search->closed == 0 ? "\"" : ",\"") + escaped + "\"";
    // Same as pressing Cancel: the owner receives a cancelled result.
    PostMessageW(window, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0);
    ++search->closed;
    return TRUE;
}

int EmitFailure(const char* error, DWORD win32_error) noexcept {
    std::printf(
        "{\"success\":false,\"error\":\"%s\",\"win32_error\":%lu}\n",
        error,
        static_cast<unsigned long>(win32_error));
    return 1;
}

}  // namespace
}  // namespace liquigen::command_bridge

int wmain(int argc, wchar_t** argv) {
    using namespace liquigen::command_bridge;
    Arguments arguments{};
    if (!ParseArguments(argc, argv, &arguments)) {
        return EmitFailure("invalid_arguments", ERROR_INVALID_PARAMETER);
    }
    std::string payload;
    if (arguments.command == CommandId::kProjectOpenPath &&
        !ProjectPathPayload(arguments.project_path, &payload)) {
        return EmitFailure("invalid_project_path", ERROR_INVALID_NAME);
    }
    if (IsParameterCommand(arguments.command) && !ParameterPayload(arguments, &payload)) {
        return EmitFailure("invalid_parameter_request", ERROR_INVALID_PARAMETER);
    }
    if (arguments.command == CommandId::kSaveProjectAs &&
        !SaveProjectPayload(arguments.project_path, &payload)) {
        return EmitFailure("invalid_save_path", ERROR_INVALID_NAME);
    }
    // seek_frame: target frame number.
    if (arguments.command == CommandId::kSeekFrame) {
        unsigned long long frame = 0;
        if (!arguments.has_value || !ParseUnsigned(arguments.value, &frame) || frame > 1000000) {
            return EmitFailure("invalid_frame", ERROR_INVALID_PARAMETER);
        }
        payload = std::to_string(frame);
    }
    // dismiss_dialog: optional button label to press (empty = just close).
    if (arguments.command == CommandId::kDismissDialog &&
        (!ToUtf8(arguments.value, &payload) || payload.size() >= 256)) {
        return EmitFailure("invalid_button_label", ERROR_INVALID_PARAMETER);
    }
    DWORD owner_pid = 0;
    const auto thread_id = GetWindowThreadProcessId(arguments.hwnd, &owner_pid);
    if (thread_id == 0 || owner_pid != arguments.pid || !IsLiquiGenProcess(arguments.pid)) {
        return EmitFailure("pid_hwnd_identity_mismatch", ERROR_INVALID_WINDOW_HANDLE);
    }
    if (arguments.command == CommandId::kCloseNativeDialog) {
        NativeDialogSearch search{arguments.pid, 0, {}};
        EnumWindows(CloseNativeDialog, reinterpret_cast<LPARAM>(&search));
        std::printf(
            "{\"success\":%s,\"interface\":\"liquigen.host.command.invoke.v1\","
            "\"command\":\"close_native_dialog\",\"status\":\"%s\",\"pid\":%lu,"
            "\"result\":{\"closed\":%d,\"titles\":[%s]}}\n",
            search.closed > 0 ? "true" : "false",
            search.closed > 0 ? "consumed" : "not_consumed",
            static_cast<unsigned long>(arguments.pid),
            search.closed,
            search.titles.c_str());
        return search.closed > 0 ? 0 : 1;
    }
    // LiquiGen 1.2.0 does not draw its UI while minimized, so no command can be
    // consumed; refuse before the hook touches host state.
    // Parameter and Home-state commands run in the message loop and work while
    // minimized. Everything else is consumed inside a rendered frame, which
    // LiquiGen skips while minimized: restore the window in the background
    // (no activation, bottom of the z-order) so it renders unseen. It is left
    // restored afterwards; exports keep rendering across several frames.
    const bool needs_frame = !IsParameterCommand(arguments.command) &&
                             arguments.command != CommandId::kShowProjectPalette &&
                             arguments.command != CommandId::kReturnToProject;
    if (needs_frame && IsIconic(arguments.hwnd)) {
        ShowWindow(arguments.hwnd, SW_SHOWNOACTIVATE);
        // With DCC_MCP_LIQUIGEN_OFFSCREEN=1 (set by dcc-mcp-liquigen-watch
        // --offscreen) the restored window is parked outside every monitor.
        wchar_t offscreen[8]{};
        const bool park_offscreen =
            GetEnvironmentVariableW(L"DCC_MCP_LIQUIGEN_OFFSCREEN", offscreen, ARRAYSIZE(offscreen)) > 0 &&
            offscreen[0] == L'1';
        const int park_x = GetSystemMetrics(SM_XVIRTUALSCREEN) + GetSystemMetrics(SM_CXVIRTUALSCREEN) + 200;
        SetWindowPos(
            arguments.hwnd,
            HWND_BOTTOM,
            park_offscreen ? park_x : 0,
            0,
            0,
            0,
            (park_offscreen ? 0U : static_cast<UINT>(SWP_NOMOVE)) | SWP_NOSIZE | SWP_NOACTIVATE |
                SWP_NOOWNERZORDER);
        // Give LiquiGen time to process the restore and render frames again.
        for (int waited = 0; waited < 1500 && IsIconic(arguments.hwnd); waited += 50) {
            Sleep(50);
        }
        Sleep(300);
        if (IsIconic(arguments.hwnd)) {
            return EmitFailure("window_minimized", ERROR_INVALID_WINDOW_HANDLE);
        }
    }
    const auto source_hook_path = HookPath();
    if (source_hook_path.empty()) {
        return EmitFailure("hook_path_unavailable", GetLastError());
    }
    const auto hook_path = ContentAddressedHook(source_hook_path);
    const auto hook_module = LoadLibraryW(hook_path.c_str());
    if (hook_module == nullptr) {
        return EmitFailure("hook_load_failed", GetLastError());
    }
    const auto hook_proc = reinterpret_cast<HookProcedure>(
        GetProcAddress(hook_module, "LiquiGenCommandHookProc"));
    if (hook_proc == nullptr) {
        const auto error = GetLastError();
        FreeLibrary(hook_module);
        return EmitFailure("hook_export_missing", error);
    }

    LARGE_INTEGER counter{};
    QueryPerformanceCounter(&counter);
    const auto nonce = static_cast<std::uint64_t>(counter.QuadPart) ^
                       (static_cast<std::uint64_t>(GetTickCount64()) << 17U) ^ arguments.pid;
    wchar_t mapping_name[192]{};
    wchar_t event_name[192]{};
    MakeObjectName(mapping_name, ARRAYSIZE(mapping_name), arguments.pid, nonce, L"state");
    MakeObjectName(event_name, ARRAYSIZE(event_name), arguments.pid, nonce, L"event");
    const auto mapping = CreateFileMappingW(
        INVALID_HANDLE_VALUE,
        nullptr,
        PAGE_READWRITE,
        0,
        sizeof(SharedState),
        mapping_name);
    if (mapping == nullptr) {
        const auto error = GetLastError();
        FreeLibrary(hook_module);
        return EmitFailure("mapping_create_failed", error);
    }
    auto* state = static_cast<SharedState*>(
        MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SharedState)));
    if (state == nullptr) {
        const auto error = GetLastError();
        CloseHandle(mapping);
        FreeLibrary(hook_module);
        return EmitFailure("mapping_view_failed", error);
    }
    *state = {};
    state->magic = kBridgeMagic;
    state->abi_version = kBridgeAbiVersion;
    state->status = static_cast<LONG>(BridgeStatus::kPending);
    state->win32_error = ERROR_SUCCESS;
    state->command_id = static_cast<std::uint32_t>(arguments.command);
    state->payload_size = static_cast<std::uint32_t>(payload.size());
    if (!payload.empty()) {
        std::memcpy(state->payload.data(), payload.data(), payload.size());
    }
    const auto event = CreateEventW(nullptr, TRUE, FALSE, event_name);
    if (event == nullptr) {
        const auto error = GetLastError();
        UnmapViewOfFile(state);
        CloseHandle(mapping);
        FreeLibrary(hook_module);
        return EmitFailure("event_create_failed", error);
    }
    const auto hook = SetWindowsHookExW(WH_GETMESSAGE, hook_proc, hook_module, thread_id);
    if (hook == nullptr) {
        const auto error = GetLastError();
        CloseHandle(event);
        UnmapViewOfFile(state);
        CloseHandle(mapping);
        FreeLibrary(hook_module);
        return EmitFailure("hook_install_failed", error);
    }
    const auto message = RegisterWindowMessageW(kMessageName);
    const auto wake_message = RegisterWindowMessageW(kWakeMessageName);
    const auto cancel_message = RegisterWindowMessageW(kCancelMessageName);
    if (message == 0 || wake_message == 0 || cancel_message == 0 || !PostMessageW(
            arguments.hwnd,
            message,
            static_cast<WPARAM>(arguments.command),
            static_cast<LPARAM>(nonce))) {
        const auto error = GetLastError();
        UnhookWindowsHookEx(hook);
        CloseHandle(event);
        UnmapViewOfFile(state);
        CloseHandle(mapping);
        FreeLibrary(hook_module);
        return EmitFailure("bridge_message_failed", error);
    }
    const auto first_wait_ms = arguments.timeout_ms > 200 ? 100UL : arguments.timeout_ms / 2;
    auto wait_result = WaitForSingleObject(event, first_wait_ms);
    if (wait_result == WAIT_TIMEOUT &&
        state->status == static_cast<LONG>(BridgeStatus::kPending)) {
        PostMessageW(
            arguments.hwnd,
            wake_message,
            static_cast<WPARAM>(arguments.command),
            static_cast<LPARAM>(nonce));
        wait_result = WaitForSingleObject(event, arguments.timeout_ms - first_wait_ms);
    }
    if (wait_result == WAIT_TIMEOUT &&
        state->status == static_cast<LONG>(BridgeStatus::kPending)) {
        PostMessageW(
            arguments.hwnd,
            cancel_message,
            static_cast<WPARAM>(arguments.command),
            static_cast<LPARAM>(nonce));
        wait_result = WaitForSingleObject(event, 500);
    }
    const auto status = static_cast<BridgeStatus>(state->status);
    const auto graph_attempts = state->reserved;
    const auto graph_item_count = state->graph_item_count;
    const auto active_graph_item_count = state->active_graph_item_count;
    const auto accepted = status == BridgeStatus::kConsumed ||
                          (!RequiresConsumerAcknowledgement(arguments.command) &&
                           (status == BridgeStatus::kInjected ||
                            status == BridgeStatus::kAlreadyPending));
    // Parameter commands return a JSON document in the shared payload.
    std::string response;
    if (HasJsonResponse(arguments.command) && status != BridgeStatus::kPending &&
        state->payload_size > 0 && state->payload_size < kSharedPayloadBytes &&
        state->payload[0] == '{') {
        response.assign(state->payload.data(), state->payload_size);
    }
    UnhookWindowsHookEx(hook);
    CloseHandle(event);
    UnmapViewOfFile(state);
    CloseHandle(mapping);
    FreeLibrary(hook_module);
    if (wait_result != WAIT_OBJECT_0 && status == BridgeStatus::kPending) {
        return EmitFailure("bridge_timeout", wait_result == WAIT_FAILED ? GetLastError() : 0);
    }
    const auto command_name = CommandName(arguments.command);
    std::printf(
        "{\"success\":%s,\"interface\":\"liquigen.host.command.invoke.v1\","
        "\"command\":\"%.*s\",\"status\":\"%s\",\"pid\":%lu,"
        "\"hwnd\":%llu,\"ui_thread_id\":%lu,\"graph_attempts\":%lu,"
        "\"graph_item_count\":%lu,\"active_graph_item_count\":%lu,"
        "\"hash_required\":false%s%s}\n",
        accepted ? "true" : "false",
        static_cast<int>(command_name.size()),
        command_name.data(),
        StatusName(status),
        static_cast<unsigned long>(arguments.pid),
        static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(arguments.hwnd)),
        static_cast<unsigned long>(thread_id),
        static_cast<unsigned long>(graph_attempts),
        static_cast<unsigned long>(graph_item_count),
        static_cast<unsigned long>(active_graph_item_count),
        response.empty() ? "" : ",\"result\":",
        response.c_str());
    return accepted ? 0 : 1;
}
