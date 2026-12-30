// Copyright (c) 2011-2016 The Cryptonote developers
// Copyright (c) 2014-2017 XDN-project developers
////////////////////////////////////////////////////////////////////////////

#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include "../CryptoNoteConfig.h"
#include "../crypto/hash.h"
#include "../Logging/LoggerRef.h"
#include "CryptoNoteBasic.h"
#include "Difficulty.h"
////////////////////////////////////////////////////////////////////////////

namespace CryptoNote {

class AccountBase;

class Currency {
public:
  uint64_t maxBlockHeight() const { return m_maxBlockHeight; }
  size_t maxBlockBlobSize() const { return m_maxBlockBlobSize; }
  size_t maxTxSize() const { return m_maxTxSize; }
  uint64_t publicAddressBase58Prefix() const { return m_publicAddressBase58Prefix; }
  size_t minedMoneyUnlockWindow() const { return m_minedMoneyUnlockWindow; }

  size_t timestampCheckWindow() const { return m_timestampCheckWindow; }
  uint64_t blockFutureTimeLimit() const { return m_blockFutureTimeLimit; }

  uint64_t moneySupply() const { return m_moneySupply; }

  size_t rewardBlocksWindow() const { return m_rewardBlocksWindow; }
  size_t blockGrantedFullRewardZone() const { return parameters::CRYPTONOTE_BLOCK_GRANTED_FULL_REWARD_ZONE; }
  size_t blockGrantedFullRewardZoneByBlockVersion(uint8_t blockMajorVersion) const;
  size_t minerTxBlobReservedSize() const { return m_minerTxBlobReservedSize; }

  size_t numberOfDecimalPlaces() const { return m_numberOfDecimalPlaces; }
  uint64_t coin() const { return m_coin; }

  uint64_t minimumFee() const { return m_mininumFee; }
  uint64_t defaultDustThreshold() const { return m_defaultDustThreshold; }

  uint64_t difficultyTarget() const { return m_difficultyTarget; }
  size_t difficultyWindow() const { return m_difficultyWindow; }
  size_t difficultyLag() const { return m_difficultyLag; }
  size_t difficultyCut() const { return m_difficultyCut; }
  size_t difficultyBlocksCount() const { return m_difficultyWindow + m_difficultyLag; }

  bool depositsEnabled() const { return m_depositMaxTerm != 0; }
  uint64_t depositMinAmount() const { return m_depositMinAmount; }
  uint32_t depositMinTerm() const { return m_depositMinTerm; }
  uint32_t depositMaxTerm() const { return m_depositMaxTerm; }
  uint64_t depositMinTotalRateFactor() const { return m_depositMinTotalRateFactor; }
  uint64_t depositMaxTotalRate() const { return m_depositMaxTotalRate; }

  size_t maxBlockSizeInitial() const { return m_maxBlockSizeInitial; }
  uint64_t maxBlockSizeGrowthSpeedNumerator() const { return m_maxBlockSizeGrowthSpeedNumerator; }
  uint64_t maxBlockSizeGrowthSpeedDenominator() const { return m_maxBlockSizeGrowthSpeedDenominator; }

  uint64_t lockedTxAllowedDeltaSeconds() const { return m_lockedTxAllowedDeltaSeconds; }
  size_t lockedTxAllowedDeltaBlocks() const { return m_lockedTxAllowedDeltaBlocks; }

  uint64_t mempoolTxLiveTime() const { return m_mempoolTxLiveTime; }
  uint64_t mempoolTxFromAltBlockLiveTime() const { return m_mempoolTxFromAltBlockLiveTime; }
  uint64_t numberOfPeriodsToForgetTxDeletedFromPool() const { return m_numberOfPeriodsToForgetTxDeletedFromPool; }

