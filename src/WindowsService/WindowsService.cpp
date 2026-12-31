#ifdef _WIN32
#include "WindowsService.h"

#define NOMINMAX
#include <windows.h>
#include <accctrl.h>
#include <aclapi.h>
#include <dpapi.h>
#include <sddl.h>
#include <shellapi.h>

#include <algorithm>
#include <condition_variable>
#include <filesystem>
#include <iostream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>

#include "Common/StringTools.h"

#pragma comment(lib, "advapi32")
#pragma comment(lib, "crypt32")
#pragma comment(lib, "shell32")

namespace WindowsService {

namespace {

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
using Memory = std::unique_ptr<void, Free>;

void goToProgram() {
  // Windows starts services in its own folder, and the paths in the settings are counted from the program
  std::error_code ignore;
  std::filesystem::current_path(std::filesystem::path(programPath()).parent_path(), ignore);
}

// ---------------------------------------------------------------------------------------------------------------------
// THE SERVICE ITSELF
// ---------------------------------------------------------------------------------------------------------------------

class Running {
public:
  Running(const Service& service, const std::vector<std::string>& options) : m_service(service), m_options(options) {}

  void run() {
    m_handle = RegisterServiceCtrlHandlerExA(m_service.name.c_str(), [](DWORD control, DWORD, void*, void* self) { return static_cast<Running*>(self)->control(control); }, this);
    if (m_handle == nullptr) {
      return;
    }
    // Windows has to hear from us now and then while the program is getting ready or closing
    std::thread heart([this] { beat(); });

    int code = 1;
    try {
      code = m_service.work(m_options, [this](std::function<void()> stop) {
        const std::lock_guard lock(m_mutex);
        m_stop = std::move(stop);
        if (m_state == SERVICE_STOP_PENDING) {
          m_stop();
        } else {
          tell(SERVICE_RUNNING);
        }
      });
    } catch (const std::exception&) {
      // The work writes its own log, and here there is nobody to tell
    }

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
        // Getting ready may take twenty minutes: an index is being made, a long chain is being read. Nobody should wait for it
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

  const Service& m_service;
  const std::vector<std::string>& m_options;
  SERVICE_STATUS_HANDLE m_handle = nullptr;
  std::mutex m_mutex;
  std::condition_variable m_over;
  std::function<void()> m_stop;
  DWORD m_state = SERVICE_START_PENDING;
  DWORD m_step = 0;
  bool m_isOver = false;
};

// Windows calls functions without any parameter of ours
Running* running = nullptr;
std::mutex trialMutex;
std::function<void()> stopTrial;

int run(const Service& service, const std::vector<std::string>& options) {
  goToProgram();
  Running worker(service, options);
  running = &worker;
  char name[] = "";
  SERVICE_TABLE_ENTRYA table[] = {{name, [](DWORD, char**) { running->run(); }}, {nullptr, nullptr}};
  if (StartServiceCtrlDispatcherA(table)) {
    return 0;
  }
  if (GetLastError() != ERROR_FAILED_SERVICE_CONTROLLER_CONNECT) {
    fail("cannot talk to the services of Windows");
  }

  // Started by hand: the same as the service does, to see that it works. Ctrl+C stops it
  std::cout << "This is a trial, not the service. Ctrl+C stops it." << std::endl;
  SetConsoleCtrlHandler([](DWORD) -> BOOL {
    const std::lock_guard lock(trialMutex);
    if (stopTrial) {
      stopTrial();
    }
    return TRUE;
  }, TRUE);
  const int code = service.work(options, [&](std::function<void()> stop) {
    const std::lock_guard lock(trialMutex);
    stopTrial = std::move(stop);
    std::cout << service.who << " works." << std::endl;
  });
  const std::lock_guard lock(trialMutex);
  stopTrial = nullptr;
  std::cout << service.who << " has stopped, code " << code << std::endl;
  return code;
}

// ---------------------------------------------------------------------------------------------------------------------
// PUTTING IT IN AND TAKING IT OUT
// ---------------------------------------------------------------------------------------------------------------------

Handle openManager(DWORD access) {
  Handle manager(OpenSCManagerA(nullptr, nullptr, access));
  if (!manager) {
    fail("cannot open the list of services");
  }
  return manager;
}

Handle openService(const Service& service, DWORD access) {
  Handle handle(OpenServiceA(openManager(SC_MANAGER_CONNECT).get(), service.name.c_str(), access));
  if (!handle) {
    if (GetLastError() == ERROR_SERVICE_DOES_NOT_EXIST) {
      throw std::runtime_error("the service \"" + service.name + "\" is not installed");
    }
    fail("cannot open the service");
  }
  return handle;
}

SERVICE_STATUS_PROCESS stateOf(const Handle& handle) {
  SERVICE_STATUS_PROCESS status{};
  DWORD size = 0;
  if (!QueryServiceStatusEx(handle.get(), SC_STATUS_PROCESS_INFO, reinterpret_cast<BYTE*>(&status), sizeof status, &size)) {
    fail("cannot learn the state of the service");
  }
  return status;
}

// Waits while the state is this one
SERVICE_STATUS_PROCESS waitWhile(const Handle& handle, DWORD state, DWORD milliseconds) {
  const ULONGLONG end = GetTickCount64() + milliseconds;
  SERVICE_STATUS_PROCESS status = stateOf(handle);
  while (status.dwCurrentState == state && GetTickCount64() < end) {
    Sleep(300);
    status = stateOf(handle);
  }
  return status;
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

// The command line of the service: the program and all that follows
std::vector<std::string> installedWords(const Handle& handle) {
  std::vector<BYTE> buffer(8192);
  DWORD size = 0;
  auto* config = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(buffer.data());
  if (!QueryServiceConfigW(handle.get(), config, static_cast<DWORD>(buffer.size()), &size)) {
    fail("cannot read the settings of the service");
  }
  int count = 0;
  const Memory words(CommandLineToArgvW(config->lpBinaryPathName, &count));
  std::vector<std::string> result;
  for (int i = 0; i < count; ++i) {
    const wchar_t* word = static_cast<wchar_t**>(words.get())[i];
    std::string text(static_cast<size_t>(WideCharToMultiByte(CP_ACP, 0, word, -1, nullptr, 0, nullptr, nullptr)), '\0');
    WideCharToMultiByte(CP_ACP, 0, word, -1, text.data(), static_cast<int>(text.size()), nullptr, nullptr);
    text.pop_back();
    result.push_back(std::move(text));
  }
  return result;
}

std::vector<std::string> installedOptions(const Service& service, const Handle& handle) {
  const std::vector<std::string> words = installedWords(handle);
  return {words.begin() + std::min(words.size(), 1 + service.words.size()), words.end()};
}

// Programs in different folders are different nodes, and one that has forgotten to take a name of its own would stop or take out the other one.
// Empty: the service is of this program, or of one that is not there any more and there is nobody else to take it out
std::string anotherProgram(const Handle& handle) {
  const std::vector<std::string> words = installedWords(handle);
  const std::filesystem::path installed = words.empty() ? std::string() : words.front();
  const std::filesystem::path ours = programPath();
  std::error_code ignore;
  if (std::filesystem::equivalent(installed, ours, ignore)) {
    return {};
  }
  const bool isSameName = _stricmp(installed.filename().string().c_str(), ours.filename().string().c_str()) == 0;
  return isSameName && !std::filesystem::exists(installed, ignore) ? std::string() : installed.string();
}

void checkOurs(const Service& service, const Handle& handle) {
  if (const std::string program = anotherProgram(handle); !program.empty()) {
    throw std::runtime_error("the service \"" + service.name + "\" belongs to another program, " + program + ". Nothing has been done to it. " + service.another);
  }
}

// Gives the account of the service rights to the file, or to the folder with all that is in it. No rights - takes them away
void setRights(const Service& service, const std::string& place, DWORD rights) {
  std::string name = place;
  PACL old = nullptr;
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  if (const DWORD error = GetNamedSecurityInfoA(name.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &old, nullptr, &descriptor)) {
    fail("cannot read the rights to " + place, error);
  }
  const Memory keepDescriptor(descriptor);

  std::string account = "NT SERVICE\\" + service.name;
  EXPLICIT_ACCESSA access{};
  BuildExplicitAccessWithNameA(&access, account.data(), rights, rights == 0 ? REVOKE_ACCESS : GRANT_ACCESS, SUB_CONTAINERS_AND_OBJECTS_INHERIT);
  PACL fresh = nullptr;
  if (const DWORD error = SetEntriesInAclA(1, &access, old, &fresh)) {
    fail("cannot change the rights to " + place, error);
  }
  const Memory keepFresh(fresh);
  if (const DWORD error = SetNamedSecurityInfoA(name.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, fresh, nullptr)) {
    fail("cannot change the rights to " + place, error);
  }
}

void change(const Handle& handle, DWORD what, void* value) {
  if (!ChangeServiceConfig2A(handle.get(), what, value)) {
    fail("cannot set up the service");
  }
}

void openPorts(const Service& service, const Handle& handle) {
  goToProgram();
  Places places;
  try {
    places = service.places(installedOptions(service, handle));
  } catch (const std::exception&) {
    return;  // a mistake in the settings, the service will tell of it
  }
  const auto firewall = WindowsFirewall::open(places.ports);
  if (!firewall.text.empty()) {
    std::cout << firewall.text << "." << std::endl;
  }
}

int start(const Service& service) {
  const Handle handle = openService(service, SERVICE_START | SERVICE_QUERY_STATUS | SERVICE_QUERY_CONFIG);
  checkOurs(service, handle);
  openPorts(service, handle);
  if (!StartServiceA(handle.get(), 0, nullptr)) {
    if (GetLastError() != ERROR_SERVICE_ALREADY_RUNNING) {
      fail("the service does not start");
    }
    std::cout << "The service \"" << service.name << "\" has been started already." << std::endl;
  }
  if (waitWhile(handle, SERVICE_START_PENDING, 70000).dwCurrentState == SERVICE_STOPPED) {
    throw std::runtime_error("the service has stopped at once. The reason is in its log, \"" + service.call + " status" + service.tail + "\" tells where it is. " + service.advice);
  }
  std::cout << service.who << " works." << std::endl;
  return 0;
}

int stop(const Service& service) {
  const Handle handle = openService(service, SERVICE_STOP | SERVICE_QUERY_STATUS | SERVICE_QUERY_CONFIG);
  checkOurs(service, handle);
  SERVICE_STATUS status{};
  if (!ControlService(handle.get(), SERVICE_CONTROL_STOP, &status)) {
    if (GetLastError() != ERROR_SERVICE_NOT_ACTIVE) {
      fail("the service does not stop");
    }
  } else if (waitWhile(handle, SERVICE_STOP_PENDING, CLOSING_MS).dwCurrentState != SERVICE_STOPPED) {
    throw std::runtime_error("the service is still closing, look at \"" + service.call + " status" + service.tail + "\"");
  }
  std::cout << service.who << " is stopped." << std::endl;
  return 0;
}

void checkNameIsFree(const Service& service) {
  const Handle handle(OpenServiceA(openManager(SC_MANAGER_CONNECT).get(), service.name.c_str(), SERVICE_QUERY_STATUS | SERVICE_QUERY_CONFIG));
  if (!handle) {
    if (GetLastError() == ERROR_SERVICE_DOES_NOT_EXIST) {
      return;
    }
    fail("cannot learn whether there is a service \"" + service.name + "\" already");
  }
  const std::string program = anotherProgram(handle);
  throw std::runtime_error("the service \"" + service.name + "\" is installed already" + (stateOf(handle).dwCurrentState == SERVICE_STOPPED ? "" : " and works") + ". " +
    (program.empty() ? "\"" + service.call + " uninstall" + service.tail + "\" takes it out. " : "Its program is " + program + ". ") + service.another);
}

int install(const Service& service, const std::vector<std::string>& given) {
  const Handle manager = openManager(SC_MANAGER_CONNECT | SC_MANAGER_CREATE_SERVICE);
  checkNameIsFree(service);
  const std::string program = programPath();
  const std::vector<std::string> options = service.prepare(given);
  goToProgram();
  const Places places = service.places(options);
  for (const std::filesystem::path& path : {std::filesystem::path(places.folder), std::filesystem::path(program)}) {
    if (GetDriveTypeA((path.root_name().string() + "\\").c_str()) == DRIVE_REMOTE) {
      throw std::runtime_error(path.string() + " is on a network drive, services do not see it");
    }
  }

  std::filesystem::create_directories(places.folder);
  std::string command = "\"" + program + "\"";
  for (const std::vector<std::string>& part : {service.words, options}) {
    for (const std::string& word : part) {
      command += " " + quoted(word);
    }
  }
  const std::string account = "NT SERVICE\\" + service.name;
  const Handle handle(CreateServiceA(manager.get(), service.name.c_str(), service.title.c_str(), SERVICE_ALL_ACCESS, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START,
    SERVICE_ERROR_NORMAL, command.c_str(), nullptr, nullptr, nullptr, account.c_str(), nullptr));
  if (!handle) {
    fail("cannot install the service");
  }

  try {
    std::string text = service.text;
    SERVICE_DESCRIPTIONA description{text.data()};
    change(handle, SERVICE_CONFIG_DESCRIPTION, &description);
    // After everything else, the network is ready by then
    SERVICE_DELAYED_AUTO_START_INFO delayed{TRUE};
    change(handle, SERVICE_CONFIG_DELAYED_AUTO_START_INFO, &delayed);
    // If it falls, it is started again in a minute
    SC_ACTION again{SC_ACTION_RESTART, 60000};
    SERVICE_FAILURE_ACTIONSA actions{24 * 60 * 60, nullptr, nullptr, 1, &again};
    change(handle, SERVICE_CONFIG_FAILURE_ACTIONS, &actions);
    SERVICE_FAILURE_ACTIONS_FLAG always{TRUE};
    change(handle, SERVICE_CONFIG_FAILURE_ACTIONS_FLAG, &always);
    // Time to close everything when the computer is being turned off
    SERVICE_PRESHUTDOWN_INFO closing{CLOSING_MS};
    change(handle, SERVICE_CONFIG_PRESHUTDOWN_INFO, &closing);

    // Not the whole folder of the program: people keep their wallets there
    setRights(service, program, FILE_GENERIC_READ | FILE_GENERIC_EXECUTE);
    for (const std::string& file : places.files) {
      setRights(service, file, FILE_GENERIC_READ);
    }
    setRights(service, places.folder, FILE_GENERIC_READ | FILE_GENERIC_WRITE | FILE_GENERIC_EXECUTE | DELETE);
  } catch (...) {
    DeleteService(handle.get());
    throw;
  }

  std::cout << "The service \"" << service.title << "\" is installed, it starts together with Windows." << std::endl << service.farewell(places) << std::endl;
  return start(service);
}

int status(const Service& service) {
  const Handle handle = openService(service, SERVICE_QUERY_STATUS | SERVICE_QUERY_CONFIG);
  checkOurs(service, handle);
  const DWORD state = stateOf(handle).dwCurrentState;
  goToProgram();
  const Places places = service.places(installedOptions(service, handle));
  std::cout << service.who << " " << (state == SERVICE_RUNNING ? "works" : state == SERVICE_STOPPED ? "is stopped" : state == SERVICE_START_PENDING ? "is starting" : "is stopping")
    << "\nName:   " << service.name << "\nFolder: " << places.folder << "\nLog:    " << places.log << std::endl;
  return 0;
}

int uninstall(const Service& service) {
  const Handle handle = openService(service, DELETE | SERVICE_STOP | SERVICE_QUERY_STATUS | SERVICE_QUERY_CONFIG);
  checkOurs(service, handle);
  if (stateOf(handle).dwCurrentState != SERVICE_STOPPED) {
    stop(service);
  }
  const std::vector<std::string> options = installedOptions(service, handle);
  // The rights first: the name of the account disappears together with the service
  goToProgram();
  try {
    const Places places = service.places(options);
    WindowsFirewall::close(places.ports);
    setRights(service, places.folder, 0);
    setRights(service, programPath(), 0);
    for (const std::string& file : places.files) {
      setRights(service, file, 0);
    }
  } catch (const std::exception& e) {
    std::cout << e.what() << std::endl;
  }
  if (!DeleteService(handle.get())) {
    fail("cannot take the service out");
  }
  if (service.removed) {
    service.removed(options);
  }
  std::cout << "The service is taken out. Its files are where they were." << std::endl;
  return 0;
}

DATA_BLOB blobOf(const std::string& data) {
  return {static_cast<DWORD>(data.size()), reinterpret_cast<BYTE*>(const_cast<char*>(data.data()))};
}

}

std::string programPath() {
  char path[MAX_PATH * 4];
  const DWORD size = GetModuleFileNameA(nullptr, path, sizeof path);
  if (size == 0 || size == sizeof path) {
    fail("cannot find out where the program is");
  }
  return path;
}

bool execute(const Service& service, const std::string& command, const std::vector<std::string>& options, int& exitCode) {
  if (command == "run") {
    exitCode = run(service, options);
  } else if (command == "install") {
    exitCode = install(service, options);
  } else if (!options.empty()) {
    return false;
  } else if (command == "uninstall") {
    exitCode = uninstall(service);
  } else if (command == "start") {
    exitCode = start(service);
  } else if (command == "stop") {
    exitCode = stop(service);
  } else if (command == "status") {
    exitCode = status(service);
  } else {
    return false;
  }
  return true;
}

std::string protect(const std::string& secret) {
  DATA_BLOB plain = blobOf(secret);
  DATA_BLOB hidden{};
  if (!CryptProtectData(&plain, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_LOCAL_MACHINE | CRYPTPROTECT_UI_FORBIDDEN, &hidden)) {
    fail("cannot hide the password");
  }
  const Memory keep(hidden.pbData);
  return Common::toHex(hidden.pbData, hidden.cbData);
}

std::string unprotect(const std::string& hidden) {
  std::vector<uint8_t> bytes;
  if (!Common::fromHex(hidden, bytes)) {
    throw std::runtime_error("the hidden password is damaged");
  }
  DATA_BLOB cipher{static_cast<DWORD>(bytes.size()), bytes.data()};
  DATA_BLOB plain{};
  if (!CryptUnprotectData(&cipher, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &plain)) {
    fail("the hidden password cannot be read, it was hidden on another computer or is damaged");
  }
  const Memory keep(plain.pbData);
  std::string result(reinterpret_cast<char*>(plain.pbData), plain.cbData);
  SecureZeroMemory(plain.pbData, plain.cbData);
  return result;
}

void hideFile(const std::string& path) {
  // Nothing is taken over from the folder; the owner is the one who has made it. The service gets its right when it is put in
  char text[] = "D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FA;;;OW)";
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  if (!ConvertStringSecurityDescriptorToSecurityDescriptorA(text, SDDL_REVISION_1, &descriptor, nullptr)) {
    fail("cannot hide " + path);
  }
  const Memory keep(descriptor);
  if (!SetFileSecurityA(path.c_str(), DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, descriptor)) {
    fail("cannot hide " + path);
  }
}

}
#endif
