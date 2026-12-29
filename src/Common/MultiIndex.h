// A set of values that can be found by several of their properties at once. It has replaced boost::multi_index and keeps its
// names; only what we use is here.
#pragma once

#include <algorithm>
#include <cstddef>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <list>
#include <set>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace Common {

// ---- What an index can be. Key is a pointer to a member or a method, or std::identity{} for the whole value.

// In the order of the key, equal ones in the order of their appearance
template <typename Tag, auto Key, typename Less = std::less<>>
struct Ordered {
  using tag = Tag;
};

// By an exact key, no order. No two values may have the same key if Unique
template <typename Tag, auto Key, typename Hash = void, bool Unique = false>
struct Hashed {
  using tag = Tag;
};

template <typename Tag, auto Key, typename Hash = void>
using HashedUnique = Hashed<Tag, Key, Hash, true>;

// By number, in the order of adding
template <typename Tag>
struct Sequence {
  using tag = Tag;
};

template <typename T, typename... Specs>
class MultiIndex;

namespace detail {

template <typename Node>
using Place = typename std::list<Node>::iterator;

template <typename T, auto Key>
decltype(auto) keyOf(const T& value) {
  return std::invoke(Key, value);
}

// The common part of the ordered and the hashed: a tree of places in the list of values
template <typename Owner, typename Node, typename T, size_t Number, typename Traits>
class TreeIndex {
public:
  using Tree = std::multiset<Place<Node>, typename Traits::Less>;
  using Position = typename Tree::iterator;

  class iterator {
  public:
    using iterator_category = std::bidirectional_iterator_tag;
    using value_type = T;
    using difference_type = std::ptrdiff_t;
    using pointer = const T*;
    using reference = const T&;

    iterator() = default;
    explicit iterator(Position position) : m_position(position) {}

    reference operator*() const { return (*m_position)->value; }
    pointer operator->() const { return &(*m_position)->value; }
    iterator& operator++() { ++m_position; return *this; }
    iterator& operator--() { --m_position; return *this; }
    iterator operator++(int) { iterator old = *this; ++m_position; return old; }
    iterator operator--(int) { iterator old = *this; --m_position; return old; }
    bool operator==(const iterator& other) const { return m_position == other.m_position; }

    Place<Node> place() const { return *m_position; }

  private:
    Position m_position;
  };
  using const_iterator = iterator;
  using reverse_iterator = std::reverse_iterator<iterator>;
  using const_reverse_iterator = reverse_iterator;
  using value_type = T;

  iterator begin() const { return iterator(tree().begin()); }
  iterator end() const { return iterator(tree().end()); }
  reverse_iterator rbegin() const { return reverse_iterator(end()); }
  reverse_iterator rend() const { return reverse_iterator(begin()); }
  size_t size() const { return m_tree.size(); }
  bool empty() const { return m_tree.empty(); }

  template <typename K>
  std::pair<iterator, iterator> equal_range(const K& key) const {
    const auto [from, to] = Traits::range(tree(), key);
    return {iterator(from), iterator(to)};
  }
  template <typename K>
  iterator find(const K& key) const {
    const auto [from, to] = Traits::range(tree(), key);
    return from == to ? end() : iterator(from);
  }
  template <typename K>
  size_t count(const K& key) const {
    const auto [from, to] = Traits::range(tree(), key);
    return static_cast<size_t>(std::distance(from, to));
  }
  template <typename K>
  iterator lower_bound(const K& key) const requires(Traits::isOrdered) { return iterator(tree().lower_bound(key)); }
  template <typename K>
  iterator upper_bound(const K& key) const requires(Traits::isOrdered) { return iterator(tree().upper_bound(key)); }

  std::pair<iterator, bool> insert(T value) {
    const auto [place, added] = m_owner->add(std::move(value), Number);
    return {iteratorAt(place), added};
  }
  iterator insert(iterator, T value) { return insert(std::move(value)).first; }

  // Returns the next one
  iterator erase(iterator where) {
    const iterator next = std::next(where);
    m_owner->remove(where.place());
    return next;
  }
  iterator erase(iterator from, iterator to) {
    while (from != to) {
      from = erase(from);
    }
    return to;
  }
  template <typename K>
  size_t erase(const K& key) requires(!std::is_convertible_v<K, iterator>) {
    const auto [from, to] = equal_range(key);
    const size_t erased = static_cast<size_t>(std::distance(from, to));
    erase(from, to);
    return erased;
  }

