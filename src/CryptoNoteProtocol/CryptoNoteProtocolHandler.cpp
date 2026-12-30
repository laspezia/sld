// Copyright (c) 2011-2016 The Cryptonote developers
// Copyright (c) 2014-2017 XDN-project developers
// --------------------------------
#include "CryptoNoteProtocolHandler.h"

#include <future>
#include <iomanip>
#include <sstream>
#include <System/Dispatcher.h>

#include "CryptoNoteCore/CryptoNoteBasicImpl.h"
#include "CryptoNoteCore/CryptoNoteFormatUtils.h"
#include "CryptoNoteCore/CryptoNoteTools.h"
#include "CryptoNoteCore/Currency.h"
#include "CryptoNoteCore/VerificationContext.h"
#include "P2p/LevinProtocol.h"

#include "Common/ConsoleTools.h"
#include "Common/ScopeExit.h"
#include "zrainbow.h"
// --------------------------------

using namespace Logging;
using namespace Common;

namespace CryptoNote {

namespace {

// An honest node asks for BLOCKS_SYNCHRONIZING_DEFAULT_COUNT blocks at a time.
const size_t MAX_REQUESTED_OBJECTS = 1000;
const size_t MAX_POOL_HASHES = 100000;
// Its pool may differ from ours, but not in everything it sends.
const uint32_t MAX_WRONG_TRANSACTIONS = 100;
// While one portion of blocks is being checked, the next ones are on their way. With a distant node the waiting takes most of the time.
const size_t REQUESTS_AHEAD = 4;

	template<class t_parametr>
	bool post_notify(IP2pEndpoint& p2p, typename t_parametr::request& arg, const CryptoNoteConnectionContext& context) {
	  return p2p.invoke_notify_to_peer(t_parametr::ID, LevinProtocol::encode(arg), context);
	}

