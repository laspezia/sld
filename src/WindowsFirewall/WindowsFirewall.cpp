#ifdef _WIN32
#include "WindowsFirewall.h"

#define NOMINMAX
#include <windows.h>
#include <comdef.h>
#include <netfw.h>
#include <shellapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <cwchar>
#include <filesystem>
#include <optional>
#include <stdexcept>

#pragma comment(lib, "advapi32")
#pragma comment(lib, "ole32")
#pragma comment(lib, "oleaut32")
#pragma comment(lib, "shell32")

namespace WindowsFirewall {

namespace {

using Microsoft::WRL::ComPtr;

const char HELPER[] = "--write-firewall-rules";
const wchar_t GROUP[] = L"Soldo";

void check(HRESULT result, const char* what) {
  if (FAILED(result)) {
    char text[300] = "";
    FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS | FORMAT_MESSAGE_MAX_WIDTH_MASK, nullptr, result, 0, text, sizeof text, nullptr);
    throw std::runtime_error(std::string(what) + ": " + text);
  }
}

std::wstring programPath() {
  std::wstring path(32768, L'\0');
  path.resize(GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size())));
  return path;
}

bool isSame(const std::wstring& a, const std::wstring& b) {
  return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}

struct Rule {
  std::wstring name;
  std::wstring group;
  std::wstring program;  // empty: for any
  std::wstring ports;    // "*" or empty: any
  bool isAllowing = false;
  long profiles = 0;

  bool isForAnyPort() const { return ports.empty() || ports == L"*"; }
  // "33711,33720-33729". There are names too, "RPC" for example, they are not ours
  bool hasPort(uint16_t port) const {
    for (size_t begin = 0; begin < ports.size();) {
      const size_t end = std::min(ports.find(L',', begin), ports.size());
      unsigned first = 0;
      unsigned last = 0;
      const int read = std::swscanf(ports.substr(begin, end - begin).c_str(), L"%u-%u", &first, &last);
      if ((read == 1 && first == port) || (read == 2 && first <= port && port <= last)) {
        return true;
      }
      begin = end + 1;
    }
    return false;
  }
};

class Firewall {
public:
  Firewall() : m_program(programPath()) {
    check(CoCreateInstance(__uuidof(NetFwPolicy2), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&m_policy)), "the Windows firewall does not answer");
    check(m_policy->get_Rules(&m_rules), "the rules of the Windows firewall cannot be read");
    check(m_policy->get_CurrentProfileTypes(&m_profiles), "the Windows firewall does not tell which network this is");
  }

  // Each kind of network, home or public, has a switch of its own, and there may be several networks at once
  bool isOn() const {
    for (const NET_FW_PROFILE_TYPE2 profile : {NET_FW_PROFILE2_DOMAIN, NET_FW_PROFILE2_PRIVATE, NET_FW_PROFILE2_PUBLIC}) {
      VARIANT_BOOL isOn = VARIANT_FALSE;
      if ((m_profiles & profile) != 0 && SUCCEEDED(m_policy->get_FirewallEnabled(profile, &isOn)) && isOn != VARIANT_FALSE) {
        return true;
      }
    }
    return false;
  }

  // What works for TCP from outside
  std::vector<Rule> read() const {
    ComPtr<IUnknown> unknown;
    check(m_rules->get__NewEnum(&unknown), "the rules of the Windows firewall cannot be read");
    ComPtr<IEnumVARIANT> list;
    check(unknown.As(&list), "the rules of the Windows firewall cannot be read");
    std::vector<Rule> found;
    for (_variant_t item; list->Next(1, &item, nullptr) == S_OK; item.Clear()) {
      ComPtr<INetFwRule> rule;
      if (item.vt != VT_DISPATCH || item.pdispVal == nullptr || FAILED(item.pdispVal->QueryInterface(IID_PPV_ARGS(&rule)))) {
        continue;
      }
      NET_FW_RULE_DIRECTION direction = NET_FW_RULE_DIR_OUT;
      VARIANT_BOOL isEnabled = VARIANT_FALSE;
      long protocol = 0;
      rule->get_Direction(&direction);
      rule->get_Enabled(&isEnabled);
      rule->get_Protocol(&protocol);
      if (direction != NET_FW_RULE_DIR_IN || isEnabled == VARIANT_FALSE || (protocol != NET_FW_IP_PROTOCOL_TCP && protocol != NET_FW_IP_PROTOCOL_ANY)) {
        continue;
      }
      NET_FW_ACTION action = NET_FW_ACTION_BLOCK;
      Rule one;
      rule->get_Action(&action);
      rule->get_Profiles(&one.profiles);
      one.isAllowing = action == NET_FW_ACTION_ALLOW;
      one.name = text(rule, &INetFwRule::get_Name);
      one.group = text(rule, &INetFwRule::get_Grouping);
      one.program = expanded(text(rule, &INetFwRule::get_ApplicationName));
      one.ports = text(rule, &INetFwRule::get_LocalPorts);
      found.push_back(std::move(one));
    }
    return found;
  }

  bool isOurs(const Rule& rule) const { return isSame(rule.program, m_program); }
  bool isOpen(const Rule& rule) const { return rule.isAllowing && (rule.profiles & m_profiles) == m_profiles; }
  bool isShut(const Rule& rule) const { return !rule.isAllowing && (rule.profiles & m_profiles) != 0; }

  void add(uint16_t port) {
    ComPtr<INetFwRule> rule;
    check(CoCreateInstance(__uuidof(NetFwRule), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&rule)), "a rule cannot be made");
    const _bstr_t name(nameFor(port).c_str());
    // There may be one with this name that has been changed or switched off by hand, but we are here only if it does not work
    m_rules->Remove(name);
    check(rule->put_Name(name), "the name of the rule is refused");
    check(rule->put_Description(_bstr_t(L"Other computers may connect to this port of the program. It has written this rule itself")), "the rule is refused");
    check(rule->put_Grouping(_bstr_t(GROUP)), "the rule is refused");
    check(rule->put_ApplicationName(_bstr_t(m_program.c_str())), "the path of the program is refused");
    // The protocol goes first, without it the ports are refused
    check(rule->put_Protocol(NET_FW_IP_PROTOCOL_TCP), "the rule is refused");
    check(rule->put_LocalPorts(_bstr_t(std::to_wstring(port).c_str())), "the port is refused");
    check(rule->put_Direction(NET_FW_RULE_DIR_IN), "the rule is refused");
    check(rule->put_Action(NET_FW_ACTION_ALLOW), "the rule is refused");
    check(rule->put_Profiles(NET_FW_PROFILE2_ALL), "the rule is refused");
    check(rule->put_Enabled(VARIANT_TRUE), "the rule is refused");
    check(m_rules->Add(rule.Get()), "the rule is refused");
  }

  void remove(uint16_t port) { m_rules->Remove(_bstr_t(nameFor(port).c_str())); }

  // The rules of our programs that were deleted together with their folders
  void sweep() {
    for (const Rule& rule : read()) {
      if (rule.group == GROUP && !rule.program.empty() && isGone(rule.program)) {
        m_rules->Remove(_bstr_t(rule.name.c_str()));
      }
    }
  }

