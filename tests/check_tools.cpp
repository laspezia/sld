// Our own replacements of library parts: options of a program and a set with several indexes.
#include <algorithm>
#include <random>
#include <sstream>
#include <stdexcept>
#include <tuple>

#include "Common/MultiIndex.h"
#include "Common/ProgramOptions.h"
#include "check.h"

namespace po = Common::ProgramOptions;

// Stops the case: the rest makes no sense, and there would be thousands of the same
#define REQUIRE(expression) do { if (!(expression)) throw std::runtime_error(#expression); } while (false)

namespace {

struct Options {
  po::options_description description;

  Options() {
    description.add_options()
      ("help,h", "show help")
      ("quiet", po::bool_switch(), "")
      ("port", po::value<uint16_t>()->default_value(80), "")
      ("folder", po::value<std::string>(), "")
      ("node", po::value<std::vector<std::string>>()->composing()->multitoken(), "");
  }

  po::variables_map parse(std::vector<const char*> words, const std::string& file = std::string()) const {
    words.insert(words.begin(), "program");
    po::variables_map values;
    po::store(po::parse_command_line(static_cast<int>(words.size()), words.data(), description), values);
    std::istringstream stream(file);
    po::store(po::parse_config_file(stream, description), values);
    po::notify(values);
    return values;
  }

  bool refuses(std::vector<const char*> words, const std::string& file = std::string()) const {
    try {
      parse(std::move(words), file);
      return false;
    } catch (const po::error&) {
      return true;
    }
  }
};

using Strings = std::vector<std::string>;

struct Item {
  int id;
  int group;
  int height;

  bool isEven() const { return group % 2 == 0; }
  auto operator<=>(const Item&) const = default;
};

// Different keys with the same hash are common.
struct WeakHash {
  size_t operator()(int value) const { return static_cast<size_t>(value) % 5; }
};

struct ByNumber {};
struct ById {};
struct ByGroup {};
struct ByHeight {};
struct ByEven {};

using Items = Common::MultiIndex<Item,
  Common::Sequence<ByNumber>,
  Common::HashedUnique<ById, &Item::id, WeakHash>,
  Common::Hashed<ByGroup, &Item::group, WeakHash>,
  Common::Ordered<ByHeight, &Item::height>,
  Common::Hashed<ByEven, &Item::isEven>>;

template <typename Range>
std::vector<Item> sorted(const Range& range) {
  std::vector<Item> items(range.first, range.second);
  std::sort(items.begin(), items.end());
  return items;
}

template <typename Condition>
std::vector<Item> chosen(const std::vector<Item>& model, Condition condition) {
  std::vector<Item> items;
  std::copy_if(model.begin(), model.end(), std::back_inserter(items), condition);
  std::sort(items.begin(), items.end());
  return items;
}

// The same work is done on a plain list
bool agrees(const Items& items, const std::vector<Item>& model, const Item& x) {
  const auto& heights = items.get<ByHeight>();
  return items.size() == model.size() && std::equal(items.begin(), items.end(), model.begin(), model.end()) &&
    std::is_sorted(heights.begin(), heights.end(), [](const Item& a, const Item& b) { return a.height < b.height; }) &&
    sorted(items.get<ByGroup>().equal_range(x.group)) == chosen(model, [&](const Item& i) { return i.group == x.group; }) &&
    sorted(items.get<ByEven>().equal_range(x.isEven())) == chosen(model, [&](const Item& i) { return i.isEven() == x.isEven(); }) &&
    sorted(std::pair(heights.lower_bound(x.height), heights.end())) == chosen(model, [&](const Item& i) { return i.height >= x.height; }) &&
    sorted(std::pair(heights.upper_bound(x.height), heights.end())) == chosen(model, [&](const Item& i) { return i.height > x.height; }) &&
    sorted(items.get<ById>().equal_range(x.id)) == chosen(model, [&](const Item& i) { return i.id == x.id; });
}

}

