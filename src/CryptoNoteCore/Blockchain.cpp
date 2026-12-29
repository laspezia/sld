// Copyright (c) 2011-2016 The Cryptonote developers
// Copyright (c) 2014-2017 XDN-project developers
////////////////////////////////////////////////////////////////////////////

#include "Blockchain.h"

#include <algorithm>
#include <numeric>
#include <cstdio>
#include <cmath>
#include "Common/Math.h"
#include "Common/ShuffleGenerator.h"
#include "Rpc/CoreRpcServerCommandsDefinitions.h"
#include "BlockchainExplorer/BlockchainExplorerDataBuilder.h"
#include "CryptoNoteTools.h"
#include "TransactionExtra.h"
#include "CryptoNoteConfig.h"

////////////////////////////////////////////////////////////////////////////

using namespace Logging;
using namespace Common;

namespace std
{
  bool operator< (const Crypto::Hash & hash1, const Crypto::Hash & hash2)
  {
    return memcmp (&hash1, &hash2, Crypto::HASH_SIZE) < 0;
  }

  bool operator< (const Crypto::KeyImage & keyImage1,
		  const Crypto::KeyImage & keyImage2)
  {
    return memcmp (&keyImage1, &keyImage2, 32) < 0;
  }
}

namespace CryptoNote
{

Blockchain::Blockchain (const Currency & currency, tx_memory_pool & tx_pool, ILogger & logger):
  logger (logger, "Blockchain"),
    m_currency (currency),
    m_tx_pool (tx_pool),
    m_current_block_cumul_sz_limit (0),
    m_is_in_checkpoint_zone (false), m_checkpoints (logger)
//m_checkpoints(logger),
//m_upgradeDetectorV2(currency, m_blocks, BLOCK_MAJOR_VERSION_2, logger),
//m_upgradeDetectorV3(currency, m_blocks, BLOCK_MAJOR_VERSION_3, logger),
//m_upgradeDetectorV4(currency, m_blocks, BLOCK_MAJOR_VERSION_4, logger) 
  {

  }

  bool Blockchain::addObserver (IBlockchainStorageObserver * observer)
  {
    return m_observerManager.add (observer);
  }

  bool Blockchain::removeObserver (IBlockchainStorageObserver * observer)
  {
    return m_observerManager.remove (observer);
  }

  bool Blockchain::checkTransactionInputs (const CryptoNote::Transaction & tx,
					   BlockInfo & maxUsedBlock)
  {
    return checkTransactionInputs (tx, maxUsedBlock.height, maxUsedBlock.id)
      && check_tx_outputs (tx);
  }

  bool Blockchain::checkTransactionInputs (const CryptoNote::Transaction & tx,
					   BlockInfo & maxUsedBlock,
					   BlockInfo & lastFailed)
  {

    BlockInfo tail;

    //not the best implementation at this time, sorry :(
    //check is ring_signature already checked ?
    if (maxUsedBlock.empty ())
      {
	//not checked, lets try to check
	if (!lastFailed.empty ()
	    && getCurrentBlockchainHeight () > lastFailed.height
	    && getBlockIdByHeight (lastFailed.height) == lastFailed.id)
	  {
	    return false;	//we already sure that this tx is broken for this height
	  }

	if (!checkTransactionInputs
	    (tx, maxUsedBlock.height, maxUsedBlock.id, &tail))
	  {
	    lastFailed = tail;
	    return false;
	  }
      }
    else
      {
	if (maxUsedBlock.height >= getCurrentBlockchainHeight ())
	  {
	    return false;
	  }

	if (getBlockIdByHeight (maxUsedBlock.height) != maxUsedBlock.id)
	  {
	    //if we already failed on this height and id, skip actual ring signature check
	    if (lastFailed.id == getBlockIdByHeight (lastFailed.height))
	      {
		return false;
	      }

	    //check ring signature again, it is possible (with very small chance) that this transaction become again valid
	    if (!checkTransactionInputs
		(tx, maxUsedBlock.height, maxUsedBlock.id, &tail))
	      {
		lastFailed = tail;
		return false;
	      }
	  }
      }

    return true;
  }

  bool Blockchain::haveSpentKeyImages (const CryptoNote::Transaction & tx)
  {
    return this->haveTransactionKeyImagesAsSpent (tx);
  }

// pre m_blockchain_lock is locked

  bool Blockchain::checkTransactionSize (size_t blobSize)
  {
    if (blobSize >=
	getCurrentCumulativeBlocksizeLimit () -
	m_currency.minerTxBlobReservedSize ())
      {
	logger (ERROR) << "transaction is too big " << blobSize <<
	  ", maximum allowed size is " <<
	  (getCurrentCumulativeBlocksizeLimit () -
	   m_currency.minerTxBlobReservedSize ());
	return false;
      }

    return true;
  }

  bool Blockchain::haveTransaction (const Crypto::Hash & id)
  {
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);
    return m_store->transaction (id).has_value ();
  }

  bool Blockchain::have_tx_keyimg_as_spent (const Crypto::KeyImage & key_im)
  {
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);
    return m_store->isSpent (key_im);
  }

  uint32_t Blockchain::getCurrentBlockchainHeight ()
  {
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);
    return static_cast < uint32_t > (m_blocks.size ());
  }

  bool Blockchain::init (const std::string & config_folder,
			 bool load_existing)
  {
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);
    if (!config_folder.empty ()
	&& !Tools::create_directories_if_necessary (config_folder))
      {
	logger (ERROR,
		BRIGHT_RED) << "Failed to create data directory: " <<
	  m_config_folder;
	return false;
      }

    m_config_folder = config_folder;

    try
    {
      logger (INFO, BRIGHT_WHITE) << "Loading blockchain...";
      m_store = std::make_unique < ChainStore > (config_folder, m_currency.blocksFileName ());
      m_blocks.attach (*m_store);
      if (load_existing)
	{
	  importBlocks ();
	}
    }
    catch (const std::exception & e)
    {
      logger (ERROR, BRIGHT_RED) << e.what ();
      return false;
    }

    if (m_blocks.empty ())
      {
	logger (INFO, BRIGHT_WHITE)
	  << "Blockchain not loaded, generating genesis block.";
	block_verification_context bvc =
	  block_verification_context{};
//zzx pushBlock(m_currency.genesisBlock(), get_block_hash(m_currency.genesisBlock()), bvc, 0);

	pushBlock (m_currency.genesisBlock (), bvc);

	if (bvc.m_verification_failed)
	  {
	    logger (ERROR,
		    BRIGHT_RED) <<
	      "Failed to add genesis block to blockchain";
	    return false;
	  }
      }
    else
      {
	Crypto::Hash firstBlockHash = get_block_hash (m_blocks[0].bl);
	if (!(firstBlockHash == m_currency.genesisBlockHash ()))
	  {
	    logger (ERROR,
		    BRIGHT_RED) << "Failed to init: genesis block mismatch. "
	      "Probably you set --testnet flag with data "
	      "dir with non-test blockchain or another network.";
	    return false;
	  }
	/* If the currrent checkpoint is invalid, then rollback the chain to the last 
	   valid checkpoint and try again. 

	   uint32_t lastValidCheckpointHeight = 0;
	   if (!checkCheckpoints(lastValidCheckpointHeight)) {
	   logger(WARNING, BRIGHT_YELLOW) << "Invalid checkpoint. Rollback blockchain to last valid checkpoint at height " << lastValidCheckpointHeight;
	   rollbackBlockchainTo(lastValidCheckpointHeight);
	   }
	 */
      }

    update_next_comulative_size_limit ();

    uint64_t timestamp_diff = time (NULL) - m_blocks.back ().bl.timestamp;
    if (!m_blocks.back ().bl.timestamp)
      {
	timestamp_diff = time (NULL) - 1341378000;
      }

    logger (INFO, BRIGHT_GREEN)
      << "Blockchain initialized. last block: " << m_blocks.size () -
      1 << ", " << Common::timeIntervalToString (timestamp_diff) <<
      " time ago, current difficulty: " << getDifficultyForNextBlock ();
    return true;
  }
/*

bool Blockchain::checkCheckpoints(uint32_t& lastValidCheckpointHeight) {
  std::vector<uint32_t> checkpointHeights = m_checkpoints.getCheckpointHeights();
  for (const auto& checkpointHeight : checkpointHeights) {
    if (m_blocks.size() <= checkpointHeight) {
      return true;
    }

    if(m_checkpoints.check_block(checkpointHeight, getBlockIdByHeight(checkpointHeight))) {
      lastValidCheckpointHeight = checkpointHeight;
    } else {
      return false;
    }
  }
  logger(INFO, BRIGHT_WHITE) << "Checkpoints passed";
  return true;
}
*/

  // The blocks of an old daemon, or of this one after the folder "index" has been deleted: they are in the file, only the
  // index has to be made. Can be interrupted at any time, the next start goes on.
  void Blockchain::importBlocks ()
  {
    if (m_store->blockCount () == 0 && m_store->fileSize () != 0)
      {
	m_store->startImport (m_store->fileSize ());
      }
    const uint64_t end = m_store->importEnd ();
    if (end == 0)
      {
	return;
      }

    logger (INFO, BRIGHT_WHITE) << "Making the index of " << end / 1000000 << " MB of blocks. It is done once and takes up to an hour.";
    const auto started = std::chrono::steady_clock::now ();
    const size_t PORTION = 16 * 1024 * 1024;
    const size_t MAX_BLOCK = 256 * 1024 * 1024;

    std::string buffer;
    uint64_t bufferStart = m_store->fileEnd ();
    uint64_t offset = bufferStart;
    size_t portion = PORTION;
    while (offset < end)
      {
	BlockEntry block;
	size_t used = 0;
	try
	{
	  block = Blocks::parse (std::string_view (buffer).substr (offset - bufferStart), &used);
	}
	catch (const std::exception & e)
	{
	  // Most likely the end of the portion has come.
	  if (bufferStart + buffer.size () >= end || portion > MAX_BLOCK)
	    {
	      logger (WARNING, BRIGHT_YELLOW) << "The last " << end - offset << " bytes of the file are not a block: " << e.what ();
	      break;
	    }
	  portion = bufferStart == offset && !buffer.empty () ? portion * 2 : PORTION;
	  bufferStart = offset;
	  buffer = m_store->readFile (offset, static_cast < size_t > (std::min < uint64_t > (portion, end - offset)));
	  continue;
	}

	if (!importBlock (block, offset, static_cast < uint32_t > (used)))
	  {
	    break;
	  }
	offset += used;
	m_store->commitIfTime ();
	if (m_store->blockCount () % IMPORT_DISPLAY_STEP == 0)
	  {
	    logger (INFO, BLUE) << "Block " << m_store->blockCount () << ", " << offset * 100 / end << "%";
	  }
      }

    m_store->finishImport ();
    const std::chrono::duration < double >duration = std::chrono::steady_clock::now () - started;
    logger (INFO, BRIGHT_WHITE) << "The index is ready: " << m_store->blockCount () << " blocks in " << static_cast < uint64_t > (duration.count ()) << " s";
  }

  bool Blockchain::importBlock (const BlockEntry & block, uint64_t offset, uint32_t bytes)
  {
    // A block that had been taken off by a reorganisation stays in the file. The one after it says so: its parent is earlier.
    const Crypto::Hash & parent = block.bl.previousBlockHash;
    if (m_store->blockCount () != 0 && parent != getTailId ())
      {
	const auto height = m_store->blockHeight (parent);
	if (!height)
	  {
	    logger (WARNING, BRIGHT_YELLOW) << "The file goes on with a block of another chain, stopping at " << m_store->blockCount ();
	    return false;
	  }
	while (m_store->blockCount () > *height + 1)
	  {
	    removeLastBlock ();
	  }
      }

    const uint32_t height = m_store->blockCount ();
    const auto damaged = [height] (const char *what)
    {
      return std::runtime_error ("The file with blocks is damaged at block " + std::to_string (height) + ": " + what);
    };
    if (block.height != height || block.transactions.size () != block.bl.transactionHashes.size () + 1)
      {
	throw damaged ("wrong height or number of transactions");
      }
    for (uint16_t i = 0; i < block.transactions.size (); ++i)
      {
	const TransactionEntry & entry = block.transactions[i];
	const Crypto::Hash hash = getObjectHash (entry.tx);
	if (hash != (i == 0 ? getObjectHash (block.bl.baseTransaction) : block.bl.transactionHashes[i - 1]))
	  {
	    throw damaged ("a transaction is not the one named in the block");
	  }
	std::vector < uint32_t > indexes;
	if (!indexTransaction (entry.tx, hash, { height, i }, indexes) || indexes != entry.m_global_output_indexes)
	  {
	    throw damaged ("a transaction does not fit the ones before it");
	  }
      }
    m_store->adoptBlock (get_block_hash (block.bl), block.bl.timestamp, static_cast < uint32_t > (block.transactions.size ()), offset, bytes);
    return true;
  }

  bool Blockchain::deinit ()
  {
    assert (m_messageQueueList.empty ());
    try
    {
      m_store->commit ();
    }
    catch (const std::exception & e)
    {
      logger (ERROR, BRIGHT_RED) << e.what ();
      return false;
    }
    return true;
  }

  Crypto::Hash Blockchain::getTailId (uint32_t & height)
  {
    assert (!m_blocks.empty ());
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);
    height = getCurrentBlockchainHeight () - 1;
    return getTailId ();
  }

  Crypto::Hash Blockchain::getTailId ()
  {
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);
    return m_blocks.empty ()? NULL_HASH : m_store->blockHash (m_store->blockCount () - 1);
  }

  std::vector < Crypto::Hash > Blockchain::buildSparseChain ()
  {
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);
    assert (!m_blocks.empty ());
    return doBuildSparseChain (getTailId ());
  }

  std::vector < Crypto::Hash >
    Blockchain::buildSparseChain (const Crypto::Hash & startBlockId)
  {
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);
    assert (haveBlock (startBlockId));
    return doBuildSparseChain (startBlockId);
  }

  std::vector < Crypto::Hash >
    Blockchain::doBuildSparseChain (const Crypto::Hash & startBlockId) const
  {
    assert (!m_store->blockCount () == 0);

    // The blocks of the main chain at the distances 0, 1, 3, 7 ... from the given one, the first block at the end
    const auto mainChain = [this] (uint32_t height, std::vector < Crypto::Hash > &chain)
    {
      const uint64_t count = uint64_t (height) + 1;
      for (uint64_t i = 1; i <= count; i *= 2)
	{
	  chain.push_back (m_store->blockHash (static_cast < uint32_t > (count - i)));
	}
      const Crypto::Hash first = m_store->blockHash (0);
      if (chain.back () != first)
	{
	  chain.push_back (first);
	}
    };

    std::vector < Crypto::Hash > sparseChain;
    if (const auto height = m_store->blockHeight (startBlockId))
      {
	mainChain (*height, sparseChain);
	return sparseChain;
      }

    assert (m_alternative_chains.count (startBlockId) > 0);

    std::vector < Crypto::Hash > alternativeChain;
    Crypto::Hash blockchainAncestor;
    for (auto it = m_alternative_chains.find (startBlockId);
	 it != m_alternative_chains.end ();
	 it = m_alternative_chains.find (blockchainAncestor))
      {
	alternativeChain.emplace_back (it->first);
	blockchainAncestor = it->second.bl.previousBlockHash;
      }

    for (size_t i = 1; i <= alternativeChain.size (); i *= 2)
      {
	sparseChain.emplace_back (alternativeChain[i - 1]);
      }

    assert (!sparseChain.empty ());
    mainChain (m_store->blockHeight (blockchainAncestor).value (), sparseChain);
    return sparseChain;
  }
