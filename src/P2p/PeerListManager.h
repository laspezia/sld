// The nodes we know of.
#pragma once

#include <map>
#include <vector>

#include "P2pProtocolTypes.h"

namespace CryptoNote {

class ISerializer;

// White are the nodes we have talked to at that very address, gray are the ones we have only been told of.
class PeerlistManager {
public:
  // Take home addresses from everybody, not only from the nodes at home.
  void setAllowPrivate(bool allow) { m_allowPrivate = allow; }

  size_t get_white_peers_count() const { return m_white.size(); }
  size_t get_gray_peers_count() const { return m_gray.size(); }

  // The most recently seen come first
  std::vector<PeerlistEntry> white() const { return byTime(m_white); }
  std::vector<PeerlistEntry> gray() const { return byTime(m_gray); }

  // A node named by the user
  void addManually(const PeerlistEntry& peer);
  // A node that has answered at this address
  void addWhite(const PeerlistEntry& peer);
  // What another node has told. A home address makes sense only in the same home network.
  void merge(const std::vector<PeerlistEntry>& peers, const System::IpAddress& from);
  void remove(const NetworkAddress& address);

  // What to tell another node
  std::vector<PeerlistEntry> tell(const System::IpAddress& to, size_t count) const;

  void serialize(ISerializer& s);

private:
  using Peers = std::map<NetworkAddress, PeerlistEntry>;

  static std::vector<PeerlistEntry> byTime(const Peers& peers);
  static void trim(Peers& peers, size_t limit);

  Peers m_white;
  Peers m_gray;
  bool m_allowPrivate = false;
};

}
