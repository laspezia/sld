#include "OpenWallet.h"

#include <chrono>
#include <fstream>
#include <stdexcept>

#include "System/EventLock.h"
#include "System/InterruptedException.h"
#include "System/Timer.h"
#include "WalletFiles.h"

namespace CryptoNote {

namespace {

constexpr std::chrono::minutes SAVE_EVERY(10);

}

OpenWallet::OpenWallet(System::Dispatcher& dispatcher, const Currency& currency, INode& node) : m_dispatcher(dispatcher), m_currency(currency), m_node(node), m_free(dispatcher) {
  m_free.set();
}

OpenWallet::~OpenWallet() {
  if (m_workers) {
    stopWorkers();
    m_wallet->shutdown();
  }
}

void OpenWallet::open(const std::string& path, const std::string& password) {
  Common::OnlyOne guard(path);
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    throw std::runtime_error("cannot read " + path);
  }
  auto wallet = std::make_unique<WalletGreen>(m_dispatcher, m_currency, m_node);
  wallet->askDeviceBy(askDevice);
  wallet->load(file, password);
  file.close();
  try {
    m_keptCopy = keepOldFile(*wallet, path);
  } catch (...) {
    wallet->shutdown();
    throw;
  }

  m_wallet = std::move(wallet);
  m_guard = std::move(guard);
  m_path = path;
  m_password = password;
  m_workers = std::make_unique<System::ContextGroup>(m_dispatcher);
  m_workers->spawn([this] { listen(); });
  m_workers->spawn([this] { saveFromTimeToTime(); });
}

void OpenWallet::stopWorkers() {
  m_workers->interrupt();
  m_wallet->stop();
  m_workers->wait();
  m_workers.reset();
  m_wallet->start();
}

void OpenWallet::close() {
  stopWorkers();
  try {
    save();
  } catch (...) {
    m_wallet->shutdown();
    m_guard.release();
    throw;
  }
  m_wallet->shutdown();
  m_guard.release();
}

void OpenWallet::save() {
  saveWalletFile(*m_wallet, m_path);
  m_isChanged = false;
}

void OpenWallet::changePassword(const std::string& fresh) {
  m_wallet->changePassword(m_password, fresh);
  try {
    save();
  } catch (...) {
    // The file on the disk is still under the old one
    m_wallet->changePassword(fresh, m_password);
    throw;
  }
  m_password = fresh;
}

void OpenWallet::setDevice(const std::string& record, const Crypto::Hash& secret) {
  m_wallet->setDevice(record, secret);
  save();
}

void OpenWallet::listen() {
  try {
    for (;;) {
      const WalletEvent event = m_wallet->getEvent();
      if (event.type != WalletEventType::TRANSACTION_CREATED && event.type != WalletEventType::TRANSACTION_UPDATED) {
        continue;
      }
      m_isChanged = true;
      if (onTransaction) {
        onTransaction(m_wallet->getTransaction(event.type == WalletEventType::TRANSACTION_CREATED ? event.transactionCreated.transactionIndex : event.transactionUpdated.transactionIndex));
      }
    }
  } catch (const std::exception&) {
    // The wallet is closing
  }
}

void OpenWallet::saveFromTimeToTime() {
  try {
    for (;;) {
      System::Timer(m_dispatcher).sleep(SAVE_EVERY);
      System::EventLock lock(m_free);
      if (!m_isChanged) {
        continue;
      }
      try {
        save();
      } catch (const std::exception& e) {
        if (onSavingFailed) {
          onSavingFailed(e.what());
        }
      }
    }
  } catch (const System::InterruptedException&) {
  }
}

}