// --------------------------------
  uint64_t Blockchain::getBlockTimestamp (uint32_t height)
  {
    uint64_t ts = m_blocks[height].bl.timestamp;
    return ts;
  }
// --------------------------------
  Crypto::Hash Blockchain::getBlockIdByHeight (uint32_t height)
  {
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);
    return m_store->blockHash (height);
  }
// --------------------------------
  Crypto::Hash Blockchain::getPrevBlockHash ()
  {
    uint32_t height = 0;
    height = getCurrentBlockchainHeight ();

    if (height <= 1)
      return NULL_HASH;
    else
      return getBlockIdByHeight (height - 1);
  }
// --------------------------------
  bool Blockchain::getBlockByHash (const Crypto::Hash & blockHash, Block & b)
  {
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);

    if (const auto height = m_store->blockHeight (blockHash))
      {
	b = m_blocks[*height].bl;
	return true;
      }

    logger (TRACE) << "Blockchain::getBlockByHash" << blockHash;

    auto blockByHashIterator = m_alternative_chains.find (blockHash);
    if (blockByHashIterator != m_alternative_chains.end ())
      {
	b = blockByHashIterator->second.bl;
	return true;
      }

    return false;
  }
// --------------------------------
  bool Blockchain::getBlockHeight (const Crypto::Hash & blockId,
				   uint32_t & blockHeight)
  {
    std::lock_guard < decltype (m_blockchain_lock) > lock (m_blockchain_lock);
    const auto height = m_store->blockHeight (blockId);
    if (height)
      {
	blockHeight = *height;
      }
    return height.has_value ();
  }
// --------------------------------
  difficulty_type Blockchain::getDifficultyForNextBlock ()
  {
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);
    std::vector < uint64_t > timestamps;
    std::vector < difficulty_type > commulative_difficulties;
//zzx   uint8_t BlockMajorVersion = getBlockMajorVersionForHeight(static_cast<uint32_t>(m_blocks.size()));
//zzx   size_t offset = m_blocks.size() - std::min(m_blocks.size(), static_cast<uint64_t>(m_currency.difficultyBlocksCountByBlockVersion(BlockMajorVersion)));
    size_t offset = m_blocks.size () - std::min (m_blocks.size (),
						 static_cast < uint64_t >
						 (m_currency.
						  difficultyBlocksCount ()));
    if (offset == 0)
      {
	++offset;
      }

    for (; offset < m_blocks.size (); offset++)
      {
	timestamps.push_back (m_blocks[offset].bl.timestamp);
	commulative_difficulties.
	  push_back (m_blocks[offset].cumulative_difficulty);
      }

    return m_currency.nextDifficulty (timestamps, commulative_difficulties,
				      m_blocks.size ());
  }

/*
uint64_t Blockchain::getBlockTimestamp(uint32_t height) {
  assert(height < m_blocks.size());
  return m_blocks[height].bl.timestamp;
  */

  uint64_t Blockchain::getCoinsInCirculation ()
  {
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);
    if (m_blocks.empty ())
      {
	return 0;
      }
    else
      {
	return m_blocks.back ().already_generated_coins;
      }
  }
// --------------------------------
  uint64_t Blockchain::coinsEmittedAtHeight (uint64_t height)
  {
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);
    const auto & block = m_blocks[height];
    return block.already_generated_coins;
  }
// --------------------------------
  difficulty_type Blockchain::difficultyAtHeight (uint64_t height)
  {
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);
    const auto & current = m_blocks[height];
    if (height < 1)
      {
	return current.cumulative_difficulty;
      }
    const auto & previous = m_blocks[height - 1];
    return current.cumulative_difficulty - previous.cumulative_difficulty;
  }
////////////////////////////////////////////////////////////////////////////
/*
#ifdef LEGACY_CODEBASE
uint8_t Blockchain::for_height_get_block_major_version(uint64_t height) const {
  if (height > m_upgradeDetectorV4.upgradeHeight()) {
    return m_upgradeDetectorV4.targetVersion();
  } else if (height > m_upgradeDetectorV3.upgradeHeight()) {
    return m_upgradeDetectorV3.targetVersion();
  } else if (height > m_upgradeDetectorV2.upgradeHeight()) {
    return m_upgradeDetectorV2.targetVersion();
  } else {
    return BLOCK_MAJOR_VERSION_1;
  }
}
#endif
*/
////////////////////////////////////////////////////////////////////////////
  uint8_t Blockchain::for_height_get_block_major_version (uint64_t height) const
  {
#ifdef LEGACY_CODEBASE
    //SPAGHETTI code...
    if (height > Z_FORK_BLOCK_3)
      {
	return BLOCK_MAJOR_VERSION_4;
      }
    else if (height > Z_FORK_BLOCK_2)
      {
	return BLOCK_MAJOR_VERSION_3;
      }
    else if (height > Z_FORK_BLOCK_1)
      {
	return BLOCK_MAJOR_VERSION_2;
      }
    else
      {
	return BLOCK_MAJOR_VERSION_1;
      }
#endif
#ifdef PASSATELLI
    //PASSATELLI code...
    return BLOCK_MAJOR_VERSION_7;
#endif
  }
////////////////////////////////////////////////////////////////////////////
  bool Blockchain::rollback_blockchain_switching (std::list < Block >
						  &original_chain,
						  size_t rollback_height)
  {
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);
    // remove failed subchain
    for (size_t i = m_blocks.size () - 1; i >= rollback_height; i--)
      {
	popBlock (get_block_hash (m_blocks.back ().bl));
      }

    uint32_t height = static_cast < uint32_t > (rollback_height - 1);

    // return back original chain
  for (auto & bl:original_chain)
      {
	block_verification_context bvc =
	  block_verification_context{};

//zzx bool r = pushBlock(bl, get_block_hash(bl), bvc, ++height);
	bool r = pushBlock (bl, bvc);
	if (!(r && bvc.m_added_to_main_chain))
	  {
	    logger (ERROR,
		    BRIGHT_RED) <<
	      "PANIC!!! failed to add (again) block while "
	      "chain switching during the rollback!";
	    return false;
	  }
      }

    logger (INFO, BRIGHT_WHITE) << "Rollback success.";
    return true;
  }

  bool Blockchain::switch_to_alternative_blockchain (std::list <
						     blocks_ext_by_hash::iterator
						     > &alt_chain,
						     bool
						     discard_disconnected_chain, bool & refused)
  {
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);

    if (!(alt_chain.size ()))
      {
	logger (ERROR,
		BRIGHT_RED) <<
	  "switch_to_alternative_blockchain: empty chain passed";
	return false;
      }

    size_t split_height = alt_chain.front ()->second.height;

    if (!(m_blocks.size () > split_height))
      {
	logger (ERROR,
		BRIGHT_RED) <<
	  "switch_to_alternative_blockchain: blockchain size is lower than split height";
	return false;
      }
//zzx
    // Compare transactions in proposed alt chain vs current main chain and reject if some transaction is missing in the alt chain
    std::vector < Crypto::Hash > mainChainTxHashes, altChainTxHashes;
    for (size_t i = m_blocks.size () - 1; i >= split_height; i--)
      {
	Block b = m_blocks[i].bl;
	std::copy (b.transactionHashes.begin (), b.transactionHashes.end (),
		   std::inserter (mainChainTxHashes,
				  mainChainTxHashes.end ()));
      }
    for (auto alt_ch_iter = alt_chain.begin ();
	 alt_ch_iter != alt_chain.end (); alt_ch_iter++)
      {
	auto ch_ent = *alt_ch_iter;
	Block b = ch_ent->second.bl;
	std::copy (b.transactionHashes.begin (), b.transactionHashes.end (),
		   std::inserter (altChainTxHashes, altChainTxHashes.end ()));
      }
    for (auto main_ch_it = mainChainTxHashes.begin ();
	 main_ch_it != mainChainTxHashes.end (); main_ch_it++)
      {
	auto tx_hash = *main_ch_it;
	if (std::find (altChainTxHashes.begin (), altChainTxHashes.end (),
		       tx_hash) == altChainTxHashes.end ())
	  {
	    logger (ERROR,
		    BRIGHT_RED) <<
	      "Attempting to switch to an alternate chain, but it lacks transaction "
	      << Common::podToHex (tx_hash) << " from main chain, rejected";
	    mainChainTxHashes.clear ();
	    mainChainTxHashes.shrink_to_fit ();
	    altChainTxHashes.clear ();
	    altChainTxHashes.shrink_to_fit ();
	    refused = true;
	    return false;
	  }
      }
