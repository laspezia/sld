// Copyright (c) 2011-2016 The Cryptonote developers
// Copyright (c) 2014-2017 XDN-project developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#pragma once

#include <iostream>
#include <type_traits>

#include "Common/ProgramOptions.h"

namespace command_line
{
  template<typename T, bool required = false>
  struct arg_descriptor;

  template<typename T>
  struct arg_descriptor<T, false>
  {
    typedef T value_type;

    const char* name;
    const char* description;
    T default_value;
    bool not_use_default;
  };

  template<typename T>
  struct arg_descriptor<std::vector<T>, false>
  {
    typedef std::vector<T> value_type;

    const char* name;
    const char* description;
  };

  template<typename T>
  struct arg_descriptor<T, true>
  {
    static_assert(!std::is_same<T, bool>::value, "Boolean switch can't be required");

    typedef T value_type;

    const char* name;
    const char* description;
  };

  template<typename T>
  Common::ProgramOptions::typed_value<T, char>* make_semantic(const arg_descriptor<T, true>& /*arg*/)
  {
    return Common::ProgramOptions::value<T>()->required();
  }

  template<typename T>
  Common::ProgramOptions::typed_value<T, char>* make_semantic(const arg_descriptor<T, false>& arg)
  {
    auto semantic = Common::ProgramOptions::value<T>();
    if (!arg.not_use_default)
      semantic->default_value(arg.default_value);
    return semantic;
  }

  template<typename T>
  Common::ProgramOptions::typed_value<T, char>* make_semantic(const arg_descriptor<T, false>& arg, const T& def)
  {
    auto semantic = Common::ProgramOptions::value<T>();
    if (!arg.not_use_default)
      semantic->default_value(def);
    return semantic;
  }

  template<typename T>
  Common::ProgramOptions::typed_value<std::vector<T>, char>* make_semantic(const arg_descriptor<std::vector<T>, false>& /*arg*/)
  {
    auto semantic = Common::ProgramOptions::value< std::vector<T> >();
    semantic->default_value(std::vector<T>());
    return semantic;
  }

  template<typename T, bool required>
  void add_arg(Common::ProgramOptions::options_description& description, const arg_descriptor<T, required>& arg, bool unique = true)
  {
    if (unique && 0 != description.find_nothrow(arg.name, false))
    {
      std::cerr << "Argument already exists: " << arg.name << std::endl;
      return;
    }

    description.add_options()(arg.name, make_semantic(arg), arg.description);
  }

  template<typename T>
  void add_arg(Common::ProgramOptions::options_description& description, const arg_descriptor<T, false>& arg, const T& def, bool unique = true)
  {
    if (unique && 0 != description.find_nothrow(arg.name, false))
    {
      std::cerr << "Argument already exists: " << arg.name << std::endl;
      return;
    }

    description.add_options()(arg.name, make_semantic(arg, def), arg.description);
  }

  template<>
  inline void add_arg(Common::ProgramOptions::options_description& description, const arg_descriptor<bool, false>& arg, bool unique)
  {
    if (unique && 0 != description.find_nothrow(arg.name, false))
    {
      std::cerr << "Argument already exists: " << arg.name << std::endl;
      return;
    }

    description.add_options()(arg.name, Common::ProgramOptions::bool_switch(), arg.description);
  }

  inline Common::ProgramOptions::parsed_options parse_command_line(int argc, const char* const argv[],
    const Common::ProgramOptions::options_description& desc, bool allow_unregistered = false)
  {
    Common::ProgramOptions::command_line_parser parser(argc, argv);
    parser.options(desc);
    if (allow_unregistered)
    {
      parser.allow_unregistered();
    }
    return parser.run();
  }

  template<typename F>
  bool handle_error_helper(const Common::ProgramOptions::options_description& desc, F parser)
  {
    try
    {
      return parser();
    }
    catch (std::exception& e)
    {
      std::cerr << "Failed to parse arguments: " << e.what() << std::endl;
      std::cerr << desc << std::endl;
      return false;
    }
    catch (...)
    {
      std::cerr << "Failed to parse arguments: unknown exception" << std::endl;
      std::cerr << desc << std::endl;
      return false;
    }
  }

  template<typename T, bool required>
  bool has_arg(const Common::ProgramOptions::variables_map& vm, const arg_descriptor<T, required>& arg)
  {
    auto value = vm[arg.name];
    return !value.empty();
  }


  template<typename T, bool required>
  T get_arg(const Common::ProgramOptions::variables_map& vm, const arg_descriptor<T, required>& arg)
  {
    return vm[arg.name].template as<T>();
  }
 
  template<>
  inline bool has_arg<bool, false>(const Common::ProgramOptions::variables_map& vm, const arg_descriptor<bool, false>& arg)
  {
    return get_arg<bool, false>(vm, arg);
  }


  extern const arg_descriptor<bool> arg_help;
  extern const arg_descriptor<bool> arg_version;
  extern const arg_descriptor<std::string> arg_data_dir;
}