  uint32_t upgradeHeight(uint8_t majorVersion) const;
//  unsigned int upgradeVotingThreshold() const { return m_upgradeVotingThreshold; }
//  uint32_t upgradeVotingWindow() const { return m_upgradeVotingWindow; }
//  uint32_t upgradeWindow() const { return m_upgradeWindow; }
//  uint32_t minNumberVotingBlocks() const { return (m_upgradeVotingWindow * m_upgradeVotingThreshold + 99) / 100; }
//  uint32_t maxUpgradeDistance() const { return 7 * m_upgradeWindow; }
//  uint32_t calculateUpgradeHeight(uint32_t voteCompleteHeight) const { return voteCompleteHeight + m_upgradeWindow; }

  size_t fusionTxMaxSize() const { return m_fusionTxMaxSize; }
  size_t fusionTxMinInputCount() const { return m_fusionTxMinInputCount; }
  size_t fusionTxMinInOutCountRatio() const { return m_fusionTxMinInOutCountRatio; }

  const std::string& blocksFileName() const { return m_blocksFileName; }
  const std::string& txPoolFileName() const { return m_txPoolFileName; }

  bool isTestnet() const { return m_testnet; }

  const Block& genesisBlock() const { return m_genesisBlock; }
  const Crypto::Hash& genesisBlockHash() const { return m_genesisBlockHash; }

  bool getBlockReward(size_t medianSize, size_t currentBlockSize, uint64_t alreadyGeneratedCoins, uint64_t fee, uint32_t height,
    uint64_t& reward, int64_t& emissionChange, const Crypto::Hash last_BlockHash = NULL_HASH) const;
  uint64_t calculateInterest(uint64_t amount, uint32_t term) const;
  uint64_t calculateTotalTransactionInterest(const Transaction& tx) const;
  uint64_t getTransactionInputAmount(const TransactionInput& in) const;
  uint64_t getTransactionAllInputsAmount(const Transaction& tx) const;
  bool getTransactionFee(const Transaction& tx, uint64_t & fee) const;
  uint64_t getTransactionFee(const Transaction& tx) const;
  size_t maxBlockCumulativeSize(uint64_t height) const;

  // See KNOWN_FORGERY
  bool isKnownForgery(uint32_t height, const Transaction& tx) const;
  // See FORK_HEIGHT
  uint32_t forkHeight() const { return m_forkHeight; }
  bool forkedAt(uint64_t height) const { return height >= m_forkHeight; }
  uint64_t difficultyTargetAt(uint64_t height) const { return forkedAt(height) ? parameters::DIFFICULTY_TARGET_FORK : m_difficultyTarget; }
  uint32_t minedMoneyUnlockWindowAt(uint64_t height) const {
    return static_cast<uint32_t>(forkedAt(height) ? parameters::MINED_MONEY_UNLOCK_WINDOW_FORK : m_minedMoneyUnlockWindow);
  }
  // See LEAST_HASHRATE. The same machines give more hashes after the fork
  uint64_t leastHashrateAt(uint64_t height) const {
    return forkedAt(height) ? parameters::LEAST_HASHRATE * parameters::ARGON2_SPEEDUP_NUMERATOR / parameters::ARGON2_SPEEDUP_DENOMINATOR : parameters::LEAST_HASHRATE;
  }
  // reward is what getBlockReward() returned: the fee is already inside
  bool isMinerRewardValid(uint64_t minerReward, uint64_t reward, uint64_t fee, uint32_t height) const;
  // For the eyes only: the miner has won a hundred ordinary rewards or more. Twice the reward comes in every tenth block and is no event
  bool isPrize(uint32_t height, uint64_t reward) const;

  bool constructMinerTx(uint32_t height, size_t medianSize, uint64_t alreadyGeneratedCoins, size_t currentBlockSize,
    uint64_t fee, const AccountPublicAddress& minerAddress, Transaction& tx,
    const BinaryArray& extraNonce = BinaryArray(), size_t maxOuts = 1, const Crypto::Hash last_BlockHash = NULL_HASH) const;