//zzx

    //disconnecting old chain
    std::list < Block > disconnected_chain;
    for (size_t i = m_blocks.size () - 1; i >= split_height; i--)
      {
	Block b = m_blocks[i].bl;
	popBlock (get_block_hash (b));
	//if (!(r)) { logger(ERROR, BRIGHT_RED) << "failed to remove block on chain switching"; return false; }
	disconnected_chain.push_front (b);
      }

    uint32_t height = static_cast < uint32_t > (split_height - 1);

    //connecting new alternative chain
    for (auto alt_ch_iter = alt_chain.begin ();
	 alt_ch_iter != alt_chain.end (); alt_ch_iter++)
      {
	auto ch_ent = *alt_ch_iter;
	block_verification_context bvc =
	  block_verification_context{};
//zzx bool r = pushBlock(ch_ent->second.bl, get_block_hash(ch_ent->second.bl), bvc, ++height);  
	bool r = pushBlock (ch_ent->second.bl, bvc);
	if (!r || !bvc.m_added_to_main_chain)
	  {
	    logger (INFO,
		    BRIGHT_WHITE) <<
	      "Failed to switch to alternative blockchain";
	    rollback_blockchain_switching (disconnected_chain, split_height);
	    //add_block_as_invalid(ch_ent->second, get_block_hash(ch_ent->second.bl));
	    logger (INFO,
		    BRIGHT_WHITE) <<
	      "The block was inserted as invalid while connecting new alternative chain,  block_id: "
	      << get_block_hash (ch_ent->second.bl);
	    m_orthanBlocksIndex.remove (ch_ent->second.bl);
	    m_alternative_chains.erase (ch_ent);

	    for (auto alt_ch_to_orph_iter = ++alt_ch_iter;
		 alt_ch_to_orph_iter != alt_chain.end ();
		 alt_ch_to_orph_iter++)
	      {
		//block_verification_context bvc = block_verification_context{};
		//add_block_as_invalid((*alt_ch_iter)->second, (*alt_ch_iter)->first);
		m_orthanBlocksIndex.remove ((*alt_ch_to_orph_iter)->
					    second.bl);
		m_alternative_chains.erase (*alt_ch_to_orph_iter);
	      }

	    return false;
	  }
      }

    if (!discard_disconnected_chain)
      {
	//pushing old chain as alternative chain
      for (auto & old_ch_ent:disconnected_chain)
	  {
	    block_verification_context bvc =
	      block_verification_context{};
	    bool r = handle_alternative_block (old_ch_ent,
					       get_block_hash (old_ch_ent),
					       bvc,
					       false);
	    if (!r)
	      {
		logger (ERROR,
			BRIGHT_RED) <<
		  ("Failed to push ex-main chain blocks to alternative chain ");
		rollback_blockchain_switching (disconnected_chain,
					       split_height);
		return false;
	      }
	  }
      }

    std::vector < Crypto::Hash > blocksFromCommonRoot;
    blocksFromCommonRoot.reserve (alt_chain.size () + 1);
    blocksFromCommonRoot.push_back (alt_chain.front ()->second.
				    bl.previousBlockHash);

    //removing all_chain entries from alternative chain
  for (auto ch_ent:alt_chain)
      {
	blocksFromCommonRoot.push_back (get_block_hash (ch_ent->second.bl));
	m_orthanBlocksIndex.remove (ch_ent->second.bl);
	m_alternative_chains.erase (ch_ent);
      }

    sendMessage (BlockchainMessage
		 (ChainSwitchMessage (std::move (blocksFromCommonRoot))));

    logger (INFO,
	    BRIGHT_CYAN) << "REORGANIZE SUCCESS on height: " << split_height
      << ", new blockchain size: " << m_blocks.size ();
    return true;
  }

  difficulty_type Blockchain::get_next_difficulty_for_alternative_chain (const
									 std::
									 list
									 <
									 blocks_ext_by_hash::
									 iterator
									 >
									 &alt_chain,
									 BlockEntry
									 &
									 bei)
  {
    std::vector < uint64_t > timestamps;
    std::vector < difficulty_type > commulative_difficulties;

//zzx uint8_t BlockMajorVersion = getBlockMajorVersionForHeight(static_cast<uint32_t>(m_blocks.size()));

//zzx if (alt_chain.size() < m_currency.difficultyBlocksCountByBlockVersion(BlockMajorVersion)) {
    if (alt_chain.size () < m_currency.difficultyBlocksCount ())
      {
	std::lock_guard < decltype (m_blockchain_lock) >
	  lk (m_blockchain_lock);
	size_t main_chain_stop_offset =
	  alt_chain.size ()? alt_chain.front ()->second.height : bei.height;
//zzx    if (!((alt_chain.size() + timestamps.size()) <= m_currency.difficultyBlocksCountByBlockVersion(BlockMajorVersion))) {
	size_t main_chain_count =
	  m_currency.difficultyBlocksCount () -
	  std::min (m_currency.difficultyBlocksCount (), alt_chain.size ());
	main_chain_count =
	  std::min (main_chain_count, main_chain_stop_offset);
	size_t main_chain_start_offset =
	  main_chain_stop_offset - main_chain_count;

	// skip genesis block
	if (!main_chain_start_offset)
	  {
	    ++main_chain_start_offset;
	  }

	for (; main_chain_start_offset < main_chain_stop_offset;
	     ++main_chain_start_offset)
	  {
	    timestamps.push_back (m_blocks[main_chain_start_offset].
				  bl.timestamp);
	    commulative_difficulties.push_back (m_blocks
						[main_chain_start_offset].cumulative_difficulty);
	  }

//zzx    if (!((alt_chain.size() + timestamps.size()) <= m_currency.difficultyBlocksCountByBlockVersion(BlockMajorVersion))) {
	if (!
	    ((alt_chain.size () + timestamps.size ()) <=
	     m_currency.difficultyBlocksCount ()))
	  {
	    logger (ERROR,
		    BRIGHT_RED) << "Internal error, alt_chain.size()[" <<
	      alt_chain.
	      size () << "] + timestamps.size()[" << timestamps.size () <<
	      "] NOT <= m_currency.difficultyBlocksCount()[" << m_currency.
	      difficultyBlocksCount () << ']';
	    return false;
	  }
      for (auto it:alt_chain)
	  {
	    timestamps.push_back (it->second.bl.timestamp);
	    commulative_difficulties.push_back (it->
						second.cumulative_difficulty);
	  }
      }
    else
      {
	timestamps.resize (std::min (alt_chain.size (),
				     m_currency.difficultyBlocksCount ()));
	commulative_difficulties.resize (std::min (alt_chain.size (),
						   m_currency.
						   difficultyBlocksCount ()));
	size_t count = 0;
//$$
	if (timestamps.size () < 1)
	  {
	    logger (ERROR,
		    BRIGHT_RED) << "Internal error, timestamps.size() < 1";
	    return false;
	  }

	int max_i = timestamps.size () - 1;
//$$
	for (auto place = alt_chain.rbegin (); place != alt_chain.rend (); ++place)
	{
	  timestamps[max_i - count] = (*place)->second.bl.timestamp;
	  commulative_difficulties[max_i - count] = (*place)->second.cumulative_difficulty;
	  count++;
	  if (count >= m_currency.difficultyBlocksCount ())
	    {
	      break;
	    }
	}
      }

    return m_currency.nextDifficulty (timestamps, commulative_difficulties,
				      bei.height);
  }

  bool Blockchain::prevalidate_miner_transaction (const Block & b,
						  uint32_t height)
  {
    size_t z_lock = 0;

    if (!(b.baseTransaction.inputs.size () == 1))
      {
	logger (ERROR, BRIGHT_RED)
	  << "coinbase transaction in the block has no inputs";
	return false;
      }

    /* The base transaction should not have more than one signature 
       This is different to other coins which have 0 signatures for the coinbase transaction
       because they do not do multisignature transactions as we do for our deposits */
    if (b.baseTransaction.signatures.size () > 1)
      {
	logger (ERROR,
		BRIGHT_RED) <<
	  "<< Blockchain.cpp << coinbase transaction in the block shouldn't have more than 1 signature. Signature count: "
	  << b.baseTransaction.signatures.size ();
	return false;
      }

    if (!(b.baseTransaction.inputs[0].type () == typeid (BaseInput)))
      {
	logger (ERROR, BRIGHT_RED)
	  << "coinbase transaction in the block has the wrong type";
	return false;
      }

    if (std::get< BaseInput > (b.baseTransaction.inputs[0]).blockIndex !=
	height)
      {
	logger (INFO,
		BRIGHT_RED) <<
	  "The miner transaction in block has invalid height: " << std::get< BaseInput >
	  (b.baseTransaction.
	   inputs[0]).blockIndex << ", expected: " << height;
	return false;
      }
//zz 
    logger (TRACE, CYAN) << "height: " << height;

    if (height < parameters::INITIAL_BLOCKS_TO_SKIP_Z)
      z_lock = height + 1;
    else if (height <
	     parameters::RUSH_BLOCKS_Z + parameters::INITIAL_BLOCKS_TO_SKIP_Z)
      z_lock = height + parameters::RUSH_REWARD_LOCK_Z;
    else
      z_lock = height + m_currency.minedMoneyUnlockWindow ();

    if (!(b.baseTransaction.unlockTime == z_lock))
      {
	logger (ERROR, BRIGHT_RED)
	  << "coinbase transaction transaction have wrong unlock time="
	  << b.baseTransaction.unlockTime << ", expected " << z_lock;
	//<< height + m_currency.minedMoneyUnlockWindow();

	return false;
      }
//zz


    if (!check_outs_valid (b.baseTransaction))
      {
	logger (INFO, BRIGHT_RED) << "miner transaction have invalid outputs";
	return false;
      }

    if (!check_outs_overflow (b.baseTransaction))
      {
	logger (INFO,
		BRIGHT_RED) <<
	  "miner transaction have money overflow in block " <<
	  get_block_hash (b);
	return false;
      }

    return true;
  }
// --------------------------------
  bool Blockchain::validate_miner_transaction (const Block & b,
					       uint32_t height,
					       size_t cumulativeBlockSize,
					       uint64_t alreadyGeneratedCoins,
					       uint64_t fee,
					       uint64_t & reward,
					       int64_t & emissionChange,
					       const Crypto::Hash
					       last_BlockHash)
  {

    uint64_t minerReward = 0;

  for (auto & o:b.baseTransaction.outputs)
      {
	minerReward += o.amount;
      }

    std::vector < size_t > lastBlocksSizes;

    get_last_n_blocks_sizes (lastBlocksSizes,
			     m_currency.rewardBlocksWindow ());
    size_t blocksSizeMedian = Common::medianValue (lastBlocksSizes);

    if (!m_currency.getBlockReward (blocksSizeMedian, cumulativeBlockSize,
				    alreadyGeneratedCoins, fee, height,
				    reward, emissionChange, last_BlockHash))
      {
	logger (INFO, BRIGHT_WHITE)
	  << "block size "
	  << cumulativeBlockSize
	  << " is bigger than allowed for this blockchain";
	return false;
      }
//zz
    if (last_BlockHash != NULL_HASH)
      {				//don't check genesis block

	if (!m_currency.isMinerRewardValid (minerReward, reward, fee, height))
	  {
	    logger (ERROR, BRIGHT_RED)
	      << "Coinbase transaction at height " << height
	      << " takes " << m_currency.formatAmount (minerReward)
	      << ", block reward is " << m_currency.formatAmount (reward)
	      << ", fee is " << m_currency.formatAmount (fee);

	    return false;
	  }

	if (minerReward != reward)
	  {
	    // Accepted only because the strict rules have not started yet. The line is what a replay of the chain looks for.
	    logger (WARNING, BRIGHT_YELLOW)
	      << "INEXACT REWARD at height " << height
	      << ": taken " << m_currency.formatAmount (minerReward)
	      << ", due " << m_currency.formatAmount (reward)
	      << ", fee " << m_currency.formatAmount (fee);
	  }
      }
//zz
    return true;
  }
// --------------------------------
  bool Blockchain::getBackwardBlocksSize (size_t from_height,
					  std::vector < size_t > &sz,
					  size_t count)
  {
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);
    if (!(from_height < m_blocks.size ()))
      {
	logger (ERROR, BRIGHT_RED)
	  <<
	  "Internal error: get_backward_blocks_sizes called with from_height="
	  << from_height << ", blockchain height = " << m_blocks.size ();
	return false;
      }
    size_t start_offset =
      (from_height + 1) - std::min ((from_height + 1), count);
    for (size_t i = start_offset; i != from_height + 1; i++)
      {
	sz.push_back (m_blocks[i].block_cumulative_size);
      }

    return true;
  }

  bool Blockchain::get_last_n_blocks_sizes (std::vector < size_t > &sz,
					    size_t count)
  {
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);
    if (!m_blocks.size ())
      {
	return true;
      }

    return getBackwardBlocksSize (m_blocks.size () - 1, sz, count);
  }

  uint64_t Blockchain::getCurrentCumulativeBlocksizeLimit ()
  {
    return m_current_block_cumul_sz_limit;
  }

  bool Blockchain::complete_timestamps_vector (uint64_t start_top_height,
					       std::vector < uint64_t >
					       &timestamps)
  {
    if (timestamps.size () >= m_currency.timestampCheckWindow ())
      return true;

    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);
    size_t need_elements =
      m_currency.timestampCheckWindow () - timestamps.size ();
    if (!(start_top_height < m_blocks.size ()))
      {
	logger (ERROR,
		BRIGHT_RED) << "internal error: passed start_height = " <<
	  start_top_height << " not less then m_blocks.size()=" <<
	  m_blocks.size ();
	return false;
      }
    size_t stop_offset =
      start_top_height > need_elements ? start_top_height - need_elements : 0;
    do
      {
	timestamps.push_back (m_blocks[start_top_height].bl.timestamp);
	if (start_top_height == 0)
	  {
	    break;
	  }

	--start_top_height;
      }
    while (start_top_height != stop_offset);
    return true;
  }
// --------------------------------
  bool Blockchain::handle_alternative_block (const Block & b,
					     const Crypto::Hash & id,
					     block_verification_context & bvc,
					     bool
					     sendNewAlternativeBlockMessage)
  {

    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);

    auto block_height = get_block_height (b);

    if (block_height == 0)
      {
	logger (ERROR, BRIGHT_RED)
	  << "Block with id: "
	  << Common::podToHex (id)
	  << " (as alternative) have wrong miner transaction" << ENDL;

	bvc.m_verification_failed = true;

	return false;
      }
///////////////////////////////////1234
    if (!m_checkpoints.is_alternative_block_allowed
	(getCurrentBlockchainHeight (), block_height))
      {
	logger (TRACE)
	  << "Block with id: "
	  << id
	  << std::endl
	  << " can't be accepted for alternative chain, block height: "
	  << block_height
	  << std::endl
	  << " blockchain height: " << getCurrentBlockchainHeight ();

	bvc.m_verification_failed = true;
	bvc.m_another_branch = true;

	return false;
      }