private:
  // Rules are found and taken away by names, so the names of two copies of the program have to differ
  std::wstring nameFor(uint16_t port) const {
    const std::filesystem::path path(m_program);
    return L"Soldo " + path.stem().wstring() + L", port " + std::to_wstring(port) + L", " + path.parent_path().wstring();
  }

  static std::wstring text(const ComPtr<INetFwRule>& rule, HRESULT (STDMETHODCALLTYPE INetFwRule::*get)(BSTR*)) {
    BSTR value = nullptr;
    if (FAILED((rule.Get()->*get)(&value)) || value == nullptr) {
      return {};
    }
    const _bstr_t keep(value, false);
    return std::wstring(value, SysStringLen(value));
  }

  static std::wstring expanded(const std::wstring& path) {
    if (path.find(L'%') == std::wstring::npos) {
      return path;
    }
    std::wstring result(32768, L'\0');
    const DWORD size = ExpandEnvironmentStringsW(path.c_str(), result.data(), static_cast<DWORD>(result.size()));
    result.resize(size == 0 || size > result.size() ? 0 : size - 1);
    return result;
  }

  // Not on a disk that is merely switched off
  static bool isGone(const std::wstring& program) {
    return GetDriveTypeW((std::filesystem::path(program).root_name().wstring() + L"\\").c_str()) == DRIVE_FIXED &&
      GetFileAttributesW(program.c_str()) == INVALID_FILE_ATTRIBUTES && (GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND);
  }

  std::wstring m_program;
  ComPtr<INetFwPolicy2> m_policy;
  ComPtr<INetFwRules> m_rules;
  long m_profiles = 0;
};

class Com {
public:
  Com() : m_result(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE)) {}
  ~Com() {
    if (SUCCEEDED(m_result)) {
      CoUninitialize();
    }
  }
  Com(const Com&) = delete;
  Com& operator=(const Com&) = delete;

private:
  HRESULT m_result;
};

template <class T>
std::optional<T> ofToken(TOKEN_INFORMATION_CLASS what) {
  HANDLE token = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
    return std::nullopt;
  }
  T value{};
  DWORD size = 0;
  const bool isRead = GetTokenInformation(token, what, &value, sizeof value, &size) != FALSE;
  CloseHandle(token);
  return isRead ? std::optional<T>(value) : std::nullopt;
}

bool isAdministrator() {
  const auto elevation = ofToken<TOKEN_ELEVATION>(TokenElevation);
  return elevation && elevation->TokenIsElevated != 0;
}