TEST("options are read from the command line") {
  const Options options;
  const auto values = options.parse({"--quiet", "--port=5", "--folder", "a b", "--node", "x", "y:1", "--node=z", "-h"});
  REQUIRE(values["quiet"].as<bool>());
  REQUIRE(values["port"].as<uint16_t>() == 5);
  REQUIRE(values["folder"].as<std::string>() == "a b");
  REQUIRE((values["node"].as<Strings>() == Strings{"x", "y:1", "z"}));
  REQUIRE(values.count("help") == 1);

  const auto none = options.parse({});
  REQUIRE(!none["quiet"].as<bool>());
  REQUIRE(none["port"].as<uint16_t>() == 80 && none["port"].defaulted());
  REQUIRE(none.count("folder") == 0 && none.count("node") == 0 && none.count("help") == 0);
  REQUIRE(options.parse({"--fold", "short name"})["folder"].as<std::string>() == "short name");
}

TEST("mistakes in options are noticed") {
  const Options options;
  REQUIRE(options.refuses({"--prot", "5"}));
  REQUIRE(options.refuses({"word"}));
  REQUIRE(options.refuses({"--port", "70000"}));
  REQUIRE(options.refuses({"--port", "5x"}));
  REQUIRE(options.refuses({"--port", "5", "--port", "6"}));
  REQUIRE(options.refuses({"--folder"}));
  REQUIRE(options.refuses({"--folder", "--quiet"}));
  REQUIRE(options.refuses({}, "prot=5"));
  REQUIRE(options.refuses({}, "port"));
}

TEST("a new option does not spoil the abbreviations people have in their scripts") {
  po::options_description options;
  options.add_options()("wallet-file", po::value<std::string>(), "")("wallet-number", po::value<uint32_t>(), "");
  const char* const words[] = {"program", "--wallet", "w"};
  CHECK(check::throws([&] { po::command_line_parser(3, words).options(options).run(); }));
  po::options_description all;
  all.add(options);
  all.onlyInFull({"wallet-number"});
  po::variables_map given;
  po::store(po::command_line_parser(3, words).options(all).run(), given);
  CHECK(given["wallet-file"].as<std::string>() == "w" && given.count("wallet-number") == 0);
  const char* const inFull[] = {"program", "--wallet-number", "2"};
  po::variables_map other;
  po::store(po::command_line_parser(3, inFull).options(all).run(), other);
  CHECK(other["wallet-number"].as<uint32_t>() == 2);
}

TEST("the command line is stronger than the file, lists add up") {
  const Options options;
  const std::string file = "\xEF\xBB\xBF# a comment\r\n\r\n port = 7 # the rest\r\nfolder=C:\\my files\r\nnode=b\nnode=c\nquiet=1\n";
  auto values = options.parse({"--port", "5", "--node", "a"}, file);
  REQUIRE(values["port"].as<uint16_t>() == 5);
  REQUIRE(values["folder"].as<std::string>() == "C:\\my files");
  REQUIRE((values["node"].as<Strings>() == Strings{"a", "b", "c"}));
  REQUIRE(values["quiet"].as<bool>());
  REQUIRE(options.parse({}, file)["port"].as<uint16_t>() == 7);
  REQUIRE(!options.parse({}, "quiet=0")["quiet"].as<bool>());
}

TEST("words without a name go to their option") {
  po::options_description description;
  description.add_options()("command", po::value<Strings>(), "")("level", po::value<int>(), "");
  po::positional_options_description positional;
  positional.add("command", -1);
  const char* words[] = {"program", "send", "5", "--level", "-1", "address"};
  po::variables_map values;
  po::store(po::command_line_parser(6, words).options(description).positional(positional).run(), values);
  REQUIRE((values["command"].as<Strings>() == Strings{"send", "5", "address"}));
  REQUIRE(values["level"].as<int>() == -1);
}