  bool isFusionTransaction(const Transaction& transaction) const;
  bool isFusionTransaction(const Transaction& transaction, size_t size) const;
  bool isFusionTransaction(const std::vector<uint64_t>& inputsAmounts, const std::vector<uint64_t>& outputsAmounts, size_t size) const;
  bool isAmountApplicableInFusionTransactionInput(uint64_t amount, uint64_t threshold) const;
  bool isAmountApplicableInFusionTransactionInput(uint64_t amount, uint64_t threshold, uint8_t& amountPowerOfTen) const;

  std::string accountAddressAsString(const AccountBase& account) const;
  std::string accountAddressAsString(const AccountPublicAddress& accountPublicAddress) const;
  bool parseAccountAddressString(const std::string& str, AccountPublicAddress& addr) const;

  std::string formatAmount(uint64_t amount) const;
  std::string formatAmount(int64_t amount) const;
  bool parseAmount(const std::string& str, uint64_t& amount) const;

  difficulty_type nextDifficultyFork(const std::vector<uint64_t>& timestamps, const std::vector<difficulty_type>& cumulativeDifficulties, uint64_t height) const;
	difficulty_type nextDifficulty(std::vector<uint64_t> timestamps, std::vector<difficulty_type> cumulativeDifficulties, size_t height) const;
	difficulty_type nextDifficultyOld(std::vector<uint64_t> timestamps, std::vector<difficulty_type> cumulativeDifficulties, size_t height) const;
	difficulty_type nextDifficultyZawy(std::vector<uint64_t> timestamps, std::vector<difficulty_type> cumulativeDifficulties, size_t _difficultyWindow, uint64_t target) const;
	
  // The hash is of this block, see getProofOfWorkBlob()
  bool checkProofOfWork(const Block& block, difficulty_type difficulty, const Crypto::Hash& proofOfWork) const;
  bool checkProofOfWork(Crypto::cn_context& context, const Block& block, difficulty_type currentDiffic, Crypto::Hash& proofOfWork) const;

  size_t getApproximateMaximumInputCount(size_t transactionSize, size_t outputCount, size_t mixinCount) const;

private:
  Currency(Logging::ILogger& log) : logger(log, "currency") {
  }

  bool init();
  bool generateGenesisBlock();
  
	uint64_t CalcReward(uint64_t alreadyGeneratedCoins, uint32_t height, const Crypto::Hash last_BlockHash = NULL_HASH) const;
	uint64_t CalcLockDuration(uint32_t _height, const Crypto::Hash _last_block_hash) const;
	uint64_t Lottery(const Crypto::Hash lbh) const;
	uint64_t LotteryRewardFactor(const uint64_t _level) const;
	uint64_t LotteryLockFactor(const uint64_t _level) const;

private:
  uint64_t m_maxBlockHeight;
  size_t m_maxBlockBlobSize;
  size_t m_maxTxSize;
  uint64_t m_publicAddressBase58Prefix;
  size_t m_minedMoneyUnlockWindow;

  size_t m_timestampCheckWindow;
  uint64_t m_blockFutureTimeLimit;

  uint64_t m_moneySupply;

  size_t m_rewardBlocksWindow;
//  size_t m_blockGrantedFullRewardZone;
  size_t m_minerTxBlobReservedSize;

  size_t m_numberOfDecimalPlaces;
  uint64_t m_coin;

  uint64_t m_mininumFee;
  uint64_t m_defaultDustThreshold;

  uint64_t m_difficultyTarget;
  size_t m_difficultyWindow;
  size_t m_difficultyLag;
  size_t m_difficultyCut;

  // Soldo has no deposits. Zero means "off"; without it these fields held garbage and every node had its own rules.
  uint64_t m_depositMinAmount = 0;
  uint32_t m_depositMinTerm = 0;
  uint32_t m_depositMaxTerm = 0;
  uint64_t m_depositMinTotalRateFactor = 0;
  uint64_t m_depositMaxTotalRate = 0;

  uint32_t m_forkHeight = parameters::FORK_HEIGHT;
  KnownForgery m_knownForgery = KNOWN_FORGERY;

