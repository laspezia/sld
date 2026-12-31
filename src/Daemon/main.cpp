#include "Daemon.h"

int main(int argc, char* argv[]) {
#ifdef _WIN32
  int exitCode = 0;
  if (WindowsFirewall::isHelper(argc, argv, exitCode)) {
    return exitCode;
  }
#endif
  return runDaemon(argc, argv, DaemonHost());
}