///////////////////////////////////1234

    if (!checkBlockVersion (b, id))
      {

	bvc.m_verification_failed = true;

	return false;
      }

    if (!checkRootBlockSize (b, id))
      {

	bvc.m_verification_failed = true;

	return false;
      }

    size_t cumulativeSize;

    if (!getBlockCumulativeSize (b, cumulativeSize))
      {
	logger (TRACE)
	  << "Block with id: "
	  << id
	  <<
	  " has at least one unknown transaction. Cumulative size is calculated imprecisely";
      }

    if (!checkCumulativeBlockSize (id, cumulativeSize, block_height))
      {

	bvc.m_verification_failed = true;

	return false;
      }

    //block is not related with head of main chain
    //first of all - look in alternative chains container
    const auto mainPrev = m_store->blockHeight (b.previousBlockHash);
    const uint32_t mainPrevHeight = mainPrev.value_or (0);
    const auto it_prev = m_alternative_chains.find (b.previousBlockHash);

    if (it_prev != m_alternative_chains.end () || mainPrev)
      {
	//we have new block in alternative chain

	//build alternative subchain, front -> mainchain, back -> alternative head
	blocks_ext_by_hash::iterator alt_it = it_prev;	//m_alternative_chains.find()

	std::list < blocks_ext_by_hash::iterator > alt_chain;
	std::vector < uint64_t > timestamps;

	while (alt_it != m_alternative_chains.end ())
	  {
	    alt_chain.push_front (alt_it);
	    timestamps.push_back (alt_it->second.bl.timestamp);
	    alt_it =
	      m_alternative_chains.find (alt_it->second.bl.previousBlockHash);
	  }

	if (alt_chain.size ())
	  {
	    //make sure that it has right connection to main chain

	    if (!(m_blocks.size () > alt_chain.front ()->second.height))
	      {
		logger (ERROR, BRIGHT_RED) << "main blockchain wrong height";
		return false;
	      }

	    Crypto::Hash h = NULL_HASH;

	    get_block_hash (m_blocks
			    [alt_chain.front ()->second.height - 1].bl, h);

	    if (!(h == alt_chain.front ()->second.bl.previousBlockHash))
	      {
		logger (ERROR,
			BRIGHT_RED) <<
		  "alternative chain have wrong connection to main chain";
		return false;
	      }

	    complete_timestamps_vector (alt_chain.front ()->second.height - 1,
					timestamps);

	  }
	else
	  {
	    if (!(mainPrev))
	      {
		logger (ERROR, BRIGHT_RED)
		  <<
		  "internal error: broken imperative condition it_main_prev != m_blocks_index.end()";
		return false;
	      }

	    complete_timestamps_vector (mainPrevHeight, timestamps);

	  }

	//check timestamp correct
	if (!check_block_timestamp (timestamps, b))
	  {
	    logger (INFO, BRIGHT_RED)
	      << "Block with id: "
	      << id
	      << ENDL
	      << " for alternative chain, have invalid timestamp: "
	      << b.timestamp;

	    //add_block_as_invalid(b, id);
	    //do not add blocks to invalid storage before proof of work check was passed
	    bvc.m_verification_failed = true;
	    return false;
	  }

	BlockEntry bei = BlockEntry{};
	bei.bl = b;
	bei.height =
	  static_cast < uint32_t >
	  (alt_chain.size ()? it_prev->second.height + 1 : mainPrevHeight +
	   1);

	bool is_a_checkpoint;

	if (!m_checkpoints.check_block (bei.height, id, is_a_checkpoint))
	  {
	    logger (ERROR, BRIGHT_RED) << "CHECKPOINT VALIDATION FAILED";

	    bvc.m_verification_failed = true;

	    return false;
	  }

	// Always check PoW for alternative blocks
	m_is_in_checkpoint_zone = false;

	difficulty_type current_diff =
	  get_next_difficulty_for_alternative_chain (alt_chain, bei);

	if (!(current_diff))
	  {
	    logger (ERROR, BRIGHT_RED)
	      << "!!!!!!! DIFFICULTY OVERHEAD !!!!!!!";
	    return false;
	  }

	Crypto::Hash proof_of_work = NULL_HASH;

	if (!m_proofs.proof (bei.bl, proof_of_work)
	    || !m_currency.checkProofOfWork (bei.bl, current_diff, proof_of_work))
	  {
	    logger (INFO, BRIGHT_RED)
	      << "Block with id: " << id
	      << ENDL <<
	      " for alternative chain, have not enough proof of work: " <<
	      proof_of_work << ENDL << " expected difficulty: " <<
	      current_diff;

	    bvc.m_verification_failed = true;

	    return false;
	  }

	if (!prevalidate_miner_transaction (b, bei.height))
	  {
	    logger (INFO, BRIGHT_RED)
	      << "Block with id: "
	      << Common::podToHex (id)
	      << " (as alternative) have wrong miner transaction.";

	    bvc.m_verification_failed = true;
	    return false;
	  }

	bei.cumulative_difficulty =
	  alt_chain.size ()? it_prev->
	  second.cumulative_difficulty :
	  m_blocks[mainPrevHeight].cumulative_difficulty;
	bei.cumulative_difficulty += current_diff;

#ifdef _DEBUG
	auto i_dres = m_alternative_chains.find (id);

	if (!(i_dres == m_alternative_chains.end ()))
	  {
	    logger (ERROR, BRIGHT_RED)
	      <<
	      "insertion of new alternative block returned as it already exist";

	    return false;
	  }
#endif

	auto i_res =
	  m_alternative_chains.insert (blocks_ext_by_hash::
				       value_type (id, bei));

	if (!(i_res.second))
	  {
	    logger (ERROR, BRIGHT_RED)
	      <<
	      "insertion of new alternative block returned as it already exist";
	    return false;
	  }

	m_orthanBlocksIndex.add (bei.bl);

	alt_chain.push_back (i_res.first);

	if (is_a_checkpoint)
	  {
	    //do reorganize if checkpoint is found in alternative chain
	    logger (INFO, BRIGHT_GREEN)
	      << "###### REORGANIZE on height: "
	      << alt_chain.front ()->second.height
	      << " of " << m_blocks.size () - 1
	      << ", checkpoint is found in alternative chain on height "
	      << bei.height;

	    bool r = switch_to_alternative_blockchain (alt_chain, true, bvc.m_another_branch);

	    if (r)
	      {
		bvc.m_added_to_main_chain = true;
		bvc.m_switched_to_alt_chain = true;
	      }
	    else
	      {
		bvc.m_verification_failed = true;
	      }

	    return r;

	  }
	else if (m_blocks.back ().cumulative_difficulty < bei.cumulative_difficulty)	//check if total chain difficulty bigger then in the main chain
	  {
	    //do reorganize!
	    logger (INFO, BRIGHT_CYAN)
	      << "START REORGANIZE on height: "
	      << alt_chain.front ()->second.height
	      << " of " << m_blocks.size () - 1
	      << " with total stored chain difficulty "
	      << m_blocks.back ().cumulative_difficulty << ENDL;

	    logger (INFO, CYAN)
	      << "ALTERNATIVE blockchain size: "
	      << alt_chain.size ()
	      << " with total alternative chain difficulty = "
	      << bei.cumulative_difficulty << ENDL;

	    bool r = switch_to_alternative_blockchain (alt_chain, false, bvc.m_another_branch);

	    if (r)
	      {
		bvc.m_added_to_main_chain = true;
		bvc.m_switched_to_alt_chain = true;
	      }
	    else
	      {
		bvc.m_verification_failed = true;
	      }

	    return r;

	  }
	else			//difficulty IS NOT bigger then in the main chain, so we just add block without reorganizing
	  {
	    logger (INFO, BRIGHT_BLUE) << "ALTERNATIVE BLOCK ADDED" << ENDL;
	    logger (INFO, BLUE)
	      << "ID : Diff = PoW: "
	      << id
	      << " : " << current_diff << " = " << proof_of_work << ENDL;

	    uint64_t h_delta = 0;

	    h_delta = getCurrentBlockchainHeight () - bei.height;

	    if (h_delta > parameters::CRYPTONOTE_MINED_MONEY_UNLOCK_WINDOW)
	      logger (INFO, BRIGHT_RED)
		<< "Chain Top - Block Height = Delta "
		<< getCurrentBlockchainHeight ()
		<< " - "
		<< bei.height
		<< " = " << h_delta << " !!! AHTUNG BLJAD!!!" << ENDL;
	    else
	      logger (INFO, BRIGHT_BLUE)
		<< "Chain Top - Block Height = Delta "
		<< getCurrentBlockchainHeight ()
		<< " - " << bei.height << " = " << h_delta << ENDL;

	    if (sendNewAlternativeBlockMessage)
	      {
		sendMessage (BlockchainMessage
			     (NewAlternativeBlockMessage (id)));
	      }
	    return true;
	  }
      }
    else
      {
	//block orphaned
	bvc.m_marked_as_orphaned = true;

	logger (INFO, CYAN)
	  << "Alternative block "
	  << id << " is rejected since lost the parent";
      }
    return true;
  }
// --------------------------------
  bool Blockchain::getBlocks (uint32_t start_offset, uint32_t count,
			      std::list < Block > &blocks,
			      std::list < Transaction > &txs)
  {
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);
    if (start_offset >= m_blocks.size ())
      {
	return false;
      }

    for (size_t i = start_offset;
	 i < start_offset + count && i < m_blocks.size (); i++)
      {

	blocks.push_back (m_blocks[i].bl);

	std::list < Crypto::Hash > missed_ids;

	getTransactions (m_blocks[i].bl.transactionHashes, txs, missed_ids);

	if (!(!missed_ids.size ()))
	  {
	    logger (ERROR, BRIGHT_RED)
	      << "have missed transactions in own block in main blockchain";
	    return false;
	  }
      }

    return true;
  }
// --------------------------------
  bool Blockchain::getBlocks (uint32_t start_offset, uint32_t count,
			      std::list < Block > &blocks)
  {

    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);

    if (start_offset >= m_blocks.size ())
      {
	return false;
      }

    for (uint32_t i = start_offset;
	 i < start_offset + count && i < m_blocks.size (); i++)
      {
	blocks.push_back (m_blocks[i].bl);
      }

    return true;
  }
// --------------------------------
  bool Blockchain::
    handleGetObjects (NOTIFY_REQUEST_GET_OBJECTS::request & arg,
		      NOTIFY_RESPONSE_GET_OBJECTS::request & rsp)
  {				//Deprecated. Should be removed with CryptoNoteProtocolHandler.
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);
    rsp.current_blockchain_height = getCurrentBlockchainHeight ();
    std::list < Block > blocks;
    getBlocks (arg.blocks, blocks, rsp.missed_ids);

  for (const auto & bl:blocks)
      {
	std::list < Crypto::Hash > missed_tx_id;
	std::list < Transaction > txs;
	getTransactions (bl.transactionHashes, txs, rsp.missed_ids);
	if (!(!missed_tx_id.size ()))
	  {
	    logger (ERROR,
		    BRIGHT_RED) <<
	      "Internal error: have missed missed_tx_id.size()=" <<
	      missed_tx_id.size () << ENDL << "for block id = " <<
	      get_block_hash (bl);
	    return false;
	  }			//WTF???
	rsp.blocks.push_back (block_complete_entry ());
	block_complete_entry & e = rsp.blocks.back ();
	//pack block
	e.block = asString (toBinaryArray (bl));
	//pack transactions
      for (Transaction & tx:txs)
	  {
	    e.txs.push_back (asString (toBinaryArray (tx)));
	  }
      }

    //get another transactions, if need
    std::list < Transaction > txs;
    getTransactions (arg.txs, txs, rsp.missed_ids);
    //pack aside transactions
  for (const auto & tx:txs)
      {
	rsp.txs.push_back (asString (toBinaryArray (tx)));
      }

    return true;
  }
// --------------------------------
  bool Blockchain::getAlternativeBlocks (std::list < Block > &blocks)
  {

    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);

  for (auto & alt_bl:m_alternative_chains)
      {
	blocks.push_back (alt_bl.second.bl);
      }

    return true;
  }
// --------------------------------
  uint32_t Blockchain::getAlternativeBlocksCount ()
  {

    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);

    return static_cast < uint32_t > (m_alternative_chains.size ());
  }
