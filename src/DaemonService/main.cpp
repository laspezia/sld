// slddsvc - the node as a Windows service: it starts together with Windows, before anybody logs in, and has no window.
// It uses the same chain and the same sldd.conf as the console program; only one of them can work with a chain at a time.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <aclapi.h>
#include <shellapi.h>

#include <condition_variable>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#include "Daemon/Daemon.h"
#include "version.h"

#pragma comment(lib, "shell32")

namespace {

constexpr char NAME[] = "slddsvc";
constexpr char TITLE[] = "Soldo node";
constexpr char TEXT[] = "Keeps the chain of the Soldo coin and talks to other nodes. The settings are in sldd.conf next to the program.";
// Windows makes this account by itself. It has no rights but those given to it, and nobody can log in with it
constexpr char ACCOUNT[] = "NT SERVICE\\slddsvc";
constexpr DWORD CLOSING_MS = 120000;

[[noreturn]] void fail(const std::string& what, DWORD code = GetLastError()) {
  char text[300] = "";
  FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0, text, sizeof text, nullptr);
  throw std::runtime_error(what + ": " + text + (code == ERROR_ACCESS_DENIED ? "Run it as administrator." : ""));
}

struct CloseService {
  void operator()(SC_HANDLE handle) const { CloseServiceHandle(handle); }
};
using Handle = std::unique_ptr<std::remove_pointer_t<SC_HANDLE>, CloseService>;

struct Free {
  void operator()(void* memory) const { LocalFree(memory); }
};

std::filesystem::path programPath() {
  char path[MAX_PATH * 4];
  const DWORD size = GetModuleFileNameA(nullptr, path, sizeof path);
  if (size == 0 || size == sizeof path) {
    fail("cannot find out where the program is");
  }
  return path;
}

// --------------------------------------------------------------------------------------------------------------------
// THE SERVICE ITSELF
// --------------------------------------------------------------------------------------------------------------------

std::vector<std::string> options;  // after the word "run"

int runNode(const DaemonHost& host) {
  std::string program = programPath().string();
  std::vector<char*> arguments{program.data()};
  for (std::string& option : options) {
    arguments.push_back(option.data());
  }
  arguments.push_back(nullptr);
  return runDaemon(static_cast<int>(arguments.size() - 1), arguments.data(), host);
}

class Service {
public:
  void run() {
    m_handle = RegisterServiceCtrlHandlerExA(NAME, [](DWORD control, DWORD, void*, void* self) { return static_cast<Service*>(self)->control(control); }, this);
    if (m_handle == nullptr) {
      return;
    }
    // Windows has to hear from us now and then while the chain is being opened or closed
    std::thread heart([this] { beat(); });

    DaemonHost host;
    host.isService = true;
    host.onRunning = [this](std::function<void()> stop) {
      const std::lock_guard lock(m_mutex);
      m_stop = std::move(stop);
      if (m_state == SERVICE_STOP_PENDING) {
        m_stop();
      } else {
        tell(SERVICE_RUNNING);
      }
    };
    const int code = runNode(host);

    {
      const std::lock_guard lock(m_mutex);
      m_isOver = true;
    }
    m_over.notify_all();
    heart.join();
    const std::lock_guard lock(m_mutex);
    m_stop = nullptr;
    tell(SERVICE_STOPPED, code);
  }

private:
  DWORD control(DWORD control) {
    if (control == SERVICE_CONTROL_INTERROGATE) {
      return NO_ERROR;
    }
    if (control != SERVICE_CONTROL_STOP && control != SERVICE_CONTROL_PRESHUTDOWN) {
      return ERROR_CALL_NOT_IMPLEMENTED;
    }
    const std::lock_guard lock(m_mutex);
    if (m_state != SERVICE_STOP_PENDING && m_state != SERVICE_STOPPED) {
      tell(SERVICE_STOP_PENDING);
      if (m_stop) {
        m_stop();
      }
    }
    return NO_ERROR;
  }