  // false: the new value clashes with another one, nothing has changed
  bool replace(iterator where, T value) { return m_owner->replaceAt(where.place(), std::move(value)); }
  // false: the changed value clashes with another one and has been removed
  template <typename Change>
  bool modify(iterator where, Change change) { return m_owner->modifyAt(where.place(), change); }

  iterator iterator_to(const T& value) const { return iteratorAt(Owner::placeOf(value)); }
  iterator iteratorAt(Place<Node> place) const { return iterator(std::get<Number>(place->positions)); }

private:
  friend Owner;

  // The iterators of a constant tree are of the same type
  Tree& tree() const { return const_cast<Tree&>(m_tree); }

  // The value it clashes with, if the index is unique
  bool clash(const T& value, const Node* except, Place<Node>& with) const {
    if constexpr (Traits::isUnique) {
      const auto [from, to] = Traits::range(tree(), Traits::key(value));
      for (auto it = from; it != to; ++it) {
        if (&**it != except) {
          with = *it;
          return true;
        }
      }
    }
    return false;
  }

  Position link(Place<Node> place) { return Traits::insert(m_tree, place); }
  void unlink(Position position) { m_tree.erase(position); }

  static bool isKeyTheSame(const T& before, const T& after) { return Traits::equal(Traits::key(before), Traits::key(after)); }

  // The key has been changed in its place. The iterators to it stay good.
  void restore(Place<Node> place) {
    Position& position = std::get<Number>(place->positions);
    if (Traits::isInOrder(m_tree, position)) {
      return;
    }
    auto handle = m_tree.extract(position);
    position = Traits::insertNode(m_tree, std::move(handle));
  }

  void swapContents(TreeIndex& other) { m_tree.swap(other.m_tree); }
  void forgetAll() { m_tree.clear(); }

  Owner* m_owner = nullptr;
  Tree m_tree;
};

template <typename Node, typename T, auto Key, typename Compare>
struct OrderedTraits {
  static constexpr bool isOrdered = true;
  static constexpr bool isUnique = false;

  struct Less {
    using is_transparent = void;
    bool operator()(const Place<Node>& a, const Place<Node>& b) const { return Compare()(keyOf<T, Key>(a->value), keyOf<T, Key>(b->value)); }
    template <typename K>
    bool operator()(const Place<Node>& a, const K& b) const { return Compare()(keyOf<T, Key>(a->value), b); }
    template <typename K>
    bool operator()(const K& a, const Place<Node>& b) const { return Compare()(a, keyOf<T, Key>(b->value)); }
  };

  static decltype(auto) key(const T& value) { return keyOf<T, Key>(value); }
  template <typename K>
  static bool equal(const K& a, const K& b) { return !Compare()(a, b) && !Compare()(b, a); }

  template <typename Tree, typename K>
  static auto range(Tree& tree, const K& key) { return tree.equal_range(key); }
  template <typename Tree>
  static auto insert(Tree& tree, Place<Node> place) { return tree.insert(place); }
  template <typename Tree, typename Handle>
  static auto insertNode(Tree& tree, Handle handle) { return tree.insert(std::move(handle)); }

  template <typename Tree, typename Position>
  static bool isInOrder(Tree& tree, Position position) {
    const Less less;
    return (position == tree.begin() || !less(*position, *std::prev(position))) &&
      (std::next(position) == tree.end() || !less(*std::next(position), *position));
  }
};

// A tree by the hash. Different keys may have the same hash, so the values with equal keys are kept side by side.
template <typename Node, typename T, auto Key, typename HashOrVoid, bool Unique>
struct HashedTraits {
  static constexpr bool isOrdered = false;
  static constexpr bool isUnique = Unique;

  using KeyType = std::remove_cvref_t<decltype(keyOf<T, Key>(std::declval<const T&>()))>;
  using Hash = std::conditional_t<std::is_void_v<HashOrVoid>, std::hash<KeyType>, HashOrVoid>;

  struct Raw {
    size_t number;
  };
  static size_t hashOf(const Place<Node>& place) { return Hash()(keyOf<T, Key>(place->value)); }

  struct Less {
    using is_transparent = void;
    bool operator()(const Place<Node>& a, const Place<Node>& b) const { return hashOf(a) < hashOf(b); }
    bool operator()(const Place<Node>& a, const Raw& b) const { return hashOf(a) < b.number; }
    bool operator()(const Raw& a, const Place<Node>& b) const { return a.number < hashOf(b); }
  };

