#include "ProgramOptions.h"

#include <algorithm>

#include "StringTools.h"

namespace Common::ProgramOptions {

namespace detail {

bool parseBool(const std::string& text) {
  for (const char* yes : {"", "1", "true", "yes", "on"}) {
    if (text == yes) {
      return true;
    }
  }
  for (const char* no : {"0", "false", "no", "off"}) {
    if (text == no) {
      return false;
    }
  }
  throw error("'" + text + "' is neither true nor false");
}

}

typed_value<bool>* bool_switch() {
  auto* semantic = value<bool>()->default_value(false);
  semantic->isSwitch = true;
  return semantic;
}

// ---- description

options_description::easy_init& options_description::easy_init::operator()(const char* name, const char* description) {
  return (*this)(name, nullptr, description);
}

options_description::easy_init& options_description::easy_init::operator()(const char* name, const value_semantic* semantic,
    const char* description) {
  option_description option;
  option.semantic.reset(semantic);
  option.name = name;
  option.description = description;
  const size_t comma = option.name.find(',');
  if (comma != std::string::npos) {
    option.letter = option.name.at(comma + 1);
    option.name.resize(comma);
  }
  m_owner.m_options.push_back(std::move(option));
  return *this;
}

options_description& options_description::add(const options_description& group) {
  m_groups.push_back(group);
  return *this;
}

std::vector<const option_description*> options_description::all() const {
  std::vector<const option_description*> options;
  for (const option_description& option : m_options) {
    options.push_back(&option);
  }
  for (const options_description& group : m_groups) {
    const auto more = group.all();
    options.insert(options.end(), more.begin(), more.end());
  }
  return options;
}

void options_description::onlyInFull(const std::vector<std::string>& names) {
  for (option_description& option : m_options) {
    option.isOnlyInFull |= std::find(names.begin(), names.end(), option.name) != names.end();
  }
  for (options_description& group : m_groups) {
    group.onlyInFull(names);
  }
}

const option_description* options_description::find_nothrow(const std::string& name, bool approximately) const {
  const option_description* similar = nullptr;
  size_t count = 0;
  for (const option_description* option : all()) {
    if (option->name == name) {
      return option;
    }
    if (approximately && !name.empty() && !option->isOnlyInFull && option->name.starts_with(name)) {
      similar = option;
      ++count;
    }
  }
  return count == 1 ? similar : nullptr;
}

const option_description* options_description::findLetter(char letter) const {
  for (const option_description* option : all()) {
    if (option->letter == letter) {
      return option;
    }
  }
  return nullptr;
}

namespace {

std::string title(const option_description& option) {
  std::string text = "  ";
  if (option.letter != 0) {
    text += std::string("-") + option.letter + " [ --" + option.name + " ]";
  } else {
    text += "--" + option.name;
  }
  if (option.semantic && !option.semantic->isSwitch) {
    text += " arg";
    const std::string byDefault = option.semantic->defaultText();
    if (!byDefault.empty()) {
      text += " (=" + byDefault + ")";
    }
  }
  return text;
}

constexpr size_t LINE = 100;
constexpr size_t MAX_TITLE = 40;

}

size_t options_description::nameWidth() const {
  size_t width = 0;
  for (const option_description* option : all()) {
    width = std::max(width, title(*option).size());
  }
  return std::min(width, MAX_TITLE) + 2;
}

void options_description::print(std::ostream& out, size_t width) const {
  if (!m_caption.empty()) {
    out << m_caption << ":\n";
  }
  for (const option_description& option : m_options) {
    const std::string name = title(option);
    out << name;
    size_t column = name.size();
    if (column >= width) {
      out << '\n';
      column = 0;
    }
    for (const std::string& word : split(option.description, " ", true)) {
      if (column + word.size() + 1 > LINE && column > width) {
        out << '\n';
        column = 0;
      }
      const size_t gap = column < width ? width - column : 1;
      out << std::string(gap, ' ') << word;
      column += gap + word.size();
    }
    out << '\n';
  }
  for (const options_description& group : m_groups) {
    out << '\n';
    group.print(out, width);
  }
}

std::ostream& operator<<(std::ostream& out, const options_description& options) {
  options.print(out, options.nameWidth());
  return out;
}

positional_options_description& positional_options_description::add(const char* name, int count) {
  if (count < 0) {
    m_rest = name;
  } else {
    m_names.insert(m_names.end(), static_cast<size_t>(count), name);
  }
  return *this;
}

const std::string* positional_options_description::name(size_t position) const {
  if (position < m_names.size()) {
    return &m_names[position];
  }
  return m_rest.empty() ? nullptr : &m_rest;
}

// ---- command line

parsed_options command_line_parser::run() const {
  parsed_options parsed{m_description, {}};
  size_t position = 0;
  bool onlyWords = false;  // after "--"

  const auto isWord = [](const std::string& text) {
    // "-5" and "-" are values
    return text.size() < 2 || text[0] != '-' || (text[1] >= '0' && text[1] <= '9');
  };

  for (size_t i = 0; i < m_words.size(); ++i) {
    const std::string& word = m_words[i];
    if (!onlyWords && word == "--") {
      onlyWords = true;
      continue;
    }

    if (onlyWords || isWord(word)) {
      const std::string* name = m_positional.name(position++);
      const option_description* option = name == nullptr ? nullptr : m_description->find_nothrow(*name, false);
      if (option != nullptr) {
        if (!parsed.items.empty() && parsed.items.back().option == option) {
          parsed.items.back().tokens.push_back(word);
        } else {
          parsed.items.push_back({option, {word}});
        }
      } else if (!m_allowUnknown) {
        throw error("'" + word + "' does not belong to any option");
      }
      continue;
    }

    const bool isLong = word.starts_with("--");
    const size_t equals = isLong ? word.find('=') : std::string::npos;
    const std::string name = isLong ? word.substr(2, equals == std::string::npos ? equals : equals - 2) : word.substr(1, 1);
    const option_description* option = isLong ? m_description->find_nothrow(name, true) : m_description->findLetter(word[1]);
    if (option == nullptr) {
      if (m_allowUnknown) {
        continue;
      }
      throw error("there is no option '" + word.substr(0, equals) + "'");
    }

    Tokens tokens;
    if (equals != std::string::npos) {
      tokens.push_back(word.substr(equals + 1));
    } else if (!isLong && word.size() > 2) {
      tokens.push_back(word.substr(2));
    }

    if (!option->semantic || option->semantic->isSwitch) {
      if (tokens.empty() && option->semantic) {
        tokens.push_back("true");
      } else if (!option->semantic && !tokens.empty()) {
        throw error("option '--" + option->name + "' has no value");
      }
    } else {
      if (tokens.empty() && i + 1 < m_words.size() && isWord(m_words[i + 1])) {
        tokens.push_back(m_words[++i]);
      }
      while (option->semantic->isMultitoken && i + 1 < m_words.size() && isWord(m_words[i + 1])) {
        tokens.push_back(m_words[++i]);
      }
      if (tokens.empty()) {
        throw error("option '--" + option->name + "' needs a value");
      }
    }
    parsed.items.push_back({option, std::move(tokens)});
  }
  return parsed;
}

parsed_options parse_command_line(int argc, const char* const argv[], const options_description& description) {
  return command_line_parser(argc, argv).options(description).run();
}

// ---- file

parsed_options parse_config_file(std::istream& file, const options_description& description) {
  parsed_options parsed{&description, {}};
  std::string line;
  for (size_t number = 1; std::getline(file, line); ++number) {
    if (number == 1 && line.starts_with("\xEF\xBB\xBF")) {
      line.erase(0, 3);  // Notepad puts it there
    }
    const size_t comment = line.find('#');
    if (comment != std::string::npos) {
      line.resize(comment);
    }
    trim(line);
    if (line.empty()) {
      continue;
    }

    const size_t equals = line.find('=');
    std::string name = line.substr(0, equals);
    std::string value = equals == std::string::npos ? std::string() : line.substr(equals + 1);
    trim(name);
    trim(value);
    const std::string place = "line " + std::to_string(number) + " of the settings file: ";
    const option_description* option = description.find_nothrow(name, false);
    if (option == nullptr) {
      throw error(place + "there is no option '" + name + "'");
    }
    if (equals == std::string::npos && option->semantic && !option->semantic->isSwitch) {
      throw error(place + "'" + name + "' needs a value");
    }
    parsed.items.push_back({option, {value}});
  }
  return parsed;
}

// ---- values

const variable_value& variables_map::operator[](const std::string& name) const {
  static const variable_value none;
  const auto found = m_values.find(name);
  return found == m_values.end() ? none : found->second;
}

void store(const parsed_options& parsed, variables_map& variables) {
  std::map<std::string, variable_value> fresh;
  for (const parsed_options::Item& item : parsed.items) {
    const option_description& option = *item.option;
    try {
      std::any value = option.semantic ? option.semantic->parse(item.tokens) : std::any(std::string());
      const auto [place, added] = fresh.try_emplace(option.name, variable_value(value, false));
      if (!added && option.semantic) {
        option.semantic->append(place->second.m_value, value);
      }
    } catch (const error& e) {
      throw error("option '--" + option.name + "': " + e.what());
    }
  }

  for (auto& [name, value] : fresh) {
    const auto known = variables.m_values.find(name);
    if (known == variables.m_values.end() || known->second.m_isDefault) {
      variables.m_values[name] = std::move(value);
      continue;
    }
    const option_description* option = parsed.description->find_nothrow(name, false);
    if (option->semantic && option->semantic->isComposing) {
      option->semantic->append(known->second.m_value, value.m_value);
    }
  }

  for (const option_description* option : parsed.description->all()) {
    if (!option->semantic) {
      continue;
    }
    if (variables.m_values.count(option->name) == 0) {
      std::any byDefault = option->semantic->defaultValue();
      if (byDefault.has_value()) {
        variables.m_values[option->name] = variable_value(std::move(byDefault), true);
      }
    }
    if (option->semantic->isRequired) {
      variables.m_required.push_back(option->name);
    }
  }
}

void notify(const variables_map& variables) {
  for (const std::string& name : variables.m_required) {
    if (variables.m_values.count(name) == 0) {
      throw error("option '--" + name + "' is required");
    }
  }
}

}
