// slddsvc - the node as a Windows service: it starts together with Windows, before anybody logs in, and has no window.
// It uses the same chain and the same sldd.conf as the console program; only one of them can work with a chain at a time.
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

#include "Daemon/Daemon.h"
#include "WindowsService/WindowsService.h"
#include "version.h"

namespace {

// The words of a command line as main gets them
class CommandLine {
public:
  explicit CommandLine(std::vector<std::string> options) : m_words(std::move(options)) {
    m_words.insert(m_words.begin(), WindowsService::programPath());
    for (std::string& word : m_words) {
      m_pointers.push_back(word.data());
    }
    m_pointers.push_back(nullptr);
  }
  int count() const { return static_cast<int>(m_words.size()); }
  char** words() { return m_pointers.data(); }

private:
  std::vector<std::string> m_words;
  std::vector<char*> m_pointers;
};

DaemonPlaces placesOf(const std::vector<std::string>& options) {
  CommandLine line(options);
  return findDaemonPlaces(line.count(), line.words());
}

int work(const std::vector<std::string>& options, const WindowsService::OnRunning& onRunning) {
  DaemonHost host;
  host.isService = true;
  host.onRunning = onRunning;
  CommandLine line(options);
  return runDaemon(line.count(), line.words(), host);
}

std::vector<std::string> prepare(const std::vector<std::string>& given) {
  std::vector<std::string> options = given;
  // A path in the command line is counted from where we are now, one in the settings - from the program
  for (size_t i = 0; i < options.size(); ++i) {
    for (const std::string option : {"--data-dir", "--config-file", "--checkpoints"}) {
      if (options[i] == option && i + 1 < options.size()) {
        options[i + 1] = std::filesystem::absolute(options[i + 1]).string();
      } else if (options[i].starts_with(option + "=")) {
        options[i] = option + "=" + std::filesystem::absolute(options[i].substr(option.size() + 1)).string();
      }
    }
  }
  std::filesystem::current_path(std::filesystem::path(WindowsService::programPath()).parent_path());
  const DaemonPlaces places = placesOf(options);
  if (!places.isDataFolderNamed) {
    // By default it is in the profile of the one who starts the program, and the service has a profile of its own
    options.push_back("--data-dir");
    options.push_back(std::filesystem::absolute(places.dataFolder).lexically_normal().string());
  }
  return options;
}

WindowsService::Places places(const std::vector<std::string>& options) {
  const DaemonPlaces found = placesOf(options);
  WindowsService::Places result;
  result.folder = std::filesystem::absolute(found.dataFolder).lexically_normal().string();
  result.log = found.logFile;
  result.files = found.files;
  return result;
}

// The part of the command line that tells which service is meant, when it is not the one from sldd.conf next to the program
std::vector<std::string> whichService(const std::vector<std::string>& options) {
  std::vector<std::string> result;
  for (size_t i = 0; i < options.size(); ++i) {
    for (const std::string option : {"--config-file", "--service-name"}) {
      if (options[i] == option && i + 1 < options.size()) {
        result.push_back(options[i]);
        result.push_back(options[++i]);
        break;
      }
      if (options[i].starts_with(option + "=")) {
        result.push_back(options[i]);
        break;
      }
    }
  }
  return result;
}

void nameService(WindowsService::Service& service, const std::vector<std::string>& options, const std::vector<std::string>& which) {
  const std::string name = placesOf(options).serviceName;
  if (name.empty() || name.size() > 64 || !std::all_of(name.begin(), name.end(), [](unsigned char c) { return c < 128 && (std::isalnum(c) || c == '-' || c == '_'); })) {
    throw std::runtime_error("service-name: expected up to 64 latin letters, digits, - and _ instead of '" + name + "'");
  }
  if (name != service.name) {
    service.title += " (" + name + ")";
    service.name = name;
  }
  for (const std::string& word : which) {
    service.tail += word.find(' ') == std::string::npos ? " " + word : " '" + word + "'";
  }
}

void help() {
  std::cout << "The Soldo node as a Windows service, " << PROJECT_VERSION_LONG << "\n\n"
    "  slddsvc install [options]  put it in and start it. The options are those of sldd: slddsvc install --data-dir D:\\sld\n"
    "  slddsvc uninstall          take it out, the chain stays\n"
    "  slddsvc start, slddsvc stop\n"
    "  slddsvc status             what it is doing, where the chain and the log are\n"
    "  slddsvc run [options]      the same without installing, to try. Ctrl+C stops it\n\n"
    "Several nodes on one computer: each one in a folder of its own, and in the sldd.conf of each a name of its own, service-name = slddsvc2.\n"
    "If the settings file is another one, name it in every command: slddsvc status --config-file D:\\Soldo\\two.conf\n\n"
    "Everything but status and run needs the rights of an administrator. The settings are read from sldd.conf next to the program.\n"
    "Only one program can work with a chain: stop sldd before that." << std::endl;
}

}

int main(int argc, char* argv[]) {
  WindowsService::Service service;
  service.name = "slddsvc";
  service.title = "Soldo node";
  service.text = "Keeps the chain of the Soldo coin and talks to other nodes. The settings are in sldd.conf next to the program.";
  service.who = "The node";
  service.call = "slddsvc";
  service.words = {"run"};
  service.advice = "Most often another sldd works with the same chain or has the same ports";
  service.another = "If this has to be one more node, give it a name of its own in its settings: service-name";
  service.work = work;
  service.prepare = prepare;
  service.places = places;
  service.farewell = [&](const WindowsService::Places& where) {
    return "The chain and the log are in " + where.folder + "\nFor other nodes to reach it, open the port once, as administrator:\n"
      "  netsh advfirewall firewall add rule name=\"" + service.title + "\" dir=in action=allow program=\"" + WindowsService::programPath() + "\" enable=yes";
  };

  try {
    const std::string command = argc > 1 ? argv[1] : "";
    std::vector<std::string> options(argv + std::min(argc, 2), argv + argc);
    const std::vector<std::string> which = whichService(options);
    if (command == "install") {
      nameService(service, options, which);
    } else if (command == "uninstall" || command == "start" || command == "stop" || command == "status") {
      nameService(service, which, which);
      if (options == which) {
        options.clear();
      }
    }
    int exitCode = 0;
    if (WindowsService::execute(service, command, options, exitCode)) {
      return exitCode;
    }
    help();
    return command.empty() || command == "help" || command == "--help" ? 0 : 1;
  } catch (const std::exception& e) {
    std::cerr << e.what() << std::endl;
    return 1;
  }
}
