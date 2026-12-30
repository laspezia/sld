// Copyright (c) 2011-2016 The Cryptonote developers
// Copyright (c) 2014-2017 XDN-project developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#pragma once

#include <cstdint>

namespace Common { namespace Console {

enum class Color : uint8_t {
  Default,

  Blue,
  Green,
  Red,
  Yellow,
  White,
  Cyan,
  Magenta,

  BrightBlue,
  BrightGreen,
  BrightRed,
  BrightYellow,
  BrightWhite,
  BrightCyan,
  BrightMagenta
};

void setTextColor(Color color);
bool isConsoleTty();
// There is a person at the keyboard. False if the input is a file, another program or nothing
bool isKeyboard();

// The thread in which this is made asks a person something. Another thread can tell it that there will be no answer: the read fails then
class Asking {
public:
  Asking();
  ~Asking();
  Asking(const Asking&) = delete;
  Asking& operator=(const Asking&) = delete;
  // It may be only on its way to the read, so this has to be repeated until it goes away
  void giveUp();

private:
  uintptr_t m_thread;
};

}}