  static decltype(auto) key(const T& value) { return keyOf<T, Key>(value); }
  static bool same(const Place<Node>& place, const KeyType& key) { return keyOf<T, Key>(place->value) == key; }
  static bool equal(const KeyType& a, const KeyType& b) { return a == b; }

  template <typename Tree>
  static auto range(Tree& tree, const KeyType& key) {
    auto [from, to] = tree.equal_range(Raw{Hash()(key)});
    while (from != to && !same(*from, key)) {
      ++from;
    }
    auto end = from;
    while (end != to && same(*end, key)) {
      ++end;
    }
    return std::pair(from, end);
  }

  template <typename Tree>
  static auto insert(Tree& tree, Place<Node> place) {
    const KeyType key = keyOf<T, Key>(place->value);
    const auto [from, to] = range(tree, key);
    return from == to ? tree.insert(place) : tree.insert(to, place);
  }
  template <typename Tree, typename Handle>
  static auto insertNode(Tree& tree, Handle handle) {
    const KeyType key = keyOf<T, Key>(handle.value()->value);
    const auto [from, to] = range(tree, key);
    return from == to ? tree.insert(std::move(handle)) : tree.insert(to, std::move(handle));
  }

  // A new key is looked for a new place: whether equal ones are near cannot be told by the neighbours when hashes coincide
  template <typename Tree, typename Position>
  static bool isInOrder(Tree&, Position) { return false; }
};

template <typename Owner, typename Node, typename T, size_t Number>
class SequenceIndex {
public:
  using Position = size_t;

  class iterator {
  public:
    using iterator_category = std::random_access_iterator_tag;
    using value_type = T;
    using difference_type = std::ptrdiff_t;
    using pointer = const T*;
    using reference = const T&;

    iterator() = default;
    iterator(const std::vector<Place<Node>>* places, size_t number) : m_places(places), m_number(number) {}

    reference operator*() const { return (*m_places)[m_number]->value; }
    pointer operator->() const { return &(*m_places)[m_number]->value; }
    reference operator[](difference_type n) const { return *(*this + n); }
    iterator& operator++() { ++m_number; return *this; }
    iterator& operator--() { --m_number; return *this; }
    iterator operator++(int) { iterator old = *this; ++m_number; return old; }
    iterator operator--(int) { iterator old = *this; --m_number; return old; }
    iterator& operator+=(difference_type n) { m_number += n; return *this; }
    iterator& operator-=(difference_type n) { m_number -= n; return *this; }
    friend iterator operator+(iterator it, difference_type n) { return it += n; }
    friend iterator operator+(difference_type n, iterator it) { return it += n; }
    friend iterator operator-(iterator it, difference_type n) { return it -= n; }
    friend difference_type operator-(const iterator& a, const iterator& b) { return static_cast<difference_type>(a.m_number - b.m_number); }
    bool operator==(const iterator& other) const { return m_number == other.m_number; }
    auto operator<=>(const iterator& other) const { return m_number <=> other.m_number; }

    Place<Node> place() const { return (*m_places)[m_number]; }

  private:
    const std::vector<Place<Node>>* m_places = nullptr;
    size_t m_number = 0;
  };
  using const_iterator = iterator;
  using value_type = T;

  iterator begin() const { return {&m_places, 0}; }
  iterator end() const { return {&m_places, m_places.size()}; }
  size_t size() const { return m_places.size(); }
  bool empty() const { return m_places.empty(); }
  void reserve(size_t count) { m_places.reserve(count); }
  const T& operator[](size_t number) const { return m_places[number]->value; }
  const T& back() const { return m_places.back()->value; }

  std::pair<iterator, bool> push_back(T value) {
    const auto [place, added] = m_owner->add(std::move(value), Number);
    return {iteratorAt(place), added};
  }
  iterator erase(iterator where) {
    const size_t number = std::get<Number>(where.place()->positions);
    m_owner->remove(where.place());
    return {&m_places, number};
  }
  bool replace(iterator where, T value) { return m_owner->replaceAt(where.place(), std::move(value)); }
  template <typename Change>
  bool modify(iterator where, Change change) { return m_owner->modifyAt(where.place(), change); }