	template<class t_parametr>
	void relay_post_notify(IP2pEndpoint& p2p, typename t_parametr::request& arg, const net_connection_id* excludeConnection = nullptr) {
	  p2p.relay_notify_to_all(t_parametr::ID, LevinProtocol::encode(arg), excludeConnection);
	}

}
// --------------------------------
// --------------------------------

CryptoNoteProtocolHandler::CryptoNoteProtocolHandler(const Currency& currency, System::Dispatcher& dispatcher, ICore& rcore, IP2pEndpoint* p_net_layout, Logging::ILogger& log) :
  m_dispatcher(dispatcher),
  m_currency(currency),
  m_core(rcore),
  m_p2p(p_net_layout),
  m_synchronized(false),
  m_stop(false),
  m_observedHeight(0),
  m_peersCount(0),
  logger(log, "protocol") {
  
  if (!m_p2p) {
    m_p2p = &m_p2p_stub;
  }
}

size_t CryptoNoteProtocolHandler::getPeerCount() const {
  return m_peersCount;
}

void CryptoNoteProtocolHandler::set_p2p_endpoint(IP2pEndpoint* p2p) {
  if (p2p)
    m_p2p = p2p;
  else
    m_p2p = &m_p2p_stub;
}

void CryptoNoteProtocolHandler::onConnectionOpened(CryptoNoteConnectionContext& context) {
}

void CryptoNoteProtocolHandler::onConnectionClosed(CryptoNoteConnectionContext& context) {
  bool updated = false;
  {
    std::lock_guard<std::mutex> lock(m_observedHeightMutex);
    uint64_t prevHeight = m_observedHeight;
    recalculateMaxObservedHeight(context);
    if (prevHeight != m_observedHeight) {
      updated = true;
    }
  }

  if (updated) {
    logger(TRACE) << "Observed height updated: " << m_observedHeight;
    m_observerManager.notify(&ICryptoNoteProtocolObserver::lastKnownBlockHeightUpdated, m_observedHeight);
  }

  if (context.m_is_counted) {
    context.m_is_counted = false;
    m_peersCount--;
    m_observerManager.notify(&ICryptoNoteProtocolObserver::peerCountUpdated, m_peersCount.load());
  }
}

void CryptoNoteProtocolHandler::stop() {
  m_stop = true;
}

bool CryptoNoteProtocolHandler::start_sync(CryptoNoteConnectionContext& context) {
  logger(Logging::TRACE) << context << "Starting synchronization";

  if (context.m_state == CryptoNoteConnectionContext::state_synchronizing) {
    assert(context.m_needed_objects.empty());
    assert(context.m_requests.empty());

    NOTIFY_REQUEST_CHAIN::request r = NOTIFY_REQUEST_CHAIN::request{};
    r.block_ids = m_core.buildSparseChain();
    logger(Logging::TRACE) << context << "-->>NOTIFY_REQUEST_CHAIN: m_block_ids.size()=" << r.block_ids.size();
    post_notify<NOTIFY_REQUEST_CHAIN>(*m_p2p, r, context);
  }

  return true;
}
// --------------------------------
void CryptoNoteProtocolHandler::log_connections() {
  // The address goes last: its length is anything from 9 to 47 characters, and nothing after it has to be aligned.
  // With the longest one the line still fits into a console of 120 characters.
  const auto line = [](const std::string& direction, const std::string& peerId, const std::string& alive, const std::string& height,
    const std::string& state, const std::string& address) {
    std::ostringstream s;
    s << std::left << std::setw(6) << direction << std::setw(21) << peerId << std::setw(10) << alive << std::setw(10) << height
      << std::setw(25) << state << address;
    return s.str();
  };

  std::cout << ENDL << yellow << "Connections:" << ENDL << ENDL;
  std::cout << white << line("InOut", "Peer id", "Alive, s", "Height", "State", "Remote Host") << ENDL << grey << ENDL;

  m_p2p->for_each_connection([&](const CryptoNoteConnectionContext& context, PeerIdType peerId) {
    std::ostringstream address;
    address << context.m_remote;
    std::cout << (context.m_is_income ? teal : khaki)
      << line(context.m_is_income ? "[INC]" : "[OUT]", std::to_string(peerId), std::to_string(time(nullptr) - context.m_started),
        std::to_string(context.m_remote_blockchain_height), get_protocol_state_string(context.m_state), address.str())
      << ENDL;
  });

  std::cout << grey << ENDL;
}
// --------------------------------
uint32_t CryptoNoteProtocolHandler::get_current_blockchain_height() {
	
	uint32_t height;
	Crypto::Hash blockId;
	m_core.get_blockchain_top(height, blockId);
	
	return height;
}
// --------------------------------
// The height is only a claim, but it is shown as the height of the network, and a wallet waits for it. The chain cannot
// be twice as long as its age allows.
bool CryptoNoteProtocolHandler::isPossibleHeight(uint32_t height, const CryptoNoteConnectionContext& context) {
  const uint64_t now = static_cast<uint64_t>(time(nullptr));
  const uint64_t age = now - std::min<uint64_t>(FIRST_BLOCK_TIMESTAMP_Z, now);
  if (height == 0 || (height > 2 * age / m_currency.difficultyTarget() && height > get_current_blockchain_height() + 1000000)) {
    logger(Logging::DEBUGGING) << context << "claims an impossible height " << height;
    return false;
  }
  return true;
}
// --------------------------------
bool CryptoNoteProtocolHandler::process_payload_sync_data(const CORE_SYNC_DATA& hshd, CryptoNoteConnectionContext& context, bool is_inital) {
  if (context.m_state == CryptoNoteConnectionContext::state_befor_handshake && !is_inital)
    return true;

  if (!isPossibleHeight(hshd.current_height, context)) {
    return false;
  }

  if (context.m_state == CryptoNoteConnectionContext::state_synchronizing) {
  } else if (m_core.have_block(hshd.top_id)) {
    if (is_inital) {
      on_connection_synchronized();
      context.m_state = CryptoNoteConnectionContext::state_pool_sync_required;
    } else {
      context.m_state = CryptoNoteConnectionContext::state_normal;
    }
  } else {
    int64_t diff = static_cast<int64_t>(hshd.current_height) - static_cast<int64_t>(get_current_blockchain_height());

    logger(diff >= 0 ? (is_inital ? Logging::INFO : Logging::DEBUGGING) : Logging::TRACE, Logging::YELLOW) << context <<
      "Sync data returned unknown top block: " << get_current_blockchain_height() << " -> " << hshd.current_height
      << " [" << std::abs(diff) << " blocks (" << std::abs(diff) / (24 * 60 * 60 / m_currency.difficultyTargetAt(hshd.current_height)) << " days) "
      << (diff >= 0 ? std::string("behind") : std::string("ahead")) << "] " << std::endl << "SYNCHRONIZATION started";

    logger(Logging::DEBUGGING) << "Remote top block height: " << hshd.current_height << ", id: " << hshd.top_id;
    //let the socket to send response to handshake, but request callback, to let send request data after response
    logger(Logging::TRACE) << context << "requesting synchronization";
    context.m_state = CryptoNoteConnectionContext::state_sync_required;
  }

  updateObservedHeight(hshd.current_height, context);
  context.m_remote_blockchain_height = hshd.current_height;

  if (is_inital) {
    context.m_is_counted = true;
    m_peersCount++;
    m_observerManager.notify(&ICryptoNoteProtocolObserver::peerCountUpdated, m_peersCount.load());
  }

  return true;
}
// --------------------------------
bool CryptoNoteProtocolHandler::get_payload_sync_data(CORE_SYNC_DATA& hshd) const {

	uint32_t current_height;
	m_core.get_blockchain_top(current_height, hshd.top_id);
	hshd.current_height = current_height;
	hshd.current_height += 1;

	return true;
}
// --------------------------------
template <typename Command, typename Handler>
int notifyAdaptor(const BinaryArray& reqBuf, CryptoNoteConnectionContext& ctx, Handler handler) {

  typedef typename Command::request Request;
  int command = Command::ID;

  Request req = Request{};
  if (!LevinProtocol::decode(reqBuf, req)) {
    throw std::runtime_error("Failed to load_from_binary in command " + std::to_string(command));
  }

  return handler(command, req, ctx);
}
// --------------------------------
#define HANDLE_NOTIFY(CMD, Handler) case CMD::ID: { ret = notifyAdaptor<CMD>(in, ctx, std::bind(Handler, this, std::placeholders::_1, std::placeholders::_2, std::placeholders::_3)); break; }
int CryptoNoteProtocolHandler::handleCommand(bool is_notify, int command, const BinaryArray& in, BinaryArray& out, CryptoNoteConnectionContext& ctx, bool& handled) {
	
	int ret = 0;
	handled = true;

	switch (command) {
		HANDLE_NOTIFY(NOTIFY_NEW_BLOCK, &CryptoNoteProtocolHandler::handle_notify_new_block)
		HANDLE_NOTIFY(NOTIFY_NEW_TRANSACTIONS, &CryptoNoteProtocolHandler::handle_notify_new_transactions)
		HANDLE_NOTIFY(NOTIFY_REQUEST_GET_OBJECTS, &CryptoNoteProtocolHandler::handle_request_get_objects)
		HANDLE_NOTIFY(NOTIFY_RESPONSE_GET_OBJECTS, &CryptoNoteProtocolHandler::handle_response_get_objects)
		HANDLE_NOTIFY(NOTIFY_REQUEST_CHAIN, &CryptoNoteProtocolHandler::handle_request_chain)
		HANDLE_NOTIFY(NOTIFY_RESPONSE_CHAIN_ENTRY, &CryptoNoteProtocolHandler::handle_response_chain_entry)
		HANDLE_NOTIFY(NOTIFY_REQUEST_TX_POOL, &CryptoNoteProtocolHandler::handleRequestTxPool)

		default:
			handled = false;
	}

	return ret;
}
#undef HANDLE_NOTIFY
// --------------------------------
int CryptoNoteProtocolHandler::handle_notify_new_block(int command, NOTIFY_NEW_BLOCK::request& arg, CryptoNoteConnectionContext& context) {

	logger(Logging::TRACE) << context << "NOTIFY_NEW_BLOCK (hop " << arg.hop << ")";
//	logger(Logging::INFO) << context << "NOTIFY_NEW_BLOCK [hop " << arg.hop << "]";

	if (!isPossibleHeight(arg.current_blockchain_height, context)) {
		context.misbehaved();
		return 1;
	}
	updateObservedHeight(arg.current_blockchain_height, context);

	context.m_remote_blockchain_height = arg.current_blockchain_height;

	if (context.m_state != CryptoNoteConnectionContext::state_normal) {
		return 1;
	}
	
	block_verification_context bvc{};
	m_core.handleBlockWithTransactions(arg.b, bvc, true);

	if (bvc.m_verification_failed) {
		
		logger(Logging::DEBUGGING) 
			<< context 
			<< "Incoming block verification failed, dropping connection";

		onRefusedBlock(context, bvc);
		
		return 1;
	}
	
	if (bvc.m_added_to_main_chain) {
		
		++arg.hop;
//TODO: Add here announce protocol usage
////
//logger(Logging::INFO,CYAN)  << "RELAY " << context << " = " << context.m_connection_id << " : " << arg.current_blockchain_height;// << " -> " << ;

		relay_post_notify<NOTIFY_NEW_BLOCK>(*m_p2p, arg, &context.m_connection_id);
////
// relay_block(arg, context);

		if (bvc.m_switched_to_alt_chain) {
			requestMissingPoolTransactions(context);
		}
	} else if (bvc.m_marked_as_orphaned) {
		
		context.m_state = CryptoNoteConnectionContext::state_synchronizing;
		
		NOTIFY_REQUEST_CHAIN::request r = NOTIFY_REQUEST_CHAIN::request{};
		
		r.block_ids = m_core.buildSparseChain();
		
		logger(Logging::TRACE) 
			<< context 
			<< "-->>NOTIFY_REQUEST_CHAIN: m_block_ids.size()=" 
			<< r.block_ids.size();
			
		post_notify<NOTIFY_REQUEST_CHAIN>(*m_p2p, r, context);
	}

  return 1;
}
// --------------------------------
int CryptoNoteProtocolHandler::handle_notify_new_transactions(int command, NOTIFY_NEW_TRANSACTIONS::request& arg, CryptoNoteConnectionContext& context) {
  logger(Logging::TRACE) << context << "NOTIFY_NEW_TRANSACTIONS";
  if (context.m_state != CryptoNoteConnectionContext::state_normal)
    return 1;

  for (auto tx_blob_it = arg.txs.begin(); tx_blob_it != arg.txs.end();) {
    CryptoNote::tx_verification_context tvc = decltype(tvc){};
    m_core.handle_incoming_tx(asBinaryArray(*tx_blob_it), tvc, false);
    if (tvc.m_verification_failed) {
      logger(Logging::INFO) << context << "Tx verification failed";
      if (!tvc.m_tx_fee_too_small && ++context.m_wrong_transactions > MAX_WRONG_TRANSACTIONS) {
        context.misbehaved();
        return 1;
      }
    }
    if (!tvc.m_verification_failed && tvc.m_should_be_relayed) {
      ++tx_blob_it;
    } else {
      tx_blob_it = arg.txs.erase(tx_blob_it);
    }
  }

  if (arg.txs.size()) {
    //TODO: add announce usage here
    relay_post_notify<NOTIFY_NEW_TRANSACTIONS>(*m_p2p, arg, &context.m_connection_id);
  }

  return true;
}
////////////////////////////////////////////////////////////////////////////
int CryptoNoteProtocolHandler::handle_request_get_objects(int command, NOTIFY_REQUEST_GET_OBJECTS::request& arg, CryptoNoteConnectionContext& context) {
	
	logger(Logging::TRACE) 
		<< context 
		<< "NOTIFY_REQUEST_GET_OBJECTS";
		
	if (arg.blocks.size() + arg.txs.size() > MAX_REQUESTED_OBJECTS) {
		context.misbehaved();
		return 1;
	}

	NOTIFY_RESPONSE_GET_OBJECTS::request rsp;
	
	if (!m_core.handle_get_objects(arg, rsp)) {
		
		logger(Logging::ERROR) 
			<< context 
			<< "failed to handle request NOTIFY_REQUEST_GET_OBJECTS, dropping connection";
			
		context.m_state = CryptoNoteConnectionContext::state_shutdown;
	}
	
	logger(Logging::TRACE) 
		<< context 
		<< "-->>NOTIFY_RESPONSE_GET_OBJECTS: blocks.size()=" 
		<< rsp.blocks.size() 
		<< ", txs.size()=" 
		<< rsp.txs.size()
		<< ", rsp.m_current_blockchain_height=" 
		<< rsp.current_blockchain_height 
		<< ", missed_ids.size()=" 
		<< rsp.missed_ids.size();
		
	post_notify<NOTIFY_RESPONSE_GET_OBJECTS>(*m_p2p, rsp, context);
	
	return 1;
}
////////////////////////////////////////////////////////////////////////////
int CryptoNoteProtocolHandler::handle_response_get_objects(int command, NOTIFY_RESPONSE_GET_OBJECTS::request& arg, CryptoNoteConnectionContext& context) {
  logger(Logging::TRACE) << context << "NOTIFY_RESPONSE_GET_OBJECTS";

  if (context.m_unwanted_answers != 0) {
    --context.m_unwanted_answers;
    return 1;
  }
  if (context.m_requests.empty()) {
    logger(Logging::ERROR) << context << "sent blocks nobody has asked for, dropping connection";
    context.misbehaved();
    return 1;
  }
  std::unordered_set<Crypto::Hash> requested = std::move(context.m_requests.front());
  context.m_requests.pop_front();

  if (!isPossibleHeight(arg.current_blockchain_height, context)) {
    context.misbehaved();
    return 1;
  }
  if (context.m_last_response_height > arg.current_blockchain_height) {
    logger(Logging::ERROR) << context << "sent wrong NOTIFY_HAVE_OBJECTS: arg.m_current_blockchain_height=" << arg.current_blockchain_height
      << " < m_last_response_height=" << context.m_last_response_height << ", dropping connection";
    context.shutdown();  // it may have switched to another branch meanwhile
    return 1;
  }

  updateObservedHeight(arg.current_blockchain_height, context);

  context.m_remote_blockchain_height = arg.current_blockchain_height;

  size_t count = 0;
  for (const block_complete_entry& block_entry : arg.blocks) {
    ++count;
    Block b;
    if (!fromBinaryArray(b, asBinaryArray(block_entry.block))) {
      logger(Logging::ERROR) << context << "sent wrong block: failed to parse and validate block, dropping connection";
      context.misbehaved();
      return 1;
    }

    //to avoid concurrency in core between connections, suspend connections which delivered block later then first one
    if (count == 2) {
      if (m_core.have_block(get_block_hash(b))) {
        context.stopSynchronizing();
        logger(Logging::DEBUGGING) << context << "Connection set to idle state.";
        return 1;
      }
    }

    auto blockHash = get_block_hash(b);
    if (requested.erase(blockHash) == 0) {
      logger(Logging::ERROR) << context << "sent wrong NOTIFY_RESPONSE_GET_OBJECTS: block with id=" << Common::podToHex(blockHash)
        << " wasn't requested, dropping connection";
      context.misbehaved();
      return 1;
    }
    if (b.transactionHashes.size() != block_entry.txs.size()) {
      logger(Logging::ERROR) << context << "sent wrong NOTIFY_RESPONSE_GET_OBJECTS: block with id=" << Common::podToHex(blockHash)
        << ", transactionHashes.size()=" << b.transactionHashes.size() << " mismatch with block_complete_entry.m_txs.size()=" << block_entry.txs.size() << ", dropping connection";
      context.misbehaved();
      return 1;
    }

  }

  if (!requested.empty()) {
    logger(Logging::ERROR, Logging::BRIGHT_RED) << context << "has not sent " << requested.size() << " of the requested blocks, dropping connection";
    context.shutdown();
    return 1;
  }

  requestBlocks(context);

  {
    m_core.pause_mining();

    Tools::ScopeExit resume([this] { m_core.update_block_template_and_resume_mining(); });

    int result = processObjects(context, arg.blocks);
    if (result != 0) {
      return result;
    }
  }

  uint32_t height;
  Crypto::Hash top;
  m_core.get_blockchain_top(height, top);
  logger(DEBUGGING, BRIGHT_GREEN) << "Local blockchain updated, new height = " << height;

  if (!m_stop && context.m_state == CryptoNoteConnectionContext::state_synchronizing && context.m_requests.empty()) {
    request_missing_objects(context);
  }

  return 1;
}
// --------------------------------
void CryptoNoteProtocolHandler::onRefusedBlock(CryptoNoteConnectionContext& context, const block_verification_context& result) {
	if (!result.m_another_branch) {
		context.misbehaved();
		return;
	}

	context.m_another_branch = true;
	context.shutdown();

	const auto now = std::chrono::steady_clock::now();
	if (result.m_another_rules) {
		context.m_another_rules = true;
		if (m_rulesWarning == std::chrono::steady_clock::time_point() || now >= m_rulesWarning + std::chrono::hours(1)) {
			m_rulesWarning = now;
			logger(Logging::WARNING, Logging::BRIGHT_YELLOW) << context << "is an old program: it goes on by the rules before block " << m_currency.forkHeight()
				<< ". Its blocks and those of others like it are not taken. This node is all right, that one needs build 782 or newer.";
		}
		return;
	}
	if (m_branchWarning != std::chrono::steady_clock::time_point() && now < m_branchWarning + std::chrono::minutes(10)) {
		return;
	}
	m_branchWarning = now;

	uint32_t height;
	Crypto::Hash top;
	m_core.get_blockchain_top(height, top);
	const uint32_t common = context.m_common_height;
	const uint32_t depth = common != 0 && common < height ? height - common : 100;
	logger(Logging::WARNING, Logging::BRIGHT_YELLOW) << context << "is on another branch of the chain (it has " << context.m_remote_blockchain_height
		<< " blocks, we have " << height + 1 << "), and the rules do not let us go over to it. If the other nodes are there too, it is this node that"
		<< " has gone astray: take off the last blocks with the command \"rollback " << depth << "\" or start it once with --rollback " << depth
		<< ", and it will get the common chain.";
}
// --------------------------------
int CryptoNoteProtocolHandler::processObjects(CryptoNoteConnectionContext& context, const std::vector<block_complete_entry>& blocks) {

	// Not all at once: the other connections wait meanwhile, and after a wrong block the rest is a waste
	constexpr size_t PREPARED_BLOCKS = 64;

	for (size_t i = 0; i < blocks.size(); ++i) {
		const block_complete_entry& block_entry = blocks[i];

		if (m_stop) {
			break;
		}
		if (i % PREPARED_BLOCKS == 0) {
			m_core.prepareBlocks(std::span(blocks).subspan(i, std::min(PREPARED_BLOCKS, blocks.size() - i)));
		}

		block_verification_context bvc{};
		m_core.handleBlockWithTransactions(block_entry, bvc, false);

		if (bvc.m_verification_failed) {
			
			logger(Logging::DEBUGGING) 
				<< context 
				<< "Block verification is failed, dropping connection";
				
			onRefusedBlock(context, bvc);
			
			return 1;
		} else if (bvc.m_marked_as_orphaned) {
			
			logger(Logging::INFO) 
				<< context 
				<< "Block received at sync phase was marked as orphaned, dropping connection";
				
			context.m_state = CryptoNoteConnectionContext::state_shutdown;
			
			return 1;
		} else if (bvc.m_already_exists) {
			
			logger(Logging::DEBUGGING) 
				<< context 
				
				<< "Block already exists, switching to idle state";
				
			context.stopSynchronizing();
			
			return 1;
		}

		m_dispatcher.yield();
	}

	return 0;
}
// --------------------------------
void CryptoNoteProtocolHandler::watchLoneliness(LoneNodeRules rules) {
  m_loneNode.emplace(std::move(rules));
}
// --------------------------------
void CryptoNoteProtocolHandler::allowAlone(std::chrono::milliseconds patience) {
  m_isAloneAllowed = true;
  m_startAloneAt = std::chrono::steady_clock::now() + patience;
}
// --------------------------------
bool CryptoNoteProtocolHandler::on_idle() {
  if (m_startAloneAt && std::chrono::steady_clock::now() >= *m_startAloneAt) {
    m_startAloneAt.reset();
    if (isReady()) {
      m_core.on_synchronized();
    }
  }
  if (m_loneNode) {
    if (isAlone() != m_isMiningHeld) {
      m_isMiningHeld = !m_isMiningHeld;
      if (m_isMiningHeld) {
        m_core.pause_mining();
      } else {
        m_core.update_block_template_and_resume_mining();
      }
    }
    const uint32_t next = get_current_blockchain_height() + 1;
    const uint64_t hashrate = m_peersCount != 0 ? 0 : m_core.getNextBlockDifficulty() / m_currency.difficultyTargetAt(next);
    m_loneNode->look(m_peersCount, next, hashrate, m_currency.leastHashrateAt(next));
  }
  return m_core.on_idle();
}
// --------------------------------
int CryptoNoteProtocolHandler::handle_request_chain(int command, NOTIFY_REQUEST_CHAIN::request& arg, CryptoNoteConnectionContext& context) {
  logger(Logging::TRACE) << context << "NOTIFY_REQUEST_CHAIN: m_block_ids.size()=" << arg.block_ids.size();

  if (arg.block_ids.empty()) {
    logger(Logging::ERROR, Logging::BRIGHT_RED) << context << "Failed to handle NOTIFY_REQUEST_CHAIN. block_ids is empty";
    context.misbehaved();
    return 1;
  }

  if (arg.block_ids.back() != m_core.getBlockIdByHeight(0)) {
    logger(Logging::ERROR) << context << "Failed to handle NOTIFY_REQUEST_CHAIN. block_ids doesn't end with genesis block ID";
    context.m_state = CryptoNoteConnectionContext::state_shutdown;
    return 1;
  }

  NOTIFY_RESPONSE_CHAIN_ENTRY::request r;
  r.m_block_ids = m_core.findBlockchainSupplement(arg.block_ids, BLOCKS_IDS_SYNCHRONIZING_DEFAULT_COUNT, r.total_height, r.start_height);

  logger(Logging::TRACE) << context << "-->>NOTIFY_RESPONSE_CHAIN_ENTRY: m_start_height=" << r.start_height << ", m_total_height=" << r.total_height << ", m_block_ids.size()=" << r.m_block_ids.size();
  post_notify<NOTIFY_RESPONSE_CHAIN_ENTRY>(*m_p2p, r, context);
  return 1;
}
// --------------------------------
void CryptoNoteProtocolHandler::requestBlocks(CryptoNoteConnectionContext& context) {
  while (context.m_state == CryptoNoteConnectionContext::state_synchronizing && !context.m_needed_objects.empty() && context.m_requests.size() < REQUESTS_AHEAD) {
    NOTIFY_REQUEST_GET_OBJECTS::request request;
    std::unordered_set<Crypto::Hash> requested;
    while (!context.m_needed_objects.empty() && request.blocks.size() < BLOCKS_SYNCHRONIZING_DEFAULT_COUNT) {
      const Crypto::Hash hash = context.m_needed_objects.front();
      context.m_needed_objects.pop_front();
      if (!m_core.have_block(hash) && requested.insert(hash).second) {
        request.blocks.push_back(hash);
      }
    }
    if (request.blocks.empty()) {
      break;
    }
    logger(Logging::TRACE) << context << "-->>NOTIFY_REQUEST_GET_OBJECTS: blocks.size()=" << request.blocks.size();
    context.m_requests.push_back(std::move(requested));
    post_notify<NOTIFY_REQUEST_GET_OBJECTS>(*m_p2p, request, context);
  }
}
// --------------------------------
bool CryptoNoteProtocolHandler::request_missing_objects(CryptoNoteConnectionContext& context) {
  requestBlocks(context);
  if (!context.m_requests.empty()) {
    return true;
  }
  if (context.m_last_response_height < context.m_remote_blockchain_height - 1) {//we have to fetch more objects ids, request blockchain entry

    NOTIFY_REQUEST_CHAIN::request r = NOTIFY_REQUEST_CHAIN::request{};
    r.block_ids = m_core.buildSparseChain();
    logger(Logging::TRACE) << context << "-->>NOTIFY_REQUEST_CHAIN: m_block_ids.size()=" << r.block_ids.size();
    post_notify<NOTIFY_REQUEST_CHAIN>(*m_p2p, r, context);
  } else {
    if (!(context.m_last_response_height ==
      context.m_remote_blockchain_height - 1 &&
      !context.m_needed_objects.size() &&
      context.m_requests.empty())) {
      logger(Logging::ERROR, Logging::BRIGHT_RED)
        << "request_missing_blocks final condition failed!"
        << "\r\nm_last_response_height=" << context.m_last_response_height
        << "\r\nm_remote_blockchain_height=" << context.m_remote_blockchain_height
        << "\r\nm_needed_objects.size()=" << context.m_needed_objects.size()
        << "\r\nrequests=" << context.m_requests.size() 
        << "\r\non connection [" << context << "]";
      return false;
    }

    requestMissingPoolTransactions(context);

    context.m_state = CryptoNoteConnectionContext::state_normal;
    logger(Logging::INFO, Logging::GREEN) << context << "SYNCHRONIZED OK";
    on_connection_synchronized();
  }
  return true;
}
// --------------------------------
bool CryptoNoteProtocolHandler::on_connection_synchronized() {
	
	bool val_expected = false;
	
	if (m_synchronized.compare_exchange_strong(val_expected, true)) {
		
		logger(Logging::INFO, Logging::BRIGHT_YELLOW)<< "----------------------------------------------------------------------" << ENDL;
		logger(Logging::INFO, Logging::BRIGHT_YELLOW)<< "Daemon is synchronized with the network now." << ENDL;                  
		logger(Logging::INFO, Logging::BRIGHT_YELLOW)<< "You may start the wallet app." << ENDL;                                 
		logger(Logging::INFO, Logging::BRIGHT_YELLOW)<< ENDL;                                                                    
		logger(Logging::INFO, Logging::BRIGHT_YELLOW)<< "Quit the daemon with \"exit\" command." << ENDL;                        
		logger(Logging::INFO, Logging::BRIGHT_YELLOW)<< "Otherwise, you will need to synchronize the blockchain again." << ENDL;
		logger(Logging::INFO, Logging::BRIGHT_YELLOW)<< ENDL;
		logger(Logging::INFO, Logging::BRIGHT_YELLOW)<< "Use \"help\" command to see the list of available commands." << ENDL;
		logger(Logging::INFO, Logging::BRIGHT_YELLOW)<< "----------------------------------------------------------------------";

		m_core.on_synchronized();                                                      

		uint32_t height;                                                               
		Crypto::Hash hash;                                                             
		m_core.get_blockchain_top(height, hash);                                       
		m_observerManager.notify(&ICryptoNoteProtocolObserver::blockchainSynchronized, height);
	} 
	
	return true;                                                                     
}                                                                                  
// --------------------------------
int CryptoNoteProtocolHandler::handle_response_chain_entry(int command, NOTIFY_RESPONSE_CHAIN_ENTRY::request& arg, CryptoNoteConnectionContext& context) {
  logger(Logging::TRACE) << context << "NOTIFY_RESPONSE_CHAIN_ENTRY: m_block_ids.size()=" << arg.m_block_ids.size()
    << ", m_start_height=" << arg.start_height << ", m_total_height=" << arg.total_height;

  if (context.m_state != CryptoNoteConnectionContext::state_synchronizing) {
    return 1;  // nobody has asked
  }

	if (!arg.m_block_ids.size()) {                                                   
    logger(Logging::ERROR) << context << "sent empty m_block_ids, dropping connection";
    context.m_state = CryptoNoteConnectionContext::state_shutdown;                 
    return 1;                                                                      
  }                                                                                

  if (!m_core.have_block(arg.m_block_ids.front())) {                               
    logger(Logging::ERROR)                                                         
      << context << "sent m_block_ids starting from unknown id: "                  
      << Common::podToHex(arg.m_block_ids.front())                                 
      << " , dropping connection";                                                 
    context.m_state = CryptoNoteConnectionContext::state_shutdown;                 
    return 1;                                                                      
  }                                                                                

  if (arg.m_block_ids.size() > BLOCKS_IDS_SYNCHRONIZING_DEFAULT_COUNT || !isPossibleHeight(arg.total_height, context) ||
      arg.start_height + uint64_t(arg.m_block_ids.size()) - 1 > arg.total_height) {
    logger(Logging::ERROR) << context << "sent wrong NOTIFY_RESPONSE_CHAIN_ENTRY, with m_total_height=" << arg.total_height
      << ", m_start_height=" << arg.start_height << ", m_block_ids.size()=" << arg.m_block_ids.size();
    context.misbehaved();
    return 1;
  }

  context.m_remote_blockchain_height = arg.total_height;
  context.m_last_response_height = arg.start_height + static_cast<uint32_t>(arg.m_block_ids.size()) - 1;
  context.m_common_height = arg.start_height;

  context.m_needed_objects.clear();
  for (auto& bl_id : arg.m_block_ids) {
    if (!m_core.have_block(bl_id))
      context.m_needed_objects.push_back(bl_id);
  }

  request_missing_objects(context);                                         
  return 1;                                                                        
}                                                                                  
// --------------------------------
int CryptoNoteProtocolHandler::handleRequestTxPool
	(
	int command, 
	NOTIFY_REQUEST_TX_POOL::request& arg, 
	CryptoNoteConnectionContext& context
	) 
{

	logger(Logging::TRACE) << context << "NOTIFY_REQUEST_TX_POOL: txs.size() = " << arg.txs.size();

	if (arg.txs.size() > MAX_POOL_HASHES) {
		context.misbehaved();
		return 1;
	}
	
	std::vector<Transaction> addedTransactions;                                      
	std::vector<Crypto::Hash> deletedTransactions;                                   
	m_core.getPoolChanges(arg.txs, addedTransactions, deletedTransactions);          

	if (!addedTransactions.empty()) {                                                
    NOTIFY_NEW_TRANSACTIONS::request notification;                                 
    for (auto& tx : addedTransactions) {                                           
      notification.txs.push_back(asString(toBinaryArray(tx)));                     
    }                                                                              

    bool ok = post_notify<NOTIFY_NEW_TRANSACTIONS>(*m_p2p, notification, context); 
    if (!ok) {                                                                     
      logger(Logging::WARNING, Logging::BRIGHT_YELLOW) << "Failed to post notification NOTIFY_NEW_TRANSACTIONS to " << context.m_connection_id;
    }                                                                              
  }                                                                                

	return 1;                                                                        
}                                                                                  
// --------------------------------
void CryptoNoteProtocolHandler::relay_block(NOTIFY_NEW_BLOCK::request& arg) {     
 
	auto buf = LevinProtocol::encode(arg);                                           
	m_p2p->externalRelayNotifyToAll(NOTIFY_NEW_BLOCK::ID, buf);                      
}                                                                                  
// --------------------------------
void CryptoNoteProtocolHandler::relay_transactions(NOTIFY_NEW_TRANSACTIONS::request& arg) {
  auto buf = LevinProtocol::encode(arg);                                           
  m_p2p->externalRelayNotifyToAll(NOTIFY_NEW_TRANSACTIONS::ID, buf);               
}                                                                                  
// --------------------------------
void CryptoNoteProtocolHandler::requestMissingPoolTransactions(const CryptoNoteConnectionContext& context) {
  if (context.version < P2PProtocolVersion::V1) {                                  
    return;                                                                        
  }                                                                                

  auto poolTxs = m_core.getPoolTransactions();                                     

  NOTIFY_REQUEST_TX_POOL::request notification;                                    
  for (auto& tx : poolTxs) {                                                       
    notification.txs.emplace_back(getObjectHash(tx));                              
  }                                                                                

  bool ok = post_notify<NOTIFY_REQUEST_TX_POOL>(*m_p2p, notification, context);    
  if (!ok) {                                                                       
    logger(Logging::WARNING, Logging::BRIGHT_YELLOW) << "Failed to post notification NOTIFY_REQUEST_TX_POOL to " << context.m_connection_id;
  }                                                                                
}                                                                                  
// --------------------------------
void CryptoNoteProtocolHandler::updateObservedHeight(uint32_t peerHeight, const CryptoNoteConnectionContext& context) {
  bool updated = false;                                                            
  {                                                                                
    std::lock_guard<std::mutex> lock(m_observedHeightMutex);                       

    uint32_t height = m_observedHeight;                                            
    if (peerHeight > context.m_remote_blockchain_height) {                         
      m_observedHeight = std::max(m_observedHeight, peerHeight);                   
      if (m_observedHeight != height) {                                            
        updated = true;                                                            
      }                                                                            
    } else if (peerHeight != context.m_remote_blockchain_height && context.m_remote_blockchain_height == m_observedHeight) {
      //the client switched to alternative chain and had maximum observed height. need to recalculate max height
      recalculateMaxObservedHeight(context);                                       
      if (m_observedHeight != height) {                                            
        updated = true;                                                            
      }                                                                            
    }                                                                              
  }                                                                                

  if (updated) {                                                                   
    logger(TRACE) << "Observed height updated: " << m_observedHeight;              
    m_observerManager.notify(&ICryptoNoteProtocolObserver::lastKnownBlockHeightUpdated, m_observedHeight);
  }                                                                                
}                                                                                  
// --------------------------------
void CryptoNoteProtocolHandler::recalculateMaxObservedHeight(const CryptoNoteConnectionContext& context) {
  //should be locked outside                                                       
  uint32_t peerHeight = 0;                                                         
  m_p2p->for_each_connection([&peerHeight, &context](const CryptoNoteConnectionContext& ctx, PeerIdType peerId) {
    if (ctx.m_connection_id != context.m_connection_id) {                          
      peerHeight = std::max(peerHeight, ctx.m_remote_blockchain_height);           
    }                                                                              
  });                                                                              

  uint32_t localHeight = 0;                                                        
  Crypto::Hash ignore;                                                             
  m_core.get_blockchain_top(localHeight, ignore);                                  
  m_observedHeight = std::max(peerHeight, localHeight + 1);                        
}                                                                                  
// --------------------------------
uint32_t CryptoNoteProtocolHandler::getObservedHeight() const {                    
  std::lock_guard<std::mutex> lock(m_observedHeightMutex);                         
  return m_observedHeight;                                                         
};                                                                                 
// --------------------------------
bool CryptoNoteProtocolHandler::addObserver(ICryptoNoteProtocolObserver* observer) {
  return m_observerManager.add(observer);                                          
}                                                                                  
// --------------------------------
bool CryptoNoteProtocolHandler::removeObserver(ICryptoNoteProtocolObserver* observer) {
  return m_observerManager.remove(observer);                                       
}                                                                                  
// --------------------------------
};                    
// --------------------------------
// --------------------------------
// --------------------------------
