// The node itself. It lives in a console program (main.cpp) and in a Windows service (src/DaemonService).
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "WindowsFirewall/WindowsFirewall.h"

// Who runs the node. The defaults are for the console.
struct DaemonHost {
  // No window: no commands from the keyboard, nothing is printed, the log is with the chain and not with the program
  bool isService = false;
  // The node works. Whoever wants to stop it calls what is given here, from any thread
  std::function<void(std::function<void()> stop)> onRunning = [](std::function<void()>) {};
};

// Returns when the node has stopped and the chain is closed. 0 - it has been asked to
int runDaemon(int argc, char* argv[], const DaemonHost& host);

struct DaemonPlaces {
  std::string dataFolder;
  bool isDataFolderNamed = false;  // in the command line or in the settings file, not by default
  std::string logFile;
  // For the service only: its name in Windows. Several nodes on one computer need different ones
  std::string serviceName;
  // What is read at the start, without those that are not there
  std::vector<std::string> files;
  // To be opened in the Windows firewall
  std::vector<WindowsFirewall::Port> ports;
};

// Where a service with this command line would work. Throws if there is a mistake in the options
DaemonPlaces findDaemonPlaces(int argc, char* argv[]);