// --------------------------------

  bool Blockchain::add_out_to_get_random_outs (COMMAND_RPC_GET_RANDOM_OUTPUTS_FOR_AMOUNTS::outs_for_amount
					       & result_outs, uint64_t amount,
					       uint32_t index)
  {
    const auto position = m_store->output (amount, index);
    if (!position)
      {
	return false;
      }
    const Transaction & tx = transactionByIndex (position->transaction).tx;
    if (position->output >= tx.outputs.size () || tx.outputs[position->output].target.type () != typeid (KeyOutput))
      {
	logger (ERROR, BRIGHT_RED) << "internal error: wrong output " << amount << " #" << index << " in the index";
	return false;
      }

    //check if transaction is unlocked
    if (!is_tx_spendtime_unlocked (tx.unlockTime))
      return false;

    COMMAND_RPC_GET_RANDOM_OUTPUTS_FOR_AMOUNTS::out_entry oen;
    oen.global_amount_index = index;
    oen.out_key = std::get< KeyOutput > (tx.outputs[position->output].target).key;
    result_outs.outs.push_back (oen);
    return true;
  }

  uint32_t Blockchain::find_end_of_allowed_index (uint64_t amount) const
  {
    for (uint32_t i = m_store->outputCount (amount); i > 0; --i)
      {
	if (m_store->output (amount, i - 1)->transaction.block + m_currency.minedMoneyUnlockWindow () <= m_store->blockCount ())
	  {
	    return i;
	  }
      }
    return 0;
  }

  bool Blockchain::getRandomOutsByAmount (const
					  COMMAND_RPC_GET_RANDOM_OUTPUTS_FOR_AMOUNTS::request
					  & req,
					  COMMAND_RPC_GET_RANDOM_OUTPUTS_FOR_AMOUNTS::response
					  & res)
  {
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);

  for (uint64_t amount:req.amounts)
      {
	COMMAND_RPC_GET_RANDOM_OUTPUTS_FOR_AMOUNTS::outs_for_amount &
	  result_outs =
	  *res.outs.insert (res.outs.end (),
			    COMMAND_RPC_GET_RANDOM_OUTPUTS_FOR_AMOUNTS::outs_for_amount
			    ());
	result_outs.amount = amount;
	if (m_store->outputCount (amount) == 0)
	  {
	    logger (ERROR, BRIGHT_RED) <<
	      "COMMAND_RPC_GET_RANDOM_OUTPUTS_FOR_AMOUNTS: not outs for amount "
	      << amount <<
	      ", wallet should use some real outs when it lookup for some mix, so, at least one out for this amount should exist";
	    continue;
	  }

	//it is not good idea to use top fresh outs, because it increases possibility of transaction canceling on split
	//lets find upper bound of not fresh outs
	const size_t up_index_limit = find_end_of_allowed_index (amount);
	if (up_index_limit > 0)
	  {
	    ShuffleGenerator < size_t,
	      Crypto::random_engine < size_t >> generator (up_index_limit);
	    for (uint64_t j = 0;
		 j < up_index_limit
		 && result_outs.outs.size () < req.outs_count; ++j)
	      {
		add_out_to_get_random_outs (result_outs, amount, static_cast < uint32_t > (generator ()));
	      }
	  }
      }
    return true;
  }

  uint32_t Blockchain::findBlockchainSupplement (const std::vector <
						 Crypto::Hash > &qblock_ids)
  {
    assert (!qblock_ids.empty ());
    assert (qblock_ids.back () == m_store->blockHash (0));

    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);
  for (const Crypto::Hash & id:qblock_ids)
      {
	if (const auto height = m_store->blockHeight (id))
	  {
	    return *height;
	  }
      }
    return 0;
  }

  uint64_t Blockchain::blockDifficulty (size_t i)
  {
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);
    if (!(i < m_blocks.size ()))
      {
	logger (ERROR,
		BRIGHT_RED) << "wrong block index i = " << i <<
	  " at Blockchain::block_difficulty()";
	return false;
      }
    if (i == 0)
      return m_blocks[i].cumulative_difficulty;

    return m_blocks[i].cumulative_difficulty - m_blocks[i -
							1].cumulative_difficulty;
  }

  void Blockchain::print_blockchain (uint64_t start_index, uint64_t end_index)
  {
    std::stringstream ss;
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);
    if (start_index >= m_blocks.size ())
      {
	logger (INFO, BRIGHT_WHITE) <<
	  "Wrong starter index set: " << start_index <<
	  ", expected max index " << m_blocks.size () - 1;
	return;
      }

    for (size_t i = start_index; i != m_blocks.size () && i != end_index; i++)
      {
	ss << "height " << i << ", timestamp " << m_blocks[i].
	  bl.timestamp << ", cumul_dif " << m_blocks[i].cumulative_difficulty
	  << ", cumul_size " << m_blocks[i].block_cumulative_size <<
	  "\nid\t\t" << get_block_hash (m_blocks[i].bl) << "\ndifficulty\t\t"
	  << blockDifficulty (i) << ", nonce " << m_blocks[i].bl.
	  nonce << ", tx_count " << m_blocks[i].bl.transactionHashes.
	  size () << ENDL;
      }
    logger (DEBUGGING) << "Current blockchain:" << ENDL << ss.str ();
    logger (INFO, BRIGHT_WHITE) << "Blockchain printed with log level 1";
  }

  void Blockchain::print_blockchain_index ()
  {
    std::stringstream ss;
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);

    logger (INFO, BRIGHT_WHITE) << "Current blockchain index:";
    for (uint32_t height = 0; height < m_store->blockCount (); ++height)
      {
	logger (INFO, BRIGHT_WHITE) << "id\t\t" << m_store->blockHash (height) << " height" << height;
      }

  }

  void Blockchain::print_blockchain_outs (const std::string & file)
  {
    std::stringstream ss;
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);
  for (const uint64_t amount:m_store->outputAmounts ())
      {
	ss << "amount: " << amount << ENDL;
	for (uint32_t i = 0; i != m_store->outputCount (amount); i++)
	  {
	    const OutputPosition position = m_store->output (amount, i).value ();
	    ss << "\t" << getObjectHash (transactionByIndex (position.transaction).tx) << ": " << position.output << ENDL;
	  }
      }

    if (Common::saveStringToFile (file, ss.str ()))
      {
	logger (INFO, BRIGHT_WHITE) <<
	  "Current outputs index writen to file: " << file;
      }
    else
      {
	logger (WARNING, BRIGHT_YELLOW) <<
	  "Failed to write current outputs index to file: " << file;
      }
  }

  std::vector < Crypto::Hash >
    Blockchain::findBlockchainSupplement (const std::vector < Crypto::Hash >
					  &remoteBlockIds, size_t maxCount,
					  uint32_t & totalBlockCount,
					  uint32_t & startBlockIndex)
  {

    assert (!remoteBlockIds.empty ());
    assert (remoteBlockIds.back () == m_store->blockHash (0));

    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);
    totalBlockCount = getCurrentBlockchainHeight ();
    startBlockIndex = findBlockchainSupplement (remoteBlockIds);

    return m_store->blockHashes (startBlockIndex, static_cast < uint32_t > (maxCount));
  }

  bool Blockchain::haveBlock (const Crypto::Hash & id)
  {
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);
    if (m_store->blockHeight (id))
      return true;

    if (m_alternative_chains.count (id))
      return true;

    return false;
  }

  size_t Blockchain::getTotalTransactions ()
  {
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);
    return m_store->transactionCount ();
  }

  bool Blockchain::
    getTransactionOutputGlobalIndexes (const Crypto::Hash & tx_id,
				       std::vector < uint32_t > &indexs)
  {
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);
    const auto position = m_store->transaction (tx_id);
    if (!position)
      {
	logger (WARNING,
		YELLOW) <<
	  "warning: get_tx_outputs_gindexs failed to find transaction with id = "
	  << tx_id;
	return false;
      }

    const TransactionEntry & tx = transactionByIndex (*position);
    if (!(tx.m_global_output_indexes.size ()))
      {
	logger (ERROR,
		BRIGHT_RED) <<
	  "internal error: global indexes for transaction " << tx_id <<
	  " is empty";
	return false;
      }
    indexs.resize (tx.m_global_output_indexes.size ());
    for (size_t i = 0; i < tx.m_global_output_indexes.size (); ++i)
      {
	indexs[i] = tx.m_global_output_indexes[i];
      }

    return true;
  }

  bool Blockchain::get_out_by_msig_gindex (uint64_t amount, uint64_t gindex,
					   MultisignatureOutput & out)
  {
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);
    bool isUsed = false;
    const auto position = gindex > std::numeric_limits < uint32_t >::max ()? std::nullopt
      : m_store->multisignature (amount, static_cast < uint32_t > (gindex), isUsed);
    if (!position)
      {
	return false;
      }

    const auto & targetOut = transactionByIndex (position->transaction).tx.outputs[position->output].target;
    if (targetOut.type () != typeid (MultisignatureOutput))
      {
	return false;
      }

    out = std::get< MultisignatureOutput > (targetOut);
    return true;
  }



  bool Blockchain::checkTransactionInputs (const Transaction & tx,
					   uint32_t & max_used_block_height,
					   Crypto::Hash & max_used_block_id,
					   BlockInfo * tail)
  {
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);

    if (tail)
      tail->id = getTailId (tail->height);

    bool res = checkTransactionInputs (tx, &max_used_block_height);
    if (!res)
      return false;
    if (!(max_used_block_height < m_blocks.size ()))
      {
	logger (ERROR,
		BRIGHT_RED) << "internal error: max used block index=" <<
	  max_used_block_height << " is not less then blockchain size = " <<
	  m_blocks.size ();
	return false;
      }
    get_block_hash (m_blocks[max_used_block_height].bl, max_used_block_id);
    return true;
  }

  bool Blockchain::haveTransactionKeyImagesAsSpent (const Transaction & tx)
  {
  for (const auto & in:tx.inputs)
      {
	if (in.type () == typeid (KeyInput))
	  {
	    if (have_tx_keyimg_as_spent
		(std::get< KeyInput > (in).keyImage))
	      {
		return true;
	      }
	  }
      }

    return false;
  }

  bool Blockchain::checkTransactionInputs (const Transaction & tx,
					   uint32_t * pmax_used_block_height)
  {
    Crypto::Hash tx_prefix_hash =
      getObjectHash (*static_cast < const TransactionPrefix * >(&tx));
    return checkTransactionInputs (tx, tx_prefix_hash,
				   pmax_used_block_height);
  }

  bool Blockchain::checkTransactionInputs (const Transaction & tx,
					   const Crypto::Hash &
					   tx_prefix_hash,
					   uint32_t * pmax_used_block_height)
  {
    size_t inputIndex = 0;
    if (pmax_used_block_height)
      {
	*pmax_used_block_height = 0;
      }

    Crypto::Hash transactionHash = getObjectHash (tx);
  for (const auto & txin:tx.inputs)
      {
	assert (inputIndex < tx.signatures.size ());
	if (txin.type () == typeid (KeyInput))
	  {
	    const KeyInput & in_to_key = std::get< KeyInput > (txin);
	    if (!(!in_to_key.outputIndexes.empty ()))
	      {
		logger (ERROR,
			BRIGHT_RED) <<
		  "empty in_to_key.outputIndexes in transaction with id " <<
		  getObjectHash (tx);
		return false;
	      }

	    if (have_tx_keyimg_as_spent (in_to_key.keyImage))
	      {
		logger (DEBUGGING) <<
		  "Key image already spent in blockchain: " <<
		  Common::podToHex (in_to_key.keyImage);
		return false;
	      }
//$$
	    if (!isInCheckpointZone (getCurrentBlockchainHeight ()))
	      {
		if (!check_tx_input
		    (in_to_key, tx_prefix_hash, tx.signatures[inputIndex],
		     pmax_used_block_height))
		  {
		    logger (INFO, BRIGHT_RED)
		      << "Failed to check ring signature for tx "
		      << transactionHash;
		    return false;
		  }
	      }
//$$
	    ++inputIndex;
	  }
	else if (txin.type () == typeid (MultisignatureInput))
	  {
/*
zzx
      if (!isInCheckpointZone(getCurrentBlockchainHeight())) {
        if (!validateInput(std::get<MultisignatureInput>(txin), transactionHash, tx_prefix_hash, tx.signatures[inputIndex])) {
          return false;
        }
      }
*/
	    if (!validateInput
		(std::get< MultisignatureInput > (txin), transactionHash,
		 tx_prefix_hash, tx.signatures[inputIndex]))
	      {
		return false;
	      }

	    ++inputIndex;
	  }
	else
	  {
	    logger (INFO, BRIGHT_WHITE) <<
	      "Transaction << " << transactionHash <<
	      " contains input of unsupported type.";
	    return false;
	  }
      }

    return true;
  }

  bool Blockchain::is_tx_spendtime_unlocked (uint64_t unlock_time)
  {
    if (unlock_time < m_currency.maxBlockHeight ())
      {
	//interpret as block index
	if (getCurrentBlockchainHeight () - 1 +
	    m_currency.lockedTxAllowedDeltaBlocks () >= unlock_time)
	  return true;
	else
	  return false;
      }
    else
      {
	//interpret as time
	uint64_t current_time = static_cast < uint64_t > (time (NULL));
	if (current_time + m_currency.lockedTxAllowedDeltaSeconds () >=
	    unlock_time)
	  return true;
	else
	  return false;
      }

    return false;
  }

  bool Blockchain::check_tx_input (const KeyInput & txin,
				   const Crypto::Hash & tx_prefix_hash,
				   const std::vector < Crypto::Signature >
				   &sig, uint32_t * pmax_related_block_height)
  {
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);

    struct outputs_visitor
    {
      std::vector < const Crypto::PublicKey * >&m_results_collector;
        Blockchain & m_bch;
      LoggerRef logger;
        outputs_visitor (std::vector <
			 const Crypto::PublicKey * >&results_collector,
			 Blockchain & bch,
			 ILogger &
			 logger):m_results_collector (results_collector),
	m_bch (bch), logger (logger, "outputs_visitor")
      {
      }

      bool handle_output (const Transaction & tx,
			  const TransactionOutput & out,
			  size_t transactionOutputIndex)
      {
	//check tx unlock time
	if (!m_bch.is_tx_spendtime_unlocked (tx.unlockTime))
	  {
	    logger (INFO, BRIGHT_WHITE) <<
	      "One of outputs for one of inputs have wrong tx.unlockTime = "
	      << tx.unlockTime;
	    return false;
	  }

	if (out.target.type () != typeid (KeyOutput))
	  {
	    logger (INFO, BRIGHT_WHITE) <<
	      "Output have wrong type id, which=" << out.target.index();
	    return false;
	  }

	m_results_collector.push_back (&std::get< KeyOutput >
				       (out.target).key);
	return true;
      }
    };

    //check ring signature
    std::vector < const Crypto::PublicKey * >output_keys;
    outputs_visitor vi (output_keys, *this, logger.getLogger ());
    if (!scanOutputKeysForIndexes (txin, vi, pmax_related_block_height))
      {
	logger (INFO, BRIGHT_WHITE) <<
	  "Failed to get output keys for tx with amount = " <<
	  m_currency.formatAmount (txin.
				   amount) << " and count indexes " <<
	  txin.outputIndexes.size ();
	return false;
      }

    if (txin.outputIndexes.size () != output_keys.size ())
      {
	logger (INFO, BRIGHT_WHITE) <<
	  "Output keys for tx with amount = " << txin.amount <<
	  " and count indexes " << txin.
	  outputIndexes.size () << " returned wrong keys count " <<
	  output_keys.size ();
	return false;
      }

    if (!(sig.size () == output_keys.size ()))
      {
	logger (ERROR,
		BRIGHT_RED) << "internal error: tx signatures count=" <<
	  sig.size () << " mismatch with outputs keys count for inputs=" <<
	  output_keys.size ();
	return false;
      }