  void beat() {
    std::unique_lock lock(m_mutex);
    tell(SERVICE_START_PENDING);
    for (int seconds = 5; !m_over.wait_for(lock, std::chrono::seconds(5), [this] { return m_isOver; }); seconds += 5) {
      if (m_state == SERVICE_START_PENDING && seconds >= 60) {
        // The index is being made, that may take twenty minutes. Nobody should wait for it
        tell(SERVICE_RUNNING);
      } else if (m_state != SERVICE_RUNNING) {
        tell(m_state);
      }
    }
  }

  // The mutex is taken
  void tell(DWORD state, int code = 0) {
    m_state = state;
    const bool isPending = state == SERVICE_START_PENDING || state == SERVICE_STOP_PENDING;
    SERVICE_STATUS status{};
    status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    status.dwCurrentState = state;
    status.dwControlsAccepted = state == SERVICE_STOPPED ? 0 : SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_PRESHUTDOWN;
    status.dwWin32ExitCode = code == 0 ? NO_ERROR : ERROR_SERVICE_SPECIFIC_ERROR;
    status.dwServiceSpecificExitCode = static_cast<DWORD>(code);
    status.dwCheckPoint = isPending ? ++m_step : 0;
    status.dwWaitHint = isPending ? 30000 : 0;
    SetServiceStatus(m_handle, &status);
  }

  SERVICE_STATUS_HANDLE m_handle = nullptr;
  std::mutex m_mutex;
  std::condition_variable m_over;
  std::function<void()> m_stop;
  DWORD m_state = SERVICE_START_PENDING;
  DWORD m_step = 0;
  bool m_isOver = false;
};

int runByWindows() {
  // Windows starts services in its own folder, and the paths in the settings are counted from the program
  std::error_code ignore;
  std::filesystem::current_path(programPath().parent_path(), ignore);

  char name[] = "";
  SERVICE_TABLE_ENTRYA table[] = {{name, [](DWORD, char**) { static Service service; service.run(); }}, {nullptr, nullptr}};
  if (StartServiceCtrlDispatcherA(table)) {
    return 0;
  }
  if (GetLastError() != ERROR_FAILED_SERVICE_CONTROLLER_CONNECT) {
    fail("cannot talk to the services of Windows");
  }

  // Started by hand: the same as the service does, to see that it works. Ctrl+C stops it
  std::cout << "This is a trial, not the service. Ctrl+C stops it." << std::endl;
  static std::mutex mutex;
  static std::function<void()> stop;
  SetConsoleCtrlHandler([](DWORD) -> BOOL {
    const std::lock_guard lock(mutex);
    if (stop) {
      stop();
    }
    return TRUE;
  }, TRUE);
  DaemonHost host;
  host.isService = true;
  host.onRunning = [](std::function<void()> how) {
    const std::lock_guard lock(mutex);
    stop = std::move(how);
    std::cout << "The node works." << std::endl;
  };
  const int code = runNode(host);
  const std::lock_guard lock(mutex);
  stop = nullptr;
  std::cout << "The node has stopped, code " << code << std::endl;
  return code;
}

// --------------------------------------------------------------------------------------------------------------------
// PUTTING IT IN AND TAKING IT OUT
// --------------------------------------------------------------------------------------------------------------------

Handle openManager(DWORD access) {
  Handle manager(OpenSCManagerA(nullptr, nullptr, access));
  if (!manager) {
    fail("cannot open the list of services");
  }
  return manager;
}

Handle openService(const Handle& manager, DWORD access) {
  Handle service(OpenServiceA(manager.get(), NAME, access));
  if (!service) {
    if (GetLastError() == ERROR_SERVICE_DOES_NOT_EXIST) {
      throw std::runtime_error("the service is not installed");
    }
    fail("cannot open the service");
  }
  return service;
}

SERVICE_STATUS_PROCESS stateOf(const Handle& service) {
  SERVICE_STATUS_PROCESS status{};
  DWORD size = 0;
  if (!QueryServiceStatusEx(service.get(), SC_STATUS_PROCESS_INFO, reinterpret_cast<BYTE*>(&status), sizeof status, &size)) {
    fail("cannot learn the state of the service");
  }
  return status;
}

