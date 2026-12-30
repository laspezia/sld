#pragma once

#include <ctime>
#include <deque>
#include <list>
#include <ostream>
#include <string>
#include <unordered_set>

#include "crypto/hash.h"
#include "P2pProtocolTypes.h"

namespace CryptoNote {

struct CryptoNoteConnectionContext {
  uint8_t version = 0;
  net_connection_id m_connection_id = 0;
  NetworkAddress m_remote;
  bool m_is_income = false;
  time_t m_started = 0;

  enum state {
    state_befor_handshake = 0, //default state
    state_synchronizing,
    state_idle,
    state_normal,
    state_sync_required,
    state_pool_sync_required,
    state_shutdown
  };

  state m_state = state_befor_handshake;
  // The other side breaks the protocol or sends wrong blocks: do not talk to it for a while after the connection is closed.
  bool m_misbehaved = false;
  // Its chain has parted from ours too long ago. Calling it again and again makes no sense.
  bool m_another_branch = false;
  // It is an old program that does not know of the fork
  bool m_another_rules = false;
  uint32_t m_wrong_transactions = 0;
  // Included in the number of peers. Not everybody who comes gets there: a node of another network does not.
  bool m_is_counted = false;

  // The blocks it has and we have not, then those we have already asked for: the answers come in the order of the questions.
  std::list<Crypto::Hash> m_needed_objects;
  std::deque<std::unordered_set<Crypto::Hash>> m_requests;
  uint32_t m_unwanted_answers = 0;  // to the questions we have lost interest in
  uint32_t m_remote_blockchain_height = 0;
  uint32_t m_last_response_height = 0;
  uint32_t m_common_height = 0;  // the last block we both have, as far as it is known

  // Somebody else gives us the same blocks sooner
  void stopSynchronizing() {
    m_state = state_idle;
    m_needed_objects.clear();
    m_unwanted_answers += static_cast<uint32_t>(m_requests.size());
    m_requests.clear();
  }
  void shutdown() { m_state = state_shutdown; }
  void misbehaved() {
    m_state = state_shutdown;
    m_misbehaved = true;
  }
};

inline std::string get_protocol_state_string(CryptoNoteConnectionContext::state s) {
  switch (s)  {
  case CryptoNoteConnectionContext::state_befor_handshake:
    return "state_befor_handshake";
  case CryptoNoteConnectionContext::state_synchronizing:
    return "state_synchronizing";
  case CryptoNoteConnectionContext::state_idle:
    return "state_idle";
  case CryptoNoteConnectionContext::state_normal:
    return "state_normal";
  case CryptoNoteConnectionContext::state_sync_required:
    return "state_sync_required";
  case CryptoNoteConnectionContext::state_pool_sync_required:
    return "state_pool_sync_required";
  case CryptoNoteConnectionContext::state_shutdown:
    return "state_shutdown";
  default:
    return "unknown";
  }
}

inline std::ostream& operator<<(std::ostream& s, const CryptoNoteConnectionContext& context) {
  return s << '[' << context.m_remote << (context.m_is_income ? " INC" : " OUT") << "] ";
}

}