  iterator iterator_to(const T& value) const { return iteratorAt(Owner::placeOf(value)); }
  iterator iteratorAt(Place<Node> place) const { return {&m_places, std::get<Number>(place->positions)}; }

private:
  friend Owner;

  bool clash(const T&, const Node*, Place<Node>&) const { return false; }
  Position link(Place<Node> place) {
    m_places.push_back(place);
    return m_places.size() - 1;
  }
  void unlink(Position position) {
    m_places.erase(m_places.begin() + static_cast<std::ptrdiff_t>(position));
    for (size_t i = position; i < m_places.size(); ++i) {
      std::get<Number>(m_places[i]->positions) = i;
    }
  }
  static bool isKeyTheSame(const T&, const T&) { return true; }
  void restore(Place<Node>) {}
  void swapContents(SequenceIndex& other) { m_places.swap(other.m_places); }
  void forgetAll() { m_places.clear(); }

  Owner* m_owner = nullptr;
  std::vector<Place<Node>> m_places;
};

template <typename Owner, typename Node, typename T, size_t Number, typename Spec>
struct IndexOf;

template <typename Owner, typename Node, typename T, size_t Number, typename Tag, auto Key, typename Less>
struct IndexOf<Owner, Node, T, Number, Ordered<Tag, Key, Less>> {
  using type = TreeIndex<Owner, Node, T, Number, OrderedTraits<Node, T, Key, Less>>;
};
template <typename Owner, typename Node, typename T, size_t Number, typename Tag, auto Key, typename Hash, bool Unique>
struct IndexOf<Owner, Node, T, Number, Hashed<Tag, Key, Hash, Unique>> {
  using type = TreeIndex<Owner, Node, T, Number, HashedTraits<Node, T, Key, Hash, Unique>>;
};
template <typename Owner, typename Node, typename T, size_t Number, typename Tag>
struct IndexOf<Owner, Node, T, Number, Sequence<Tag>> {
  using type = SequenceIndex<Owner, Node, T, Number>;
};

template <typename Tag, typename... Specs>
constexpr size_t numberOf() {
  size_t number = 0;
  size_t found = sizeof...(Specs);
  ((std::is_same_v<Tag, typename Specs::tag> ? void(found = number++) : void(number++)), ...);
  return found;
}

}

// The container itself behaves as its first index.
template <typename T, typename... Specs>
class MultiIndex {
  struct Node;
  template <typename Numbers>
  struct Indexes;
  template <size_t... Numbers>
  struct Indexes<std::index_sequence<Numbers...>> {
    using type = std::tuple<typename detail::IndexOf<MultiIndex, Node, T, Numbers, Specs>::type...>;
  };
  using IndexTuple = typename Indexes<std::index_sequence_for<Specs...>>::type;

  // The kinds of positions do not depend on the node being complete.
  template <typename Spec, size_t Number>
  using PositionOf = typename detail::IndexOf<MultiIndex, Node, T, Number, Spec>::type::Position;
  template <typename Numbers>
  struct Positions;
  template <size_t... Numbers>
  struct Positions<std::index_sequence<Numbers...>> {
    using type = std::tuple<PositionOf<Specs, Numbers>...>;
  };

  struct Node {
    T value;  // the first: iterator_to() finds the node by the address of the value
    typename std::list<Node>::iterator self;
    typename Positions<std::index_sequence_for<Specs...>>::type positions;
  };
  using Place = typename std::list<Node>::iterator;

  template <typename Tag>
  static constexpr size_t NUMBER = detail::numberOf<Tag, Specs...>();

public:
  template <size_t Number>
  using nth_index = std::tuple_element<Number, IndexTuple>;
  using value_type = T;
  using First = typename nth_index<0>::type;
  using iterator = typename First::iterator;
  using const_iterator = iterator;

  MultiIndex() { own(); }
  MultiIndex(const MultiIndex& other) : MultiIndex() {
    for (const Node& node : other.m_nodes) {
      add(node.value, 0);
    }
  }
  MultiIndex(MultiIndex&& other) : MultiIndex() { swap(other); }
  MultiIndex& operator=(MultiIndex other) {
    swap(other);
    return *this;
  }
  void swap(MultiIndex& other) {
    m_nodes.swap(other.m_nodes);
    forEachIndex([&]<size_t Number>() { std::get<Number>(m_indexes).swapContents(std::get<Number>(other.m_indexes)); });
  }
  friend void swap(MultiIndex& a, MultiIndex& b) { a.swap(b); }