// Waits while the state is this one
SERVICE_STATUS_PROCESS waitWhile(const Handle& service, DWORD state, DWORD milliseconds) {
  const ULONGLONG end = GetTickCount64() + milliseconds;
  SERVICE_STATUS_PROCESS status = stateOf(service);
  while (status.dwCurrentState == state && GetTickCount64() < end) {
    Sleep(300);
    status = stateOf(service);
  }
  return status;
}

// What the service has to read near the program. Not the whole folder: people keep their wallets there
std::vector<std::string> ownFiles() {
  const std::filesystem::path folder = programPath().parent_path();
  std::vector<std::string> result{programPath().string()};
  for (const char* name : {"sldd.conf", "checkpoints.txt"}) {
    if (std::filesystem::exists(folder / name)) {
      result.push_back((folder / name).string());
    }
  }
  return result;
}

DaemonPlaces placesFor(std::vector<std::string> arguments) {
  std::string program = programPath().string();
  std::vector<char*> pointers{program.data()};
  for (std::string& argument : arguments) {
    pointers.push_back(argument.data());
  }
  pointers.push_back(nullptr);
  return findDaemonPlaces(static_cast<int>(pointers.size() - 1), pointers.data());
}

// As CommandLineToArgvW reads it
std::string quoted(const std::string& text) {
  if (!text.empty() && text.find_first_of(" \t\"") == std::string::npos) {
    return text;
  }
  std::string result = "\"";
  size_t slashes = 0;
  for (const char c : text) {
    if (c == '\\') {
      ++slashes;
      continue;
    }
    result.append(c == '"' ? 2 * slashes + 1 : slashes, '\\');
    slashes = 0;
    result += c;
  }
  result.append(2 * slashes, '\\');
  return result + '"';
}

// Gives the account of the service rights to the file, or to the folder with all that is in it. No rights - takes them away
void setRights(const std::string& folder, DWORD rights) {
  std::string name = folder;
  PACL old = nullptr;
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  if (const DWORD error = GetNamedSecurityInfoA(name.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &old, nullptr, &descriptor)) {
    fail("cannot read the rights to " + folder, error);
  }
  const std::unique_ptr<void, Free> keepDescriptor(descriptor);

  char account[] = "NT SERVICE\\slddsvc";
  EXPLICIT_ACCESSA access{};
  BuildExplicitAccessWithNameA(&access, account, rights, rights == 0 ? REVOKE_ACCESS : GRANT_ACCESS, SUB_CONTAINERS_AND_OBJECTS_INHERIT);
  PACL fresh = nullptr;
  if (const DWORD error = SetEntriesInAclA(1, &access, old, &fresh)) {
    fail("cannot change the rights to " + folder, error);
  }
  const std::unique_ptr<void, Free> keepFresh(fresh);
  if (const DWORD error = SetNamedSecurityInfoA(name.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, fresh, nullptr)) {
    fail("cannot change the rights to " + folder, error);
  }
}

void change(const Handle& service, DWORD what, void* value) {
  if (!ChangeServiceConfig2A(service.get(), what, value)) {
    fail("cannot set up the service");
  }
}

int start() {
  const Handle service = openService(openManager(SC_MANAGER_CONNECT), SERVICE_START | SERVICE_QUERY_STATUS);
  if (!StartServiceA(service.get(), 0, nullptr) && GetLastError() != ERROR_SERVICE_ALREADY_RUNNING) {
    fail("the service does not start");
  }
  const SERVICE_STATUS_PROCESS status = waitWhile(service, SERVICE_START_PENDING, 70000);
  if (status.dwCurrentState == SERVICE_STOPPED) {
    throw std::runtime_error("the service has stopped at once. The reason is in its log, \"slddsvc status\" tells where it is. "
      "Most often another sldd works with the same chain");
  }
  std::cout << "The node works." << std::endl;
  return 0;
}

int stop() {
  const Handle service = openService(openManager(SC_MANAGER_CONNECT), SERVICE_STOP | SERVICE_QUERY_STATUS);
  SERVICE_STATUS status{};
  if (!ControlService(service.get(), SERVICE_CONTROL_STOP, &status)) {
    if (GetLastError() != ERROR_SERVICE_NOT_ACTIVE) {
      fail("the service does not stop");
    }
  } else if (waitWhile(service, SERVICE_STOP_PENDING, CLOSING_MS).dwCurrentState != SERVICE_STOPPED) {
    throw std::runtime_error("the service is still closing the chain, look at \"slddsvc status\"");
  }
  std::cout << "The node is stopped." << std::endl;
  return 0;
}

