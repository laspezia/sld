// A tiny test harness: no framework to update, one program per area.
#pragma once

#include <exception>
#include <functional>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace check {

struct Case {
  std::string name;
  std::function<void()> body;
};

inline std::vector<Case>& cases() {
  static std::vector<Case> all;
  return all;
}

inline int& failures() {
  static int count = 0;
  return count;
}

struct Register {
  Register(std::string name, std::function<void()> body) {
    cases().push_back({std::move(name), std::move(body)});
  }
};

inline void that(bool ok, const char* text, const char* file, int line) {
  if (!ok) {
    ++failures();
    std::cout << "    FAILED " << file << ':' << line << "  " << text << std::endl;
  }
}

template <typename Body>
bool throws(Body&& body) {
  try {
    body();
  } catch (const std::exception&) {
    return true;
  }
  return false;
}

inline int run() {
  for (const auto& test : cases()) {
    const int before = failures();
    try {
      test.body();
    } catch (const std::exception& e) {
      ++failures();
      std::cout << "    EXCEPTION " << e.what() << '\n';
    }
    std::cout << (failures() == before ? "ok    " : "FAIL  ") << test.name << std::endl;
  }
  std::cout << cases().size() << " cases, " << failures() << " failures\n";
  return failures() == 0 ? 0 : 1;
}

}  // namespace check

#define CHECK_JOIN2(a, b) a##b
#define CHECK_JOIN(a, b) CHECK_JOIN2(a, b)
#define TEST(name)                                                                        \
  static void CHECK_JOIN(test_, __LINE__)();                                              \
  static const check::Register CHECK_JOIN(reg_, __LINE__)(name, CHECK_JOIN(test_, __LINE__)); \
  static void CHECK_JOIN(test_, __LINE__)()
#define CHECK(expression) check::that(static_cast<bool>(expression), #expression, __FILE__, __LINE__)
