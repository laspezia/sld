// The options of a program: from the command line and from a settings file. The names are those of Boost.ProgramOptions,
// which this has replaced, only what we use is here.
#pragma once

#include <any>
#include <charconv>
#include <istream>
#include <map>
#include <memory>
#include <ostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace Common::ProgramOptions {

class error : public std::runtime_error {
public:
  using std::runtime_error::runtime_error;
};

using Tokens = std::vector<std::string>;

namespace detail {

template <typename T>
struct IsVector : std::false_type {};
template <typename T>
struct IsVector<std::vector<T>> : std::true_type {};

bool parseBool(const std::string& text);

template <typename T>
T parse(const std::string& text) {
  if constexpr (std::is_same_v<T, std::string>) {
    return text;
  } else if constexpr (std::is_same_v<T, bool>) {
    return parseBool(text);
  } else {
    static_assert(std::is_integral_v<T>);
    T value{};
    const auto [end, result] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (result != std::errc() || end != text.data() + text.size()) {
      throw error("'" + text + "' is not a suitable number");
    }
    return value;
  }
}

}

class value_semantic {
public:
  virtual ~value_semantic() = default;

  virtual std::any parse(const Tokens& tokens) const = 0;
  // Adds the values of the second to the first
  virtual void append(std::any& value, const std::any& more) const = 0;
  virtual std::any defaultValue() const = 0;
  virtual std::string defaultText() const = 0;

  bool isSwitch = false;      // no value in the command line, the name alone means true
  bool isMultitoken = false;  // all the words up to the next option are values
  bool isComposing = false;   // values from several places add up, otherwise the first place wins
  bool isRequired = false;
};

template <typename T, typename = char>
class typed_value : public value_semantic {
public:
  typed_value* default_value(const T& value) {
    m_default = value;
    return this;
  }
  typed_value* required() { isRequired = true; return this; }
  typed_value* composing() { isComposing = true; return this; }
  typed_value* multitoken() { isMultitoken = true; return this; }

  std::any parse(const Tokens& tokens) const override {
    if constexpr (detail::IsVector<T>::value) {
      T values;
      for (const std::string& token : tokens) {
        values.push_back(detail::parse<typename T::value_type>(token));
      }
      return values;
    } else {
      if (tokens.size() != 1) {
        throw error("one value is expected");
      }
      return detail::parse<T>(tokens[0]);
    }
  }

  void append(std::any& value, const std::any& more) const override {
    if constexpr (detail::IsVector<T>::value) {
      T& values = std::any_cast<T&>(value);
      const T& added = std::any_cast<const T&>(more);
      values.insert(values.end(), added.begin(), added.end());
    } else {
      throw error("it is given twice");
    }
  }

  std::any defaultValue() const override { return m_default; }

  std::string defaultText() const override {
    std::ostringstream text;
    if constexpr (!detail::IsVector<T>::value) {
      if (m_default.has_value()) {
        text << std::any_cast<const T&>(m_default);
      }
    }
    return text.str();
  }

private:
  std::any m_default;
};

template <typename T>
typed_value<T>* value() { return new typed_value<T>(); }

typed_value<bool>* bool_switch();

struct option_description {
  std::string name;
  char letter = 0;
  std::shared_ptr<const value_semantic> semantic;  // none: only the presence matters
  std::string description;
  bool isOnlyInFull = false;
};

class options_description {
public:
  class easy_init {
  public:
    explicit easy_init(options_description& owner) : m_owner(owner) {}
    // "name" or "name,n" with the letter for one dash
    easy_init& operator()(const char* name, const char* description);
    easy_init& operator()(const char* name, const value_semantic* semantic, const char* description = "");

  private:
    options_description& m_owner;
  };

  options_description() = default;
  explicit options_description(const std::string& caption) : m_caption(caption) {}

  easy_init add_options() { return easy_init(*this); }
  options_description& add(const options_description& group);

  // These are not found by the beginning of the name. A new option would otherwise make a beginning ambiguous that people have in their scripts
  void onlyInFull(const std::vector<std::string>& names);

  // By the full name, or by its unique beginning
  const option_description* find_nothrow(const std::string& name, bool approximately) const;
  const option_description* findLetter(char letter) const;
  std::vector<const option_description*> all() const;

  friend std::ostream& operator<<(std::ostream& out, const options_description& options);

private:
  void print(std::ostream& out, size_t width) const;
  size_t nameWidth() const;

  std::string m_caption;
  std::vector<option_description> m_options;
  std::vector<options_description> m_groups;
};

class positional_options_description {
public:
  // The next words without a name belong to this option, -1 for all the rest
  positional_options_description& add(const char* name, int count);
  // nullptr: there is no place for so many words
  const std::string* name(size_t position) const;

private:
  std::vector<std::string> m_names;
  std::string m_rest;
};

struct parsed_options {
  struct Item {
    const option_description* option;
    Tokens tokens;
  };
  const options_description* description;
  std::vector<Item> items;
};

class command_line_parser {
public:
  command_line_parser(int argc, const char* const argv[]) : m_words(argv + (argc > 0 ? 1 : 0), argv + argc) {}

  command_line_parser& options(const options_description& description) { m_description = &description; return *this; }
  command_line_parser& positional(const positional_options_description& positional) { m_positional = positional; return *this; }
  // What is not described is passed by instead of being an error
  command_line_parser& allow_unregistered() { m_allowUnknown = true; return *this; }
  parsed_options run() const;

private:
  Tokens m_words;
  const options_description* m_description = nullptr;
  positional_options_description m_positional;
  bool m_allowUnknown = false;
};

parsed_options parse_command_line(int argc, const char* const argv[], const options_description& description);
// "name = value" in each line, # begins a comment
parsed_options parse_config_file(std::istream& file, const options_description& description);

class variable_value {
public:
  variable_value() = default;
  variable_value(std::any value, bool isDefault) : m_value(std::move(value)), m_isDefault(isDefault) {}

  template <typename T>
  const T& as() const { return std::any_cast<const T&>(m_value); }
  bool empty() const { return !m_value.has_value(); }
  bool defaulted() const { return m_isDefault; }

private:
  friend void store(const parsed_options& parsed, class variables_map& variables);

  std::any m_value;
  bool m_isDefault = false;
};

class variables_map {
public:
  const variable_value& operator[](const std::string& name) const;
  size_t count(const std::string& name) const { return m_values.count(name); }

private:
  friend void store(const parsed_options& parsed, variables_map& variables);
  friend void notify(const variables_map& variables);

  std::map<std::string, variable_value> m_values;
  std::vector<std::string> m_required;
};

// What has been stored earlier is stronger. Then the defaults fill the gaps.
void store(const parsed_options& parsed, variables_map& variables);
// Throws if something required is missing
void notify(const variables_map& variables);

}