//zzx   if (isInCheckpointZone(getCurrentBlockchainHeight())) {
    if (m_is_in_checkpoint_zone)
      {
	return true;
      }

    static const Crypto::KeyImage I =
      { {0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}
    };
    static const Crypto::KeyImage L =
      { {0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58, 0xd6, 0x9c, 0xf7,
	 0xa2, 0xde, 0xf9, 0xde, 0x14, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10}
    };
    if (m_blocks.size () > 385000 && !(scalarmultKey (txin.keyImage, L) == I))
      {
	return false;
      }

    return Crypto::check_ring_signature (tx_prefix_hash, txin.keyImage,
					 output_keys, sig.data ());
  }

  uint64_t Blockchain::get_adjusted_time ()
  {
    //TODO: add collecting median time
    return time (NULL);
  }

  bool Blockchain::check_tx_outputs (const Transaction & tx) const
  {
    for (TransactionOutput out:tx.outputs)
      {
	if (out.target.type () == typeid (MultisignatureOutput))
	  {
	    if (tx.version < TRANSACTION_VERSION_2)
	      {
		logger (INFO,
			BRIGHT_WHITE) << getObjectHash (tx) <<
		  " contains multisignature output but have verion " <<
		  tx.version;
		return false;
	      }
	    else
	      {
		const auto & multisignatureOutput =std::get<
		  MultisignatureOutput > (out.target);
		if (multisignatureOutput.term != 0)
		  {
		    if (multisignatureOutput.term <
			m_currency.depositMinTerm ()
			|| multisignatureOutput.term >
			m_currency.depositMaxTerm ())
		      {
			logger (INFO,
				BRIGHT_WHITE) << getObjectHash (tx) <<
			  " multisignature output has invalid term: " <<
			  multisignatureOutput.term;
			return false;
		      }
		    else if (out.amount < m_currency.depositMinAmount ())
		      {
			logger (INFO,
				BRIGHT_WHITE) << getObjectHash (tx) <<
			  " multisignature output is a deposit output, but it has too small amount: "
			  << out.amount;
			return false;
		      }
		  }
	      }
	  }
      }

    return true;
  }
////////////////////////////////////////////
  bool Blockchain::check_block_timestamp_main (const Block & b)
  {
//$$$$
    uint64_t height = get_block_height (b);
    uint64_t ts = m_currency.blockFutureTimeLimit ();

    if (height >= Z_FORK_BLOCK_5)
      {
	ts = TIMESTAMP_HACK_1_FUTURE_TIME_LIMIT_Z;
      }
//$$$$  

    if (b.timestamp > get_adjusted_time () + ts)
      {
	logger (INFO, BRIGHT_WHITE) <<
	  "Timestamp of block with id: " << get_block_hash (b) << ", " <<
	  b.timestamp << ", bigger than adjusted time +" << ts << " s.";
	return false;
      }

    std::vector < uint64_t > timestamps;
    size_t offset =
      m_blocks.size () <=
      m_currency.timestampCheckWindow ()? 0 : m_blocks.size () -
      m_currency.timestampCheckWindow ();
    for (; offset != m_blocks.size (); ++offset)
      {
	timestamps.push_back (m_blocks[offset].bl.timestamp);
      }

    return check_block_timestamp (std::move (timestamps), b);
  }
////////////////////////////////////////////////////////////
  bool Blockchain::check_block_timestamp (std::vector < uint64_t > timestamps,
					  const Block & b)
  {
    if (timestamps.size () < m_currency.timestampCheckWindow ())
      {
	return true;
      }

    uint64_t median_ts = Common::medianValue (timestamps);

    if (b.timestamp < median_ts)
      {
	logger (INFO, BRIGHT_WHITE) <<
	  "Timestamp of block with id: " << get_block_hash (b) << ", " <<
	  b.timestamp << ", less than median of last " <<
	  m_currency.timestampCheckWindow () << " blocks, " << median_ts;
	return false;
      }

    return true;
  }
//////////////////////////////////////////////////////////
  bool Blockchain::checkBlockVersion (const Block & b,
				      const Crypto::Hash & blockHash)
  {
    uint64_t height = get_block_height (b);
    const uint8_t expectedBlockVersion =
      for_height_get_block_major_version (height);
    if (b.majorVersion != expectedBlockVersion)
      {
	logger (INFO,
		BRIGHT_WHITE) << "Block " << blockHash <<
	  " has wrong major version: " << static_cast <
	  int >(b.majorVersion) << ", at height " << height <<
	  " expected version is " << static_cast <
	  int >(expectedBlockVersion);
	return false;
      }

    return true;
  }

  bool Blockchain::checkRootBlockSize (const Block & b,
				       const Crypto::Hash & blockHash)
  {
    if (b.majorVersion >= BLOCK_MAJOR_VERSION_3)
      {
	auto serializer = makeRootBlockSerializer (b, false, false);
	size_t rootBlockSize;
	if (!getObjectBinarySize (serializer, rootBlockSize))
	  {
	    logger (ERROR, BRIGHT_RED) <<
	      "Block " << blockHash <<
	      ": failed to determine root block size";
	    return false;
	  }

	if (rootBlockSize > CryptoNote::MAX_ROOT_BLOCK_SIZE_Z)
	  {
	    logger (INFO, BRIGHT_WHITE)
	      << "Block "
	      << blockHash
	      << " contains too big root block: "
	      << rootBlockSize
	      << " bytes, expected no more than "
	      << CryptoNote::MAX_ROOT_BLOCK_SIZE_Z << " bytes";

	    return false;
	  }
      }

    return true;
  }
// --------------------------------///
  bool Blockchain::checkCumulativeBlockSize (const Crypto::Hash & blockId,
					     size_t cumulativeBlockSize,
					     uint64_t height)
  {
    size_t maxBlockCumulativeSize =
      m_currency.maxBlockCumulativeSize (height);
    if (cumulativeBlockSize > maxBlockCumulativeSize)
      {
	logger (INFO, BRIGHT_WHITE) <<
	  "Block " << blockId << " is too big: " << cumulativeBlockSize <<
	  " bytes, " << "exptected no more than " << maxBlockCumulativeSize <<
	  " bytes";
	return false;
      }

    return true;
  }
// --------------------------------///
// Returns true, if cumulativeSize is calculated precisely, else returns false.
  bool Blockchain::getBlockCumulativeSize (const Block & block,
					   size_t & cumulativeSize)
  {
    std::vector < Transaction > blockTxs;
    std::vector < Crypto::Hash > missedTxs;
    getTransactions (block.transactionHashes, blockTxs, missedTxs, true);

    cumulativeSize = getObjectBinarySize (block.baseTransaction);
  for (const Transaction & tx:blockTxs)
      {
	cumulativeSize += getObjectBinarySize (tx);
      }

    return missedTxs.empty ();
  }
// --------------------------------///
// Precondition: m_blockchain_lock is locked.
  bool Blockchain::update_next_comulative_size_limit ()
  {

    std::vector < size_t > sz;
    get_last_n_blocks_sizes (sz, m_currency.rewardBlocksWindow ());

    uint64_t median = Common::medianValue (sz);

    if (median <= parameters::CRYPTONOTE_BLOCK_GRANTED_FULL_REWARD_ZONE)
      {
	median = parameters::CRYPTONOTE_BLOCK_GRANTED_FULL_REWARD_ZONE;
      }

    m_current_block_cumul_sz_limit = median * 2;
    return true;
  }
// --------------------------------///
  void Blockchain::prepareBlocks (const std::vector < Block > &blocks)
  {
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);

    // Under the checkpoints nobody looks at the proof
    std::vector < Block > needed;
    uint32_t height = getCurrentBlockchainHeight ();
    Crypto::Hash previous = getTailId ();
    for (const Block & block:blocks)
      {
	if (block.previousBlockHash != previous)
	  {
	    break;
	  }
	if (!m_checkpoints.is_in_checkpoint_zone (height++))
	  {
	    needed.push_back (block);
	  }
	previous = get_block_hash (block);
      }
    m_proofs.prepare (needed);
  }

  bool Blockchain::addNewBlock (const Block & bl_,
				block_verification_context & bvc)
  {
    //copy block here to let modify block.target
    Block bl = bl_;
    Crypto::Hash id;
    if (!get_block_hash (bl, id))
      {
	logger (ERROR, BRIGHT_RED) <<
	  "Failed to get block hash, possible block has invalid format";
	bvc.m_verification_failed = true;
	return false;
      }

    bool add_result;

    {				//to avoid deadlock lets lock tx_pool for whole add/reorganize process
      std::lock_guard < decltype (m_tx_pool) > poolLock (m_tx_pool);
      std::lock_guard < decltype (m_blockchain_lock) >
	bcLock (m_blockchain_lock);

      if (haveBlock (id))
	{

	  logger (TRACE) << "block with id = " << id << " already exists";

	  bvc.m_already_exists = true;
	  return false;
	}

      uint32_t height = m_blocks.size ();

      //check that block refers to chain tail
      if (!(bl.previousBlockHash == getTailId ()))
	{

	  //chain switching or wrong block
	  bvc.m_added_to_main_chain = false;
	  add_result = handle_alternative_block (bl, id, bvc);

	}
      else
	{
	  //incoming block refers to parent at our chain tail (last block)
//zzx add_result = pushBlock(bl, id, bvc, ++height);
	  add_result = pushBlock (bl, bvc);

	  if (add_result)
	    {
	      sendMessage (BlockchainMessage (NewBlockMessage (id)));
	    }
	}
    }

    if (add_result && bvc.m_added_to_main_chain)
      {
	m_observerManager.notify (&IBlockchainStorageObserver::
				  blockchainUpdated);
      }

    return add_result;
  }

  const Blockchain::
    TransactionEntry & Blockchain::transactionByIndex (TransactionIndex index)
  {
    return m_blocks[index.block].transactions[index.transaction];
  }

  bool Blockchain::pushBlock (const Block & blockData,
			      block_verification_context & bvc)
  {
    std::vector < Transaction > transactions;
    if (!loadTransactions (blockData, transactions))
      {

	bvc.m_verification_failed = true;
	return false;
      }

    if (!pushBlock (blockData, transactions, bvc))
      {
	saveTransactions (transactions);
	return false;
      }

    return true;
  }