// "Elevate without prompting": the user is an administrator, and Windows is told not to ask them
bool canBecomeAdministratorSilently() {
  const auto type = ofToken<TOKEN_ELEVATION_TYPE>(TokenElevationType);
  DWORD behaviour = 0;
  DWORD size = sizeof behaviour;
  return type && *type == TokenElevationTypeLimited &&
    RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\System", L"ConsentPromptBehaviorAdmin", RRF_RT_REG_DWORD, nullptr, &behaviour,
      &size) == ERROR_SUCCESS && behaviour == 0;
}

bool writeAsAdministrator(const std::vector<uint16_t>& ports) {
  const std::wstring program = programPath();
  std::wstring words(HELPER, HELPER + sizeof HELPER - 1);
  for (const uint16_t port : ports) {
    words += L" " + std::to_wstring(port);
  }
  SHELLEXECUTEINFOW start{};
  start.cbSize = sizeof start;
  start.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
  start.lpVerb = L"runas";
  start.lpFile = program.c_str();
  start.lpParameters = words.c_str();
  start.nShow = SW_HIDE;
  if (!ShellExecuteExW(&start) || start.hProcess == nullptr) {
    return false;
  }
  DWORD code = 1;
  const bool isDone = WaitForSingleObject(start.hProcess, 20000) == WAIT_OBJECT_0 && GetExitCodeProcess(start.hProcess, &code);
  CloseHandle(start.hProcess);
  return isDone && code == 0;
}

void write(Firewall& firewall, const std::vector<uint16_t>& ports) {
  for (const uint16_t port : ports) {
    firewall.add(port);
  }
  firewall.sweep();
}

std::string listed(const std::vector<uint16_t>& ports) {
  std::string text = ports.size() == 1 ? "Port " : "Ports ";
  for (size_t i = 0; i < ports.size(); ++i) {
    text += (i == 0 ? "" : ", ") + std::to_string(ports[i]);
  }
  return text;
}

std::string narrow(const std::wstring& text) {
  return static_cast<const char*>(_bstr_t(text.c_str()));
}

}

Outcome open(const std::vector<Port>& ports) {
  if (ports.empty()) {
    return {};
  }
  std::vector<uint16_t> shut;
  for (const Port& port : ports) {
    shut.push_back(port.number);
  }
  try {
    const Com com;
    Firewall firewall;
    if (!firewall.isOn()) {
      return {};
    }
    const std::vector<Rule> rules = firewall.read();
    shut.clear();
    for (const Port& port : ports) {
      bool isKnown = false;
      for (const Rule& rule : rules) {
        const bool isHere = firewall.isOurs(rule) && (rule.isForAnyPort() || rule.hasPort(port.number));
        // Somebody has said no, or has closed the window of Windows. A rule that forbids is stronger than one that allows
        if (isHere && firewall.isShut(rule)) {
          return {false, "The Windows firewall does not let others connect to this program, the rule \"" + narrow(rule.name) + "\" forbids it. Delete the rule if this is not what you want"};
        }
        isKnown = isKnown || (isHere && firewall.isOpen(rule)) || (port.isLeftToHands && rule.program.empty() && rule.hasPort(port.number));
      }
      if (!isKnown) {
        shut.push_back(port.number);
      }
    }
    if (shut.empty()) {
      return {};
    }
    const bool isAdmin = isAdministrator();
    if (isAdmin) {
      write(firewall, shut);
    }
    if (isAdmin || (canBecomeAdministratorSilently() && writeAsAdministrator(shut))) {
      return {true, listed(shut) + (shut.size() == 1 ? " is" : " are") + " open for this program in the Windows firewall now"};
    }
    return {false, listed(shut) + (shut.size() == 1 ? " is" : " are") + " not open for this program in the Windows firewall, Windows may ask about it. Started once as "
      "administrator, the program opens " + (shut.size() == 1 ? "it" : "them") + " itself"};
  } catch (const std::exception& e) {
    return {false, listed(shut) + (shut.size() == 1 ? " is" : " are") + " not open in the Windows firewall by the program: " + e.what()};
  }
}

void close(const std::vector<Port>& ports) {
  if (ports.empty()) {
    return;
  }
  try {
    const Com com;
    Firewall firewall;
    for (const Port& port : ports) {
      firewall.remove(port.number);
    }
  } catch (const std::exception&) {
    // A rule for a program that is not there opens nothing
  }
}

bool isHelper(int argc, char* argv[], int& exitCode) {
  if (argc < 2 || std::string(argv[1]) != HELPER) {
    return false;
  }
  exitCode = 1;
  try {
    std::vector<uint16_t> ports;
    for (int i = 2; i < argc; ++i) {
      const unsigned long port = std::stoul(argv[i]);
      if (port == 0 || port > 65535) {
        return true;
      }
      ports.push_back(static_cast<uint16_t>(port));
    }
    const Com com;
    Firewall firewall;
    write(firewall, ports);
    exitCode = 0;
  } catch (const std::exception&) {
    // The one who has started us sees the code
  }
  return true;
}

}
#endif