int install(std::vector<std::string> arguments) {
  const std::filesystem::path program = programPath();
  // A path in the command line is counted from where we are now, one in the settings - from the program
  for (size_t i = 0; i < arguments.size(); ++i) {
    for (const std::string option : {"--data-dir", "--config-file", "--checkpoints"}) {
      if (arguments[i] == option && i + 1 < arguments.size()) {
        arguments[i + 1] = std::filesystem::absolute(arguments[i + 1]).string();
      } else if (arguments[i].starts_with(option + "=")) {
        arguments[i] = option + "=" + std::filesystem::absolute(arguments[i].substr(option.size() + 1)).string();
      }
    }
  }
  std::filesystem::current_path(program.parent_path());
  const DaemonPlaces places = placesFor(arguments);
  const std::string folder = std::filesystem::absolute(places.dataFolder).lexically_normal().string();
  if (!places.isDataFolderNamed) {
    // By default it is in the profile of the one who starts the program, and the service has a profile of its own
    arguments.push_back("--data-dir");
    arguments.push_back(folder);
  }
  for (const std::filesystem::path& path : {std::filesystem::path(folder), program}) {
    if (GetDriveTypeA((path.root_name().string() + "\\").c_str()) == DRIVE_REMOTE) {
      throw std::runtime_error(path.string() + " is on a network drive, services do not see it");
    }
  }

  const Handle manager = openManager(SC_MANAGER_CONNECT | SC_MANAGER_CREATE_SERVICE);
  std::filesystem::create_directories(folder);
  std::string command = "\"" + program.string() + "\" run";
  for (const std::string& argument : arguments) {
    command += " " + quoted(argument);
  }
  const Handle service(CreateServiceA(manager.get(), NAME, TITLE, SERVICE_ALL_ACCESS, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL,
    command.c_str(), nullptr, nullptr, nullptr, ACCOUNT, nullptr));
  if (!service) {
    if (GetLastError() == ERROR_SERVICE_EXISTS) {
      throw std::runtime_error("the service is installed already. \"slddsvc uninstall\" takes it out");
    }
    fail("cannot install the service");
  }

  try {
    char text[sizeof TEXT];
    std::copy(std::begin(TEXT), std::end(TEXT), text);
    SERVICE_DESCRIPTIONA description{text};
    change(service, SERVICE_CONFIG_DESCRIPTION, &description);
    // After everything else, the network is ready by then
    SERVICE_DELAYED_AUTO_START_INFO delayed{TRUE};
    change(service, SERVICE_CONFIG_DELAYED_AUTO_START_INFO, &delayed);
    // If it falls, it is started again in a minute
    SC_ACTION again{SC_ACTION_RESTART, 60000};
    SERVICE_FAILURE_ACTIONSA actions{24 * 60 * 60, nullptr, nullptr, 1, &again};
    change(service, SERVICE_CONFIG_FAILURE_ACTIONS, &actions);
    SERVICE_FAILURE_ACTIONS_FLAG always{TRUE};
    change(service, SERVICE_CONFIG_FAILURE_ACTIONS_FLAG, &always);
    // Time to close the chain when the computer is being turned off
    SERVICE_PRESHUTDOWN_INFO closing{CLOSING_MS};
    change(service, SERVICE_CONFIG_PRESHUTDOWN_INFO, &closing);

    for (const std::string& file : ownFiles()) {
      setRights(file, FILE_GENERIC_READ | FILE_GENERIC_EXECUTE);
    }
    setRights(folder, FILE_GENERIC_READ | FILE_GENERIC_WRITE | FILE_GENERIC_EXECUTE | DELETE);
  } catch (...) {
    DeleteService(service.get());
    throw;
  }

  std::cout << "The service \"" << TITLE << "\" is installed, it starts together with Windows.\n"
    << "The chain and the log are in " << folder << "\n"
    << "For other nodes to reach it, open the port once, as administrator:\n"
    << "  netsh advfirewall firewall add rule name=\"" << TITLE << "\" dir=in action=allow program=\"" << program.string() << "\" enable=yes" << std::endl;
  return start();
}