/*

bool Blockchain::pushBlock(const Block& blockData, const Crypto::Hash& id, block_verification_context& bvc, uint32_t height) {
  std::vector<Transaction> transactions;
  if (!loadTransactions(blockData, transactions, height)) {
    bvc.m_verification_failed = true;
    return false;
  }

  if (!pushBlock(blockData, transactions, id, bvc)) {
    saveTransactions(transactions, height);
    return false;
  }

  return true;
}
*/

  bool Blockchain::pushBlock (const Block & blockData,
			      const std::vector < Transaction > &transactions,
			      block_verification_context & bvc)
  {

    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);

    auto blockProcessingStart = std::chrono::steady_clock::now ();

    Crypto::Hash blockHash = get_block_hash (blockData);

    if (m_store->blockHeight (blockHash))
      {
	logger (ERROR, BRIGHT_RED) <<
	  "Block " << blockHash << " already exists in blockchain.";
	bvc.m_verification_failed = true;
	return false;
      }

    if (!checkBlockVersion (blockData, blockHash))
      {
	bvc.m_verification_failed = true;
	return false;
      }

    if (!checkRootBlockSize (blockData, blockHash))
      {
	bvc.m_verification_failed = true;
	return false;
      }

    if (blockData.previousBlockHash != getTailId ())
      {
	logger (INFO, BRIGHT_WHITE) <<
	  "Block " << blockHash << " has wrong previousBlockHash: " <<
	  blockData.previousBlockHash << ", expected: " << getTailId ();
	bvc.m_verification_failed = true;
	return false;
      }

    if (!check_block_timestamp_main (blockData))
      {
	logger (INFO, BRIGHT_WHITE) <<
	  "Block " << blockHash << " has invalid timestamp: " <<
	  blockData.timestamp;
	bvc.m_verification_failed = true;
	return false;
      }

    auto targetTimeStart = std::chrono::steady_clock::now ();
    difficulty_type currentDifficulty = getDifficultyForNextBlock ();
    auto target_calculating_time =
      std::chrono::duration_cast < std::chrono::milliseconds >
      (std::chrono::steady_clock::now () - targetTimeStart).count ();

    if (!(currentDifficulty))
      {
	logger (ERROR,
		BRIGHT_RED) << "!!!!!!!!! difficulty overhead !!!!!!!!!";
	return false;
      }

    auto longhashTimeStart = std::chrono::steady_clock::now ();
    Crypto::Hash proof_of_work = NULL_HASH;
    if (m_checkpoints.is_in_checkpoint_zone (getCurrentBlockchainHeight ()))
      {
	if (!m_checkpoints.check_block
	    (getCurrentBlockchainHeight (), blockHash))
	  {
	    logger (ERROR, BRIGHT_RED) << "CHECKPOINT VALIDATION FAILED";
	    bvc.m_verification_failed = true;
	    return false;
	  }
      }
    else
      {
	if (!m_proofs.proof (blockData, proof_of_work)
	    || !m_currency.checkProofOfWork (blockData, currentDifficulty, proof_of_work))
	  {
	    logger (INFO, BRIGHT_WHITE) <<
	      "Block " << blockHash << ", has too weak proof of work: " <<
	      proof_of_work << ", expected difficulty: " << currentDifficulty;
	    bvc.m_verification_failed = true;
	    return false;
	  }
      }

    auto longhash_calculating_time =
      std::chrono::duration_cast < std::chrono::milliseconds >
      (std::chrono::steady_clock::now () - longhashTimeStart).count ();

    if (!prevalidate_miner_transaction
	(blockData, static_cast < uint32_t > (m_blocks.size ())))
      {
	logger (INFO, BRIGHT_WHITE) <<
	  "Block " << blockHash << " failed to pass prevalidation";
	bvc.m_verification_failed = true;
	return false;
      }

    Crypto::Hash minerTransactionHash =
      getObjectHash (blockData.baseTransaction);

    BlockEntry block;
    block.bl = blockData;
    block.height = static_cast < uint32_t > (m_blocks.size ());
    block.transactions.resize (1);
    block.transactions[0].tx = blockData.baseTransaction;
    TransactionIndex transactionIndex =
      { block.height, static_cast < uint16_t > (0) };
    pushTransaction (block, minerTransactionHash, transactionIndex);

    size_t coinbase_blob_size =
      getObjectBinarySize (blockData.baseTransaction);
    size_t cumulative_block_size = coinbase_blob_size;
    uint64_t fee_summary = 0;
    uint64_t interestSummary = 0;
    for (size_t i = 0; i < transactions.size (); ++i)
      {
	const Crypto::Hash & tx_id = blockData.transactionHashes[i];
	block.transactions.resize (block.transactions.size () + 1);
	block.transactions.back ().tx = transactions[i];
	size_t blob_size = toBinaryArray (transactions[i]).size ();
	uint64_t fee =
	  m_currency.getTransactionAllInputsAmount (transactions[i]) -
	  getOutputAmount (transactions[i]);

	bool isTransactionValid = true;
	if (block.bl.majorVersion == BLOCK_MAJOR_VERSION_1
	    && transactions[i].version > TRANSACTION_VERSION_1)
	  {
	    isTransactionValid = false;
	    logger (INFO,
		    BRIGHT_WHITE) << "Block " << blockHash <<
	      " can't contain transaction " << tx_id <<
	      " because it has invalid version " << transactions[i].version;
	  }

	if (m_currency.strictRulesAt (block.height)
	    && hasDuplicateRingMembers (transactions[i]))
	  {
	    isTransactionValid = false;
	    logger (INFO,
		    BRIGHT_WHITE) << "Block " << blockHash <<
	      " has a transaction with repeated ring members: " << tx_id;
	  }

	if (!checkTransactionInputs (transactions[i]))
	  {
	    isTransactionValid = false;
	    logger (INFO,
		    BRIGHT_WHITE) << "Block " << blockHash <<
	      " has at least one transaction with wrong inputs: " << tx_id;
	  }

	if (!check_tx_outputs (transactions[i]))
	  {
	    isTransactionValid = false;
	    logger (INFO,
		    BRIGHT_WHITE) << "Transaction " << tx_id <<
	      " has at least one invalid output";
	  }

	if (!isTransactionValid)
	  {
	    logger (INFO,
		    BRIGHT_WHITE) << "Block " << blockHash <<
	      " has at least one invalid transaction: " << tx_id;
	    bvc.m_verification_failed = true;

	    block.transactions.pop_back ();
	    popTransactions (block, minerTransactionHash);
	    return false;
	  }

	++transactionIndex.transaction;
	pushTransaction (block, tx_id, transactionIndex);

	cumulative_block_size += blob_size;
	fee_summary += fee;

//zzx    interestSummary += m_currency.calculateTotalTransactionInterest(transactions[i], block.height);
	interestSummary +=
	  m_currency.calculateTotalTransactionInterest (transactions[i]);
      }

//zzx  if (!checkCumulativeBlockSize(blockHash, cumulative_block_size, m_blocks.size())) {
    if (!checkCumulativeBlockSize
	(blockHash, cumulative_block_size, block.height))
      {

	// The transactions have already been put into the index. They used to stay there, and their coins could not be spent.
	popTransactions (block, minerTransactionHash);
	bvc.m_verification_failed = true;
	return false;
      }

    int64_t emissionChange = 0;
    uint64_t reward = 0;
    uint64_t already_generated_coins =
      m_blocks.empty ()? 0 : m_blocks.back ().already_generated_coins;

    if (!validate_miner_transaction
	(blockData, block.height, cumulative_block_size,
	 already_generated_coins, fee_summary, reward, emissionChange,
	 getPrevBlockHash ()))
      {
	logger (INFO,
		BRIGHT_WHITE) << "Block " << blockHash <<
	  " has invalid miner transaction";
	bvc.m_verification_failed = true;
	popTransactions (block, minerTransactionHash);
	return false;
      }

    //block.height = static_cast<uint32_t>(m_blocks.size());
    block.block_cumulative_size = cumulative_block_size;
    block.cumulative_difficulty = currentDifficulty;
    block.already_generated_coins =
      already_generated_coins + emissionChange + interestSummary;
    if (m_blocks.size () > 0)
      {
	block.cumulative_difficulty += m_blocks.back ().cumulative_difficulty;
      }

    pushBlock (block, blockHash);

    auto block_processing_time =
      std::chrono::duration_cast < std::chrono::milliseconds >
      (std::chrono::steady_clock::now () - blockProcessingStart).count ();

    logger (DEBUGGING) <<
      "+++++ BLOCK SUCCESSFULLY ADDED" << ENDL << "id:\t" << blockHash
      << ENDL << "PoW:\t" << proof_of_work
      << ENDL << "HEIGHT " << block.height << ", difficulty:\t" <<
      currentDifficulty << ENDL << "block reward: " <<
      m_currency.formatAmount (reward) << ", fee = " <<
      m_currency.formatAmount (fee_summary) << ", coinbase_blob_size: " <<
      coinbase_blob_size << ", cumulative size: " << cumulative_block_size <<
      ", " << block_processing_time << "(" << target_calculating_time << "/"
      << longhash_calculating_time << ")ms";

    bvc.m_added_to_main_chain = true;

