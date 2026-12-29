// One of several types. std::variant that also tells its present type, which the code of inputs and outputs asks for.
#pragma once

#include <typeinfo>
#include <variant>

namespace Common {

template <typename... Types>
class Variant : public std::variant<Types...> {
public:
  using Base = std::variant<Types...>;
  using Base::Base;
  using Base::operator=;

  const std::type_info& type() const {
    return std::visit([](const auto& value) -> const std::type_info& { return typeid(value); }, base());
  }

  Base& base() { return *this; }
  const Base& base() const { return *this; }
};

}