  size_t m_maxBlockSizeInitial;
  uint64_t m_maxBlockSizeGrowthSpeedNumerator;
  uint64_t m_maxBlockSizeGrowthSpeedDenominator;

  uint64_t m_lockedTxAllowedDeltaSeconds;
  size_t m_lockedTxAllowedDeltaBlocks;

  uint64_t m_mempoolTxLiveTime;
  uint64_t m_mempoolTxFromAltBlockLiveTime;
  uint64_t m_numberOfPeriodsToForgetTxDeletedFromPool;

//  uint32_t m_upgradeHeightV2;
//  uint32_t m_upgradeHeightV3;
//  uint32_t m_upgradeHeightV4;

//  unsigned int m_upgradeVotingThreshold;
//  uint32_t m_upgradeVotingWindow;
//  uint32_t m_upgradeWindow;

  size_t m_fusionTxMaxSize;
  size_t m_fusionTxMinInputCount;
  size_t m_fusionTxMinInOutCountRatio;

  std::string m_blocksFileName;
  std::string m_txPoolFileName;

  static const std::vector<uint64_t> PRETTY_AMOUNTS;

  bool m_testnet;

  Block m_genesisBlock;
  Crypto::Hash m_genesisBlockHash;

  Logging::LoggerRef logger;

  friend class CurrencyBuilder;
};

class CurrencyBuilder {
public:
  CurrencyBuilder(Logging::ILogger& log);

  Currency currency() {
    if (!m_currency.init()) {
      throw std::runtime_error("Failed to initialize currency object");
    }
    return m_currency;
  }




  CurrencyBuilder& maxBlockNumber(uint64_t val) { m_currency.m_maxBlockHeight = val; return *this; }
  CurrencyBuilder& maxBlockBlobSize(size_t val) { m_currency.m_maxBlockBlobSize = val; return *this; }
  CurrencyBuilder& maxTxSize(size_t val) { m_currency.m_maxTxSize = val; return *this; }
  CurrencyBuilder& publicAddressBase58Prefix(uint64_t val) { m_currency.m_publicAddressBase58Prefix = val; return *this; }
  CurrencyBuilder& minedMoneyUnlockWindow(size_t val) { m_currency.m_minedMoneyUnlockWindow = val; return *this; }

  CurrencyBuilder& timestampCheckWindow(size_t val) { m_currency.m_timestampCheckWindow = val; return *this; }
  CurrencyBuilder& blockFutureTimeLimit(uint64_t val) { m_currency.m_blockFutureTimeLimit = val; return *this; }

  CurrencyBuilder& moneySupply(uint64_t val) { m_currency.m_moneySupply = val; return *this; }

  CurrencyBuilder& rewardBlocksWindow(size_t val) { m_currency.m_rewardBlocksWindow = val; return *this; }
//  CurrencyBuilder& blockGrantedFullRewardZone(size_t val) { m_currency.m_blockGrantedFullRewardZone = val; return *this; }
  CurrencyBuilder& minerTxBlobReservedSize(size_t val) { m_currency.m_minerTxBlobReservedSize = val; return *this; }

  CurrencyBuilder& numberOfDecimalPlaces(size_t val);

  CurrencyBuilder& mininumFee(uint64_t val) { m_currency.m_mininumFee = val; return *this; }
  CurrencyBuilder& defaultDustThreshold(uint64_t val) { m_currency.m_defaultDustThreshold = val; return *this; }

  CurrencyBuilder& difficultyTarget(uint64_t val) { m_currency.m_difficultyTarget = val; return *this; }
  CurrencyBuilder& difficultyWindow(size_t val);
  CurrencyBuilder& difficultyLag(size_t val) { m_currency.m_difficultyLag = val; return *this; }
  CurrencyBuilder& difficultyCut(size_t val) { m_currency.m_difficultyCut = val; return *this; }

