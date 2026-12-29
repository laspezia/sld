// The log of the programs under check. It is silent unless SOLDO_LOG is set to a level from 0 to 5.
#pragma once

#include <cstdlib>

#include "Logging/ConsoleLogger.h"
#include "Logging/LoggerGroup.h"

namespace check {

inline Logging::LoggerGroup& log() {
  static Logging::ConsoleLogger console;
  static Logging::LoggerGroup group;
  static const bool ready = [] {
    if (const char* level = std::getenv("SOLDO_LOG")) {
      group.setMaxLevel(static_cast<Logging::Level>(std::atoi(level)));
      console.setMaxLevel(static_cast<Logging::Level>(std::atoi(level)));
      group.addLogger(console);
    }
    return true;
  }();
  (void)ready;
  return group;
}

}  // namespace check