TEST("a set finds its values by every index after any changes") {
  std::mt19937 generator(5);
  const auto random = [&](int below) { return static_cast<int>(generator() % below); };
  for (int round = 0; round < 20; ++round) {
    Items items;
    std::vector<Item> model;
    const auto known = [&](int id) { return std::find_if(model.begin(), model.end(), [&](const Item& i) { return i.id == id; }); };

    for (int step = 0; step < 2000; ++step) {
      const Item x{random(100), random(12), random(40)};
      const int action = random(100);
      if (action < 45) {
        const bool added = action < 30 ? items.get<ByNumber>().push_back(x).second : items.get<ById>().insert(x).second;
        REQUIRE(added == (known(x.id) == model.end()));
        if (added) {
          model.push_back(x);
        }
      } else if (action < 55) {
        const auto found = items.get<ById>().find(x.id);
        REQUIRE((found == items.get<ById>().end()) == (known(x.id) == model.end()));
        if (known(x.id) != model.end()) {
          REQUIRE(items.project<ByNumber>(found) - items.begin() == known(x.id) - model.begin());
          items.get<ById>().erase(found);
          model.erase(known(x.id));
        }
      } else if (action < 60) {
        const size_t before = model.size();
        std::erase_if(model, [&](const Item& i) { return i.group == x.group; });
        REQUIRE(items.get<ByGroup>().erase(x.group) == before - model.size());
      } else if (action < 95 && !model.empty()) {
        const int number = random(static_cast<int>(model.size()));
        const auto place = items.begin() + number;
        Item changed = x;
        if (action < 90) {
          changed.id = place->id;
        }
        const bool clash = known(changed.id) != model.end() && known(changed.id) - model.begin() != number;
        if (action % 2 == 0) {
          REQUIRE(items.replace(place, changed) == !clash);
          if (!clash) {
            model[number] = changed;
          }
        } else {
          // A changed value that clashes with another one is removed
          const auto same = items.project<ByHeight>(place);
          REQUIRE(items.get<ByHeight>().modify(same, [&](Item& i) { i = changed; }) == !clash);
          if (clash) {
            model.erase(model.begin() + number);
          } else {
            model[number] = changed;
          }
        }
      } else if (action < 98) {
        Items copy = items;
        Items moved = std::move(items);
        items = copy;
        swap(items, moved);
      } else if (random(20) == 0) {
        items.clear();
        model.clear();
      }
      REQUIRE(agrees(items, model, x));
    }
  }
}

TEST("equal values may be changed one after another") {
  Items items;
  for (int id = 0; id < 30; ++id) {
    items.push_back({id, id % 3 * 5, id % 2});  // all groups have the same hash
  }
  const auto ids = [&](auto range) {
    std::vector<int> result;
    for (auto it = range.first; it != range.second; ++it) {
      result.push_back(it->id);
    }
    return result;
  };
  const std::vector<int> group = ids(items.get<ByGroup>().equal_range(5));
  REQUIRE(group.size() == 10);
  const auto range = items.get<ByGroup>().equal_range(5);
  size_t changed = 0;
  for (auto it = range.first; it != range.second; ++it) {
    REQUIRE(++changed <= group.size());
    Item item = *it;
    item.height += 10;
    if (changed % 2 == 0) {
      REQUIRE(items.get<ByGroup>().replace(it, item));
    } else {
      REQUIRE(items.get<ByGroup>().modify(it, [](Item& value) { value.height += 10; }));
    }
  }
  CHECK(changed == group.size() && ids(items.get<ByGroup>().equal_range(5)) == group);
  CHECK(items.get<ByHeight>().count(10) + items.get<ByHeight>().count(11) == group.size());

  // The same by an index with an order
  const std::vector<int> high = ids(items.get<ByHeight>().equal_range(10));
  const auto highRange = items.get<ByHeight>().equal_range(10);
  changed = 0;
  for (auto it = highRange.first; it != highRange.second; ++it) {
    REQUIRE(++changed <= high.size());
    Item item = *it;
    item.group = 7;
    REQUIRE(items.get<ByHeight>().replace(it, item));
  }
  CHECK(changed == high.size() && ids(items.get<ByHeight>().equal_range(10)) == high && items.get<ByGroup>().count(7) == high.size());
}

int main() { return check::run(); }
