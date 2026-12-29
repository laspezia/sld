// Copyright (c) 2011-2016 The Cryptonote developers
// Copyright (c) 2014-2017 XDN-project developers
// Distributed under the MIT/X11 software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#pragma once

#include <cstdint>
#include <vector>
#include <string>

#include <boost/program_options.hpp>
#include "P2pProtocolTypes.h"

namespace CryptoNote {

class NetNodeConfig {
public:
  NetNodeConfig();
  static void initOptions(boost::program_options::options_description& desc);
  // false: an address in the options cannot be read, the reason is in getError()
  [[nodiscard]] bool init(const boost::program_options::variables_map& vm);
  const std::string& getError() const { return error; }

  std::string getP2pStateFilename() const;
  bool getTestnet() const;
  std::string getBindIp() const;
  uint16_t getBindPort() const;
  uint16_t getExternalPort() const;
  bool getAllowLocalIp() const;
  std::vector<PeerlistEntry> getPeers() const;
  std::vector<NetworkAddress> getPriorityNodes() const;
  std::vector<NetworkAddress> getExclusiveNodes() const;
  std::vector<NetworkAddress> getSeedNodes() const;

  // "host:port" given by name. The node resolves them itself when its network starts.
  const std::vector<std::string>& getPeerNames() const { return peerNames; }
  const std::vector<std::string>& getPriorityNodeNames() const { return priorityNodeNames; }
  const std::vector<std::string>& getExclusiveNodeNames() const { return exclusiveNodeNames; }
  const std::vector<std::string>& getSeedNodeNames() const { return seedNodeNames; }

  bool getHideMyPort() const;
  bool getUpnp() const { return upnp; }
  std::string getConfigFolder() const;

  void setP2pStateFilename(const std::string& filename);
  void setTestnet(bool isTestnet);
  void setBindIp(const std::string& ip);
  void setBindPort(uint16_t port);
  void setExternalPort(uint16_t port);
  void setAllowLocalIp(bool allow);
  void setPeers(const std::vector<PeerlistEntry>& peerList);
  void setPriorityNodes(const std::vector<NetworkAddress>& addresses);
  void setExclusiveNodes(const std::vector<NetworkAddress>& addresses);
  void setSeedNodes(const std::vector<NetworkAddress>& addresses);
  void setHideMyPort(bool hide);
  void setConfigFolder(const std::string& folder);

private:
  std::string bindIp;
  uint16_t bindPort;
  uint16_t externalPort;
  bool allowLocalIp;
  std::vector<PeerlistEntry> peers;
  std::vector<NetworkAddress> priorityNodes;
  std::vector<NetworkAddress> exclusiveNodes;
  std::vector<NetworkAddress> seedNodes;
  std::vector<std::string> peerNames;
  std::vector<std::string> priorityNodeNames;
  std::vector<std::string> exclusiveNodeNames;
  std::vector<std::string> seedNodeNames;
  bool hideMyPort;
  bool upnp = true;
  std::string configFolder;
  std::string p2pStateFilename;
  bool testnet;
  std::string error;
};

} //namespace nodetool
