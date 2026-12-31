#pragma once

#include <functional>
#include <string>
#include <vector>

#include "WindowsFirewall/WindowsFirewall.h"

// A program as a service of Windows: it puts itself in and takes itself out, works under an account of its own that Windows makes for it, and has
// rights only to what is named to it. The node (slddsvc) and the wallet (sldw service) are such services.
namespace WindowsService {

// Tells how to stop the work. Called once, when the work has really begun
using OnRunning = std::function<void(std::function<void()> stop)>;

struct Places {
  // The files the service has to read. The program itself need not be named
  std::vector<std::string> files;
  // Everything in it may be read, changed and deleted by the service
  std::string folder;
  std::string log;
  // Other computers come to these. They are opened in the firewall when the service is put in or started by hand: the service itself has no rights to that
  std::vector<WindowsFirewall::Port> ports;
};

struct Service {
  // As Windows knows it, the account is NT SERVICE\<name>
  std::string name;
  std::string title;
  std::string text;
  // For what is said to people: "The node works."
  std::string who;
  // How it is called: "slddsvc", "sldw service"
  std::string call;
  // What has to follow the command to mean this very service: " --config-file D:\two.conf". Nothing if there is only one
  std::string tail;
  // What to do if the name is taken by another copy of the program
  std::string another;
  // What stands before the options in the command line of the service: "run", "service run"
  std::vector<std::string> words;
  // What usually hinders the start
  std::string advice;

  // Returns the exit code. It is called in the folder of the program: Windows starts services in its own one
  std::function<int(const std::vector<std::string>& options, const OnRunning& onRunning)> work;
  // Makes the options fit for the service, before it is put in: another folder, another account, nobody to ask. Throws if they will not do
  std::function<std::vector<std::string>(const std::vector<std::string>& options)> prepare;
  // Where everything is, by the options that were made fit. Called in the folder of the program
  std::function<Places(const std::vector<std::string>& options)> places;
  // Said after it has been put in
  std::function<std::string(const Places&)> farewell;
  // After it has been taken out, there may be something to clean up
  std::function<void(const std::vector<std::string>& options)> removed;
};

std::string programPath();

// "install", "uninstall", "start", "stop", "status" or "run". False: there is no such command or it is called wrongly. Throws with a text for people
bool execute(const Service& service, const std::string& command, const std::vector<std::string>& options, int& exitCode);

// Only this computer can read it, but any program on it: the rights to the file have to do the rest
std::string protect(const std::string& secret);
std::string unprotect(const std::string& hidden);
// The file will be seen only by administrators, the system, the one who calls this and the service (if it is installed)
void hideFile(const std::string& path);

}