  template <typename Tag>
  auto& get() { return std::get<NUMBER<Tag>>(m_indexes); }
  template <typename Tag>
  const auto& get() const { return std::get<NUMBER<Tag>>(m_indexes); }
  template <size_t Number>
  auto& get() { return std::get<Number>(m_indexes); }
  template <size_t Number>
  const auto& get() const { return std::get<Number>(m_indexes); }

  // The same value in another index
  template <typename Tag, typename Iterator>
  auto project(Iterator where) const { return get<Tag>().iteratorAt(where.place()); }

  iterator begin() const { return first().begin(); }
  iterator end() const { return first().end(); }
  size_t size() const { return m_nodes.size(); }
  bool empty() const { return m_nodes.empty(); }
  void clear() {
    forEachIndex([&]<size_t Number>() { std::get<Number>(m_indexes).forgetAll(); });
    m_nodes.clear();
  }

  template <typename K>
  iterator find(const K& key) const { return first().find(key); }
  template <typename K>
  size_t count(const K& key) const { return first().count(key); }
  std::pair<iterator, bool> insert(T value) { return first().insert(std::move(value)); }
  template <typename... Args>
  std::pair<iterator, bool> emplace(Args&&... args) { return insert(T(std::forward<Args>(args)...)); }
  iterator insert(iterator, T value) { return first().insert(std::move(value)).first; }
  std::pair<iterator, bool> push_back(T value) { return first().push_back(std::move(value)); }
  template <typename Where>
  auto erase(const Where& where) { return first().erase(where); }
  bool replace(iterator where, T value) { return first().replace(where, std::move(value)); }
  template <typename Change>
  bool modify(iterator where, Change change) { return first().modify(where, change); }

private:
  template <typename, typename, typename, size_t, typename>
  friend class detail::TreeIndex;
  template <typename, typename, typename, size_t>
  friend class detail::SequenceIndex;

  First& first() { return std::get<0>(m_indexes); }
  const First& first() const { return std::get<0>(m_indexes); }

  template <typename Action>
  static void forEachIndex(Action action) {
    [&]<size_t... Numbers>(std::index_sequence<Numbers...>) { (action.template operator()<Numbers>(), ...); }(std::index_sequence_for<Specs...>());
  }

  void own() {
    forEachIndex([&]<size_t Number>() { std::get<Number>(m_indexes).m_owner = this; });
  }

  static Place placeOf(const T& value) { return const_cast<Node&>(reinterpret_cast<const Node&>(value)).self; }

  bool clash(const T& value, const Node* except, Place& with) const {
    bool found = false;
    forEachIndex([&]<size_t Number>() { found = found || std::get<Number>(m_indexes).clash(value, except, with); });
    return found;
  }

  // false: there is such a one already, the place is of it
  std::pair<Place, bool> add(T value, size_t) {
    Place place;
    if (clash(value, nullptr, place)) {
      return {place, false};
    }
    m_nodes.push_back(Node{std::move(value), {}, {}});
    place = std::prev(m_nodes.end());
    place->self = place;
    forEachIndex([&]<size_t Number>() { std::get<Number>(place->positions) = std::get<Number>(m_indexes).link(place); });
    return {place, true};
  }

  void remove(Place place) {
    forEachIndex([&]<size_t Number>() { std::get<Number>(m_indexes).unlink(std::get<Number>(place->positions)); });
    m_nodes.erase(place);
  }

  // A value keeps its place among the equal ones if its key has not changed: they may be changed one after another in a loop
  void restore(Place place, const T& before) {
    forEachIndex([&]<size_t Number>() {
      auto& index = std::get<Number>(m_indexes);
      if (!index.isKeyTheSame(before, place->value)) {
        index.restore(place);
      }
    });
  }

  bool replaceAt(Place place, T value) {
    Place other;
    if (clash(value, &*place, other)) {
      return false;
    }
    std::swap(place->value, value);
    restore(place, value);
    return true;
  }

  template <typename Change>
  bool modifyAt(Place place, Change& change) {
    const T before = place->value;
    change(place->value);
    restore(place, before);
    Place other;
    if (clash(place->value, &*place, other)) {
      remove(place);
      return false;
    }
    return true;
  }

  std::list<Node> m_nodes;
  IndexTuple m_indexes;
};

}