//  m_upgradeDetectorV2.blockPushed();
//  m_upgradeDetectorV3.blockPushed();
//  m_upgradeDetectorV4.blockPushed();

    update_next_comulative_size_limit ();

    return true;
  }

  void Blockchain::pushBlock (const BlockEntry & block, const Crypto::Hash & blockHash)
  {
    m_blocks.push (blockHash, block.bl.timestamp, block);
    m_store->commitIfTime ();
  }

  void Blockchain::popBlock (const Crypto::Hash & blockHash)
  {
    if (m_blocks.empty ())
      {
	logger (ERROR, BRIGHT_RED) <<
	  "Attempt to pop block from empty blockchain.";
	return;
      }

    std::vector < Transaction >
      transactions (m_blocks.back ().transactions.size () - 1);
    for (size_t i = 0; i < m_blocks.back ().transactions.size () - 1; ++i)
      {
	transactions[i] = m_blocks.back ().transactions[1 + i].tx;
      }

    //zzx saveTransactions(transactions, height);
    saveTransactions (transactions);
    removeLastBlock ();
  }

  bool Blockchain::pushTransaction (BlockEntry & block,
				    const Crypto::Hash & transactionHash,
				    TransactionIndex transactionIndex)
  {
    TransactionEntry & transaction = block.transactions[transactionIndex.transaction];
    return indexTransaction (transaction.tx, transactionHash, transactionIndex, transaction.m_global_output_indexes);
  }

  bool Blockchain::indexTransaction (const Transaction & transaction, const Crypto::Hash & transactionHash,
				     TransactionIndex transactionIndex, std::vector < uint32_t > &outputIndexes)
  {
    if (!m_store->addTransaction (transactionHash, transactionIndex))
      {
	logger (ERROR, BRIGHT_RED) << "Duplicate transaction was pushed to blockchain.";
	return false;
      }

    if (!checkMultisignatureInputsDiff (transaction))
      {
	logger (ERROR, BRIGHT_RED) << "Double spending transaction was pushed to blockchain.";
	m_store->removeTransaction (transactionHash);
	return false;
      }

    for (size_t i = 0; i < transaction.inputs.size (); ++i)
      {
	if (transaction.inputs[i].type () == typeid (KeyInput)
	    && !m_store->addSpent (std::get< KeyInput > (transaction.inputs[i]).keyImage))
	  {
	    logger (ERROR, BRIGHT_RED) << "Double spending transaction was pushed to blockchain.";
	    while (i-- > 0)
	      {
		if (transaction.inputs[i].type () == typeid (KeyInput))
		  {
		    m_store->removeSpent (std::get< KeyInput > (transaction.inputs[i]).keyImage);
		  }
	      }
	    m_store->removeTransaction (transactionHash);
	    return false;
	  }
      }

  for (const auto & input:transaction.inputs)
      {
	if (input.type () == typeid (MultisignatureInput))
	  {
	    const MultisignatureInput & in =std::get< MultisignatureInput > (input);
	    m_store->useMultisignature (in.amount, in.outputIndex, true);
	  }
      }

    outputIndexes.assign (transaction.outputs.size (), 0);
    for (uint16_t i = 0; i < transaction.outputs.size (); ++i)
      {
	const TransactionOutput & output = transaction.outputs[i];
	if (output.target.type () == typeid (KeyOutput))
	  {
	    outputIndexes[i] = m_store->pushOutput (output.amount, { transactionIndex, i });
	  }
	else if (output.target.type () == typeid (MultisignatureOutput))
	  {
	    outputIndexes[i] = m_store->pushMultisignature (output.amount, { transactionIndex, i });
	  }
      }

    Crypto::Hash paymentId;
    if (BlockchainExplorerDataBuilder::getPaymentId (transaction, paymentId))
      {
	m_store->addPaymentId (paymentId, transactionHash);
      }

    return true;
  }

  void Blockchain::popTransaction (const Transaction & transaction,
				   const Crypto::Hash & transactionHash)
  {
    const auto broken = [this] (const char *what)
    {
      logger (ERROR, BRIGHT_RED) << "Blockchain consistency broken - " << what;
    };

    const auto position = m_store->transaction (transactionHash);
    if (!position)
      {
	broken ("cannot find transaction by hash.");
	return;
      }

    for (size_t i = transaction.outputs.size (); i-- > 0;)
      {
	const TransactionOutput & output = transaction.outputs[i];
	const OutputPosition expected { *position, static_cast < uint16_t > (i) };
	if (output.target.type () == typeid (KeyOutput))
	  {
	    const uint32_t count = m_store->outputCount (output.amount);
	    if (count == 0 || m_store->output (output.amount, count - 1) != expected)
	      {
		broken ("the last output of the amount is of another transaction.");
		continue;
	      }
	    m_store->popOutput (output.amount);
	  }
	else if (output.target.type () == typeid (MultisignatureOutput))
	  {
	    const uint32_t count = m_store->multisignatureCount (output.amount);
	    bool isUsed = false;
	    if (count == 0 || m_store->multisignature (output.amount, count - 1, isUsed) != expected)
	      {
		broken ("the last multisignature output of the amount is of another transaction.");
		continue;
	      }
	    if (isUsed)
	      {
		broken ("attempting to remove used output.");
		continue;
	      }
	    m_store->popMultisignature (output.amount);
	  }
      }

  for (const auto & input:transaction.inputs)
      {
	if (input.type () == typeid (KeyInput))
	  {
	    if (!m_store->removeSpent (std::get< KeyInput > (input).keyImage))
	      {
		broken ("cannot find spent key.");
	      }
	  }
	else if (input.type () == typeid (MultisignatureInput))
	  {
	    const MultisignatureInput & in =std::get< MultisignatureInput > (input);
	    m_store->useMultisignature (in.amount, in.outputIndex, false);
	  }
      }

    Crypto::Hash paymentId;
    if (BlockchainExplorerDataBuilder::getPaymentId (transaction, paymentId))
      {
	m_store->removePaymentId (paymentId, transactionHash);
      }
    m_store->removeTransaction (transactionHash);
  }

  void Blockchain::popTransactions (const BlockEntry & block,
				    const Crypto::Hash & minerTransactionHash)
  {
    for (size_t i = 0; i < block.transactions.size () - 1; ++i)
      {
	popTransaction (block.transactions
			[block.transactions.size () - 1 - i].tx,
			block.bl.transactionHashes[block.
						   transactions.size () - 2 -
						   i]);
      }

    popTransaction (block.bl.baseTransaction, minerTransactionHash);
  }

  bool Blockchain::validateInput (const MultisignatureInput & input,
				  const Crypto::Hash & transactionHash,
				  const Crypto::Hash & transactionPrefixHash,
				  const std::vector < Crypto::Signature >
				  &transactionSignatures)
  {
    assert (input.signatureCount == transactionSignatures.size ());
    bool isUsed = false;
    const auto position = m_store->multisignature (input.amount, input.outputIndex, isUsed);
    if (!position)
      {
	logger (DEBUGGING) <<
	  "Transaction << " << transactionHash <<
	  " contains multisignature input with invalid amount or outputIndex.";
	return false;
      }
    if (isUsed)
      {
	logger (DEBUGGING) <<
	  "Transaction << " << transactionHash <<
	  " contains double spending multisignature input.";
	return false;
      }

    const Transaction & outputTransaction = transactionByIndex (position->transaction).tx;
    if (!is_tx_spendtime_unlocked (outputTransaction.unlockTime))
      {
	logger (DEBUGGING) <<
	  "Transaction << " << transactionHash <<
	  " contains multisignature input which points to a locked transaction.";
	return false;
      }

    assert (outputTransaction.outputs[position->output].amount ==
	    input.amount);
    assert (outputTransaction.outputs[position->output].
	    target.type () == typeid (MultisignatureOutput));
    const MultisignatureOutput & output =std::get< MultisignatureOutput >
      (outputTransaction.outputs[position->output].target);
    if (input.signatureCount != output.requiredSignatureCount)
      {
	logger (DEBUGGING) <<
	  "Transaction << " << transactionHash <<
	  " contains multisignature input with invalid signature count.";
	return false;
      }

    if (input.term != output.term)
      {
	logger (DEBUGGING) << "Transaction << " << transactionHash <<
	  " contains multisignature input with invalid term.";
	return false;
      }

    if (output.term != 0
	&& position->transaction.block + output.term >
	getCurrentBlockchainHeight ())
      {
	logger (DEBUGGING) << "Transaction << " << transactionHash <<
	  " contains multisignature input that spends locked deposit output";
	return false;
      }

    size_t inputSignatureIndex = 0;
    size_t outputKeyIndex = 0;
    while (inputSignatureIndex < input.signatureCount)
      {
	if (outputKeyIndex == output.keys.size ())
	  {
	    logger (DEBUGGING) <<
	      "Transaction << " << transactionHash <<
	      " contains multisignature input with invalid signatures.";
	    return false;
	  }

	if (Crypto::check_signature (transactionPrefixHash,
				     output.keys[outputKeyIndex],
				     transactionSignatures
				     [inputSignatureIndex]))
	  {
	    ++inputSignatureIndex;
	  }

	++outputKeyIndex;
      }

    return true;
  }

  bool Blockchain::rollbackBlockchainTo (uint32_t height)
  {
    std::lock_guard < decltype (m_tx_pool) > poolLock (m_tx_pool);
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);
    if (height + 1 >= m_blocks.size ())
      {
	return false;
      }

    logger (INFO, BRIGHT_WHITE) << "Rolling back blockchain from " << m_blocks.size () - 1 << " to " << height;
    // They hang on the blocks that are about to disappear.
    m_alternative_chains.clear ();
    m_orthanBlocksIndex.clear ();
    while (height + 1 < m_blocks.size ())
      {
	removeLastBlock ();
	m_store->commitIfTime ();
      }
    m_store->commit ();
    update_next_comulative_size_limit ();
    logger (INFO, BRIGHT_WHITE) << "Rollback complete. Synchronization will resume.";
    return true;
  }

  // The transactions of the block are forgotten. See popBlock() if they are still needed.
  bool Blockchain::removeLastBlock ()
  {
    if (m_blocks.empty ())
      {
	logger (ERROR, BRIGHT_RED) <<
	  "Attempt to pop block from empty blockchain.";
	return false;
      }

    const BlockEntry & block = m_blocks.back ();
    const uint64_t timestamp = block.bl.timestamp;
    popTransactions (block, getObjectHash (block.bl.baseTransaction));
    m_blocks.pop (timestamp);
    return true;
  }

  bool Blockchain::getLowerBound (uint64_t timestamp, uint64_t startOffset,
				  uint32_t & height)
  {
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);

    assert (startOffset < m_blocks.size ());

    // The times of the blocks do not go strictly up, but the wallet asks with a reserve.
    const uint64_t wanted = timestamp - m_currency.blockFutureTimeLimit ();
    uint64_t from = startOffset;
    uint64_t to = m_blocks.size ();
    while (from < to)
      {
	const uint64_t middle = from + (to - from) / 2;
	if (m_blocks[middle].bl.timestamp < wanted)
	  {
	    from = middle + 1;
	  }
	else
	  {
	    to = middle;
	  }
      }
    if (from == m_blocks.size ())
      {
	return false;
      }

    height = static_cast < uint32_t > (from);
    return true;
  }

  std::vector < Crypto::Hash > Blockchain::getBlockIds (uint32_t startHeight,
							uint32_t maxCount)
  {
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);
    return m_store->blockHashes (startHeight, maxCount);
  }

  bool Blockchain::getBlockContainingTransaction (const Crypto::Hash & txId,
						  Crypto::Hash & blockId,
						  uint32_t & blockHeight)
  {
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);
    const auto position = m_store->transaction (txId);
    if (!position)
      {
	return false;
      }
    blockHeight = position->block;
    blockId = m_store->blockHash (blockHeight);
    return true;
  }

  bool Blockchain::getAlreadyGeneratedCoins (const Crypto::Hash & hash,
					     uint64_t & generatedCoins)
  {
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);

    // try to find block in main chain
    if (const auto height = m_store->blockHeight (hash))
      {
	generatedCoins = m_blocks[*height].already_generated_coins;
	return true;
      }

    // try to find block in alternative chain
    auto blockByHashIterator = m_alternative_chains.find (hash);
    if (blockByHashIterator != m_alternative_chains.end ())
      {
	generatedCoins = blockByHashIterator->second.already_generated_coins;
	return true;
      }

    logger (DEBUGGING) << "Can't find block with hash " << hash <<
      " to get already generated coins.";
    return false;
  }

  bool Blockchain::getBlockSize (const Crypto::Hash & hash, size_t & size)
  {
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);

    // try to find block in main chain
    if (const auto height = m_store->blockHeight (hash))
      {
	size = m_blocks[*height].block_cumulative_size;
	return true;
      }

    // try to find block in alternative chain
    auto blockByHashIterator = m_alternative_chains.find (hash);
    if (blockByHashIterator != m_alternative_chains.end ())
      {
	size = blockByHashIterator->second.block_cumulative_size;
	return true;
      }

    logger (DEBUGGING) << "Can't find block with hash " << hash <<
      " to get block size.";
    return false;
  }

  bool Blockchain::getMultisigOutputReference (const MultisignatureInput &
					       txInMultisig,
					       std::pair < Crypto::Hash,
					       size_t > &outputReference)
  {
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);
    bool isUsed = false;
    const auto position = m_store->multisignature (txInMultisig.amount, txInMultisig.outputIndex, isUsed);
    if (!position)
      {
	logger (DEBUGGING) <<
	  "Transaction contains multisignature input with invalid amount or outputIndex.";
	return false;
      }
    outputReference.first = getObjectHash (transactionByIndex (position->transaction).tx);
    outputReference.second = position->output;
    return true;
  }

  bool Blockchain::getGeneratedTransactionsNumber (uint32_t height,
						   uint64_t &
						   generatedTransactions)
  {
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);
    const auto count = m_store->transactionCountAt (height);
    generatedTransactions = count.value_or (0);
    return count.has_value ();
  }

  bool Blockchain::getOrphanBlockIdsByHeight (uint32_t height,
					      std::vector < Crypto::Hash >
					      &blockHashes)
  {
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);
    return m_orthanBlocksIndex.find (height, blockHashes);
  }

  bool Blockchain::getBlockIdsByTimestamp (uint64_t timestampBegin,
					   uint64_t timestampEnd,
					   uint32_t blocksNumberLimit,
					   std::vector < Crypto::Hash >
					   &hashes,
					   uint32_t &
					   blocksNumberWithinTimestamps)
  {
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);
    blocksNumberWithinTimestamps = m_store->blocksByTime (timestampBegin, timestampEnd, blocksNumberLimit, hashes);
    return blocksNumberWithinTimestamps > 0 && blocksNumberLimit > 0;
  }

  bool Blockchain::
    getTransactionIdsByPaymentId (const Crypto::Hash & paymentId,
				  std::vector < Crypto::Hash >
				  &transactionHashes)
  {
    std::lock_guard < decltype (m_blockchain_lock) > lk (m_blockchain_lock);
    const auto found = m_store->transactionsByPaymentId (paymentId);
    transactionHashes.insert (transactionHashes.end (), found.begin (), found.end ());
    return !found.empty ();
  }

//zzx bool Blockchain::loadTransactions(const Block& block, std::vector<Transaction>& transactions, uint32_t height) {
  bool Blockchain::loadTransactions (const Block & block,
				     std::vector < Transaction >
				     &transactions)
  {
    transactions.resize (block.transactionHashes.size ());
    size_t transactionSize;
    uint64_t fee;
    for (size_t i = 0; i < block.transactionHashes.size (); ++i)
      {
	if (!m_tx_pool.take_tx (block.transactionHashes[i], transactions[i],
				transactionSize, fee))
	  {
	    tx_verification_context context;
	    for (size_t j = 0; j < i; ++j)
	      {

//zzx   if (!m_tx_pool.add_tx(transactions[i - 1 - j], context, true, height)
		if (!m_tx_pool.add_tx
		    (transactions[i - 1 - j], context, true))
		  {
		    throw std::runtime_error
		      ("Blockchain::loadTransactions, failed to add transaction to pool");
		  }
	      }

	    return false;
	  }
      }

    return true;
  }

//zzx void Blockchain::saveTransactions(const std::vector<Transaction>& transactions, uint32_t height) {
  void Blockchain::saveTransactions (const std::vector < Transaction >
				     &transactions)
  {
    tx_verification_context context;
    for (size_t i = 0; i < transactions.size (); ++i)
      {
//zzx     if (!m_tx_pool.add_tx(transactions[transactions.size() - 1 - i], context, true, height)) {
	if (!m_tx_pool.add_tx
	    (transactions[transactions.size () - 1 - i], context, true))
	  {
	    throw std::runtime_error
	      ("Blockchain::saveTransactions, failed to add transaction to pool");
	  }
      }
  }

  bool Blockchain::addMessageQueue (MessageQueue < BlockchainMessage >
				    &messageQueue)
  {
    return m_messageQueueList.insert (messageQueue);
  }

  bool Blockchain::removeMessageQueue (MessageQueue < BlockchainMessage >
				       &messageQueue)
  {
    return m_messageQueueList.remove (messageQueue);
  }

  void Blockchain::sendMessage (const BlockchainMessage & message)
  {
    for (IntrusiveLinkedList < MessageQueue <
	 BlockchainMessage >>::iterator iter = m_messageQueueList.begin ();
	 iter != m_messageQueueList.end (); ++iter)
      {
	iter->push (message);
      }
  }

  bool Blockchain::isBlockInMainChain (const Crypto::Hash & blockId)
  {
    return m_store->blockHeight (blockId).has_value ();
  }

  bool Blockchain::isInCheckpointZone (const uint32_t height)
  {
    return m_checkpoints.is_in_checkpoint_zone (height);
  }

}