std::vector<std::string> installedOptions(const Handle& service) {
  std::vector<BYTE> buffer(8192);
  DWORD size = 0;
  auto* config = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(buffer.data());
  if (!QueryServiceConfigW(service.get(), config, static_cast<DWORD>(buffer.size()), &size)) {
    fail("cannot read the settings of the service");
  }
  int count = 0;
  const std::unique_ptr<void, Free> words(CommandLineToArgvW(config->lpBinaryPathName, &count));
  std::vector<std::string> result;
  for (int i = 2; i < count; ++i) {
    const wchar_t* word = static_cast<wchar_t**>(words.get())[i];
    std::string text(static_cast<size_t>(WideCharToMultiByte(CP_ACP, 0, word, -1, nullptr, 0, nullptr, nullptr)), '\0');
    WideCharToMultiByte(CP_ACP, 0, word, -1, text.data(), static_cast<int>(text.size()), nullptr, nullptr);
    text.pop_back();
    result.push_back(std::move(text));
  }
  return result;
}

int status() {
  const Handle service = openService(openManager(SC_MANAGER_CONNECT), SERVICE_QUERY_STATUS | SERVICE_QUERY_CONFIG);
  const DWORD state = stateOf(service).dwCurrentState;
  std::filesystem::current_path(programPath().parent_path());
  const DaemonPlaces places = placesFor(installedOptions(service));
  std::cout << "The node " << (state == SERVICE_RUNNING ? "works" : state == SERVICE_STOPPED ? "is stopped" : state == SERVICE_START_PENDING ? "is starting" : "is stopping")
    << "\nChain: " << places.dataFolder << "\nLog:   " << places.logFile << std::endl;
  return 0;
}

int uninstall() {
  const Handle service = openService(openManager(SC_MANAGER_CONNECT), DELETE | SERVICE_STOP | SERVICE_QUERY_STATUS | SERVICE_QUERY_CONFIG);
  if (stateOf(service).dwCurrentState != SERVICE_STOPPED) {
    stop();
  }
  // The rights first: the name of the account disappears together with the service
  std::filesystem::current_path(programPath().parent_path());
  try {
    setRights(std::filesystem::absolute(placesFor(installedOptions(service)).dataFolder).string(), 0);
    for (const std::string& file : ownFiles()) {
      setRights(file, 0);
    }
  } catch (const std::exception& e) {
    std::cout << e.what() << std::endl;
  }
  if (!DeleteService(service.get())) {
    fail("cannot take the service out");
  }
  std::cout << "The service is taken out. The chain and the settings are where they were." << std::endl;
  return 0;
}

void help() {
  std::cout << "The Soldo node as a Windows service, " << PROJECT_VERSION_LONG << "\n\n"
    "  slddsvc install [options]  put it in and start it. The options are those of sldd: slddsvc install --data-dir D:\\sld\n"
    "  slddsvc uninstall          take it out, the chain stays\n"
    "  slddsvc start, slddsvc stop\n"
    "  slddsvc status             what it is doing, where the chain and the log are\n"
    "  slddsvc run [options]      the same without installing, to try. Ctrl+C stops it\n\n"
    "Everything but status and run needs the rights of an administrator. The settings are read from sldd.conf next to the program.\n"
    "Only one program can work with a chain: stop sldd before that." << std::endl;
}

}

int main(int argc, char* argv[]) {
  try {
    const std::string command = argc > 1 ? argv[1] : "";
    std::vector<std::string> rest(argv + std::min(argc, 2), argv + argc);
    if (command == "run") {
      options = std::move(rest);
      return runByWindows();
    }
    if (command == "install") {
      return install(std::move(rest));
    }
    if (rest.empty()) {
      if (command == "uninstall") return uninstall();
      if (command == "start") return start();
      if (command == "stop") return stop();
      if (command == "status") return status();
    }
    help();
    return command.empty() || command == "help" || command == "--help" ? 0 : 1;
  } catch (const std::exception& e) {
    std::cerr << e.what() << std::endl;
    return 1;
  }
}