  CurrencyBuilder& depositMinAmount(uint64_t val) { m_currency.m_depositMinAmount = val; return *this; }
  CurrencyBuilder& depositMinTerm(uint32_t val) { m_currency.m_depositMinTerm = val; return *this; }
  CurrencyBuilder& depositMaxTerm(uint32_t val) { m_currency.m_depositMaxTerm = val; return *this; }
  CurrencyBuilder& depositMinTotalRateFactor(uint64_t val) { m_currency.m_depositMinTotalRateFactor = val; return *this; }
  CurrencyBuilder& depositMaxTotalRate(uint64_t val) { m_currency.m_depositMaxTotalRate = val; return *this; }

  CurrencyBuilder& knownForgery(const KnownForgery& val) { m_currency.m_knownForgery = val; return *this; }
  // After testnet(), which has a height of its own
  CurrencyBuilder& forkHeight(uint32_t val) { m_currency.m_forkHeight = val; return *this; }

  CurrencyBuilder& maxBlockSizeInitial(size_t val) { m_currency.m_maxBlockSizeInitial = val; return *this; }
  CurrencyBuilder& maxBlockSizeGrowthSpeedNumerator(uint64_t val) { m_currency.m_maxBlockSizeGrowthSpeedNumerator = val; return *this; }
  CurrencyBuilder& maxBlockSizeGrowthSpeedDenominator(uint64_t val) { m_currency.m_maxBlockSizeGrowthSpeedDenominator = val; return *this; }

  CurrencyBuilder& lockedTxAllowedDeltaSeconds(uint64_t val) { m_currency.m_lockedTxAllowedDeltaSeconds = val; return *this; }
  CurrencyBuilder& lockedTxAllowedDeltaBlocks(size_t val) { m_currency.m_lockedTxAllowedDeltaBlocks = val; return *this; }

  CurrencyBuilder& mempoolTxLiveTime(uint64_t val) { m_currency.m_mempoolTxLiveTime = val; return *this; }
  CurrencyBuilder& mempoolTxFromAltBlockLiveTime(uint64_t val) { m_currency.m_mempoolTxFromAltBlockLiveTime = val; return *this; }
  CurrencyBuilder& numberOfPeriodsToForgetTxDeletedFromPool(uint64_t val) { m_currency.m_numberOfPeriodsToForgetTxDeletedFromPool = val; return *this; }

//  CurrencyBuilder& upgradeHeightV2(uint32_t val) { m_currency.m_upgradeHeightV2 = val; return *this; }
//  CurrencyBuilder& upgradeHeightV3(uint32_t val) { m_currency.m_upgradeHeightV3 = val; return *this; }
//  CurrencyBuilder& upgradeHeightV4(uint32_t val) { m_currency.m_upgradeHeightV4 = val; return *this; }

//  CurrencyBuilder& upgradeVotingThreshold(unsigned int val);
//  CurrencyBuilder& upgradeVotingWindow(uint32_t val) { m_currency.m_upgradeVotingWindow = val; return *this; }
//  CurrencyBuilder& upgradeWindow(size_t val);

  CurrencyBuilder& fusionTxMaxSize(size_t val) { m_currency.m_fusionTxMaxSize = val; return *this; }
  CurrencyBuilder& fusionTxMinInputCount(size_t val) { m_currency.m_fusionTxMinInputCount = val; return *this; }
  CurrencyBuilder& fusionTxMinInOutCountRatio(size_t val) { m_currency.m_fusionTxMinInOutCountRatio = val; return *this; }

  CurrencyBuilder& blocksFileName(const std::string& val) { m_currency.m_blocksFileName = val; return *this; }
  CurrencyBuilder& txPoolFileName(const std::string& val) { m_currency.m_txPoolFileName = val; return *this; }
  
  CurrencyBuilder& testnet(bool val) {
    m_currency.m_testnet = val;
    m_currency.m_forkHeight = val ? parameters::FORK_HEIGHT_TESTNET : parameters::FORK_HEIGHT;
    return *this;
  }

private:
  Currency m_currency;
};
////////////////////////////////////////////////////////////////////////////
}
////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////
