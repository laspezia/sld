#pragma once

#include <cstdint>
#include <string>
#include <vector>

// When a program begins to listen to other computers and the firewall has no rule for it, Windows opens a window and waits for somebody to press a button.
// The program writes the rule itself before that, and nobody is asked. In other systems there is nothing of the kind.
namespace WindowsFirewall {

struct Port {
  uint16_t number = 0;
  // Somebody may have opened it by hand for some addresses only. If there is a rule that names this port, it is left as it is
  bool isLeftToHands = false;
};

struct Outcome {
  bool isOpen = true;
  // For the log, empty if there is nothing to say
  std::string text;
};

// Lets other computers in to these TCP ports of this program. Only an administrator can do that; if Windows is set up to give an administrator
// their rights without a question, the program starts itself with them for a moment, otherwise it says what to do. It never asks and never throws.
Outcome open(const std::vector<Port>& ports);

// Takes the rules back, only those written by open()
void close(const std::vector<Port>& ports);

// The very first thing in main: the program has been started by open() to write the rules, and has to leave after that
bool isHelper(int argc, char* argv[], int& exitCode);

}
