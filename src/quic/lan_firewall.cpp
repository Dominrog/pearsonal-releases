#include "quic/chat.hpp"
#include "quic/lan.hpp"

#include <windows.h>
#include <netfw.h>
#include <shellapi.h>
#include <wrl/client.h>

#include <cwchar>
#include <iostream>
#include <string>

namespace pearsonal::quic {
namespace {

using Microsoft::WRL::ComPtr;

constexpr wchar_t ruleTitle[] = L"Pearsonal (LAN)";
constexpr wchar_t subnet[] = L"LocalSubnet";
constexpr long lanProfiles = NET_FW_PROFILE2_DOMAIN | NET_FW_PROFILE2_PRIVATE | NET_FW_PROFILE2_PUBLIC;

struct AutomationString {
    AutomationString() = default;

    explicit AutomationString(const wchar_t* text) : value(SysAllocString(text)) {}

    ~AutomationString() {
        SysFreeString(value);
    }

    AutomationString(const AutomationString&) = delete;
    AutomationString& operator=(const AutomationString&) = delete;
    BSTR value = nullptr;
};

std::wstring executablePath() {
    std::wstring path(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (length == 0 || length == path.size()) {
        return {};
    }
    path.resize(length);
    return path;
}

bool matchesRule(INetFwRule& rule, const std::wstring& executable, const std::wstring& expectedPorts) {
    AutomationString path, ports, addresses;
    VARIANT_BOOL enabled = VARIANT_FALSE;
    VARIANT_BOOL edgeTraversal = VARIANT_TRUE;
    long profiles = 0;
    long protocol = 0;
    NET_FW_RULE_DIRECTION direction{};
    NET_FW_ACTION action{};
    return SUCCEEDED(rule.get_ApplicationName(&path.value)) && path.value &&
           _wcsicmp(path.value, executable.c_str()) == 0 && SUCCEEDED(rule.get_LocalPorts(&ports.value)) &&
           ports.value && expectedPorts == ports.value &&
           SUCCEEDED(rule.get_RemoteAddresses(&addresses.value)) && addresses.value &&
           _wcsicmp(addresses.value, subnet) == 0 && SUCCEEDED(rule.get_Enabled(&enabled)) &&
           enabled == VARIANT_TRUE && SUCCEEDED(rule.get_Profiles(&profiles)) &&
           (profiles == lanProfiles || profiles == NET_FW_PROFILE2_ALL) &&
           SUCCEEDED(rule.get_EdgeTraversal(&edgeTraversal)) && edgeTraversal == VARIANT_FALSE &&
           SUCCEEDED(rule.get_Protocol(&protocol)) && protocol == NET_FW_IP_PROTOCOL_UDP &&
           SUCCEEDED(rule.get_Direction(&direction)) && direction == NET_FW_RULE_DIR_IN &&
           SUCCEEDED(rule.get_Action(&action)) && action == NET_FW_ACTION_ALLOW;
}

HRESULT updateRule(const std::wstring& executable) {
    ComPtr<INetFwPolicy2> policy;
    ComPtr<INetFwRules> rules;
    HRESULT status = CoCreateInstance(__uuidof(NetFwPolicy2), nullptr, CLSCTX_INPROC_SERVER,
                                      IID_PPV_ARGS(policy.GetAddressOf()));
    if (FAILED(status)) {
        return status;
    }
    status = policy->get_Rules(rules.GetAddressOf());
    if (FAILED(status)) {
        return status;
    }

    const auto ports = std::to_wstring(chatPort) + L"," + std::to_wstring(discoveryPort);
    const AutomationString title(ruleTitle);
    const AutomationString path(executable.c_str());
    const AutomationString localPorts(ports.c_str());
    const AutomationString remoteAddresses(subnet);
    if (!title.value || !path.value || !localPorts.value || !remoteAddresses.value) {
        return E_OUTOFMEMORY;
    }

    ComPtr<INetFwRule> existing;
    if (SUCCEEDED(rules->Item(title.value, existing.GetAddressOf())) &&
        matchesRule(*existing.Get(), executable, ports)) {
        return S_OK;
    }

    ComPtr<INetFwRule> rule;
    if (FAILED(status = CoCreateInstance(__uuidof(NetFwRule), nullptr, CLSCTX_INPROC_SERVER,
                                         IID_PPV_ARGS(rule.GetAddressOf()))) ||
        FAILED(status = rule->put_Name(title.value)) ||
        FAILED(status = rule->put_ApplicationName(path.value)) ||
        FAILED(status = rule->put_Protocol(NET_FW_IP_PROTOCOL_UDP)) ||
        FAILED(status = rule->put_LocalPorts(localPorts.value)) ||
        FAILED(status = rule->put_RemoteAddresses(remoteAddresses.value)) ||
        FAILED(status = rule->put_Profiles(lanProfiles)) ||
        FAILED(status = rule->put_Direction(NET_FW_RULE_DIR_IN)) ||
        FAILED(status = rule->put_Action(NET_FW_ACTION_ALLOW)) ||
        FAILED(status = rule->put_EdgeTraversal(VARIANT_FALSE)) ||
        FAILED(status = rule->put_Enabled(VARIANT_TRUE))) {
        return status;
    }
    return rules->Add(rule.Get());
}

/// @brief Adds or updates the local inbound firewall rule.
HRESULT installRule(const std::wstring& executable) {
    if (executable.empty()) {
        return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    }
    const auto initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(initialized)) {
        return initialized;
    }
    const auto status = updateRule(executable);
    CoUninitialize();
    return status;
}

/// @brief Starts the firewall helper with Windows elevation.
HRESULT requestElevation(const std::wstring& executable) {
    SHELLEXECUTEINFOW launch{};
    launch.cbSize = sizeof(launch);
    launch.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    launch.lpVerb = L"runas";
    launch.lpFile = executable.c_str();
    launch.lpParameters = L"--install-lan-firewall";
    launch.nShow = SW_HIDE;
    if (!ShellExecuteExW(&launch)) {
        return HRESULT_FROM_WIN32(GetLastError());
    }

    if (!launch.hProcess) {
        return E_FAIL;
    }
    DWORD exitCode = 0;
    const auto status = WaitForSingleObject(launch.hProcess, INFINITE) == WAIT_OBJECT_0 &&
                                GetExitCodeProcess(launch.hProcess, &exitCode)
                            ? static_cast<HRESULT>(exitCode)
                            : HRESULT_FROM_WIN32(GetLastError());
    CloseHandle(launch.hProcess);
    return status;
}

} // namespace

int installLanFirewallRule() {
    return static_cast<int>(installRule(executablePath()));
}

bool configureLanFirewall() {
    const auto executable = executablePath();
    auto status = installRule(executable);
    if (status == E_ACCESSDENIED) {
        std::cout << "Windows will ask for administrator permission to set the LAN firewall rule."
                  << std::endl;
        status = requestElevation(executable);
    }
    if (FAILED(status)) {
        std::cerr << "Could not configure the LAN firewall rule (0x" << std::hex << status << std::dec
                  << ").\n";
        return false;
    }
    std::cout << "This app can now receive UDP traffic on ports " << chatPort << "/" << discoveryPort
              << " from devices on the local subnet.\n";
    return true;
}

} // namespace pearsonal::quic
