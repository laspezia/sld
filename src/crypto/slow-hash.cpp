// Copyright (c) 2011-2016 The Cryptonote developers
// Copyright (c) 2014-2017 XDN-project developers
////////////////////////////////////////////////////////////////////////////

#include <cstring>
#include <new>
#include <stdexcept>
#include "hash.h"

// The header takes the library for a DLL
#if defined(_MSC_VER)
	#define A2_VISCTL
#endif
#include <argon2.h>

extern "C" int FLAG_clear_internal_memory;

#if defined(WIN32)
	#include <Windows.h>
	#if defined(__SANITIZE_ADDRESS__)
		#include <sanitizer/asan_interface.h>
	#endif
#else
	#include <sys/mman.h>
#endif

////////////////////////////////////////////////////////////////////////////

using std::bad_alloc;

namespace Crypto {

  enum {
    MAP_SIZE = SLOW_HASH_CONTEXT_SIZE + ((-SLOW_HASH_CONTEXT_SIZE) & 0xfff)
  };

  namespace {

    void* takePages(size_t size) {
#if defined(WIN32)
      void* const pages = VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
#if defined(__SANITIZE_ADDRESS__)
      if (pages != nullptr) {
        ASAN_UNPOISON_MEMORY_REGION(pages, size);
      }
#endif
#else
      void* const mapped = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
      void* const pages = mapped == MAP_FAILED ? nullptr : mapped;
#endif
      if (pages == nullptr) {
        throw bad_alloc();
      }
      return pages;
    }

    void releasePages(void* pages, size_t size) {
      if (pages != nullptr) {
#if defined(WIN32)
        VirtualFree(pages, 0, MEM_RELEASE);
#else
        munmap(pages, size);
#endif
      }
    }

    // The library asks for memory without telling for whom
    thread_local uint8_t* givenMemory = nullptr;
    int giveMemory(uint8_t** memory, size_t) { *memory = givenMemory; return 0; }
    void keepMemory(uint8_t*, size_t) {}

  }

#if defined(WIN32)

	  cn_context::cn_context() {
		data = VirtualAlloc(nullptr, MAP_SIZE, MEM_COMMIT, PAGE_READWRITE);
		if (data == nullptr) {
		  throw bad_alloc();
		}
#if defined(__SANITIZE_ADDRESS__)
		// The sanitizer does not see VirtualAlloc and still remembers what was here before, the stack of a fiber for one
		ASAN_UNPOISON_MEMORY_REGION(data, MAP_SIZE);
#endif
	  }

	  cn_context::~cn_context() {
		releasePages(argon2Memory, argon2Size);
		if (!VirtualFree(data, 0, MEM_RELEASE)) {
		  throw bad_alloc();
		}
	  }

#else
	cn_context::cn_context() {
		
	#if !defined(__APPLE__)
		data = mmap(nullptr, MAP_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
	#else
		data = mmap(nullptr, MAP_SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
	#endif
    if (data == MAP_FAILED) {
      throw bad_alloc();
    }
    mlock(data, MAP_SIZE);
  }
	  cn_context::~cn_context() {
		releasePages(argon2Memory, argon2Size);
		if (munmap(data, MAP_SIZE) != 0) {
			std::terminate();
		}
	  }
#endif

  void argon2d_slow_hash(cn_context& context, const void* data, size_t length, uint32_t memoryKb, Hash& hash) {
    // There is nothing secret in a block, and wiping takes time
    static const bool isWipingOff = (FLAG_clear_internal_memory = 0, true);
    (void)isWipingOff;

    const size_t size = size_t(memoryKb) * 1024;
    if (context.argon2Size < size) {
      releasePages(context.argon2Memory, context.argon2Size);
      context.argon2Memory = nullptr;
      context.argon2Size = 0;
      context.argon2Memory = takePages(size);
      context.argon2Size = size;
    }
    givenMemory = static_cast<uint8_t*>(context.argon2Memory);

    uint8_t salt[16] = {};
    std::memcpy(salt, data, length < sizeof salt ? length : sizeof salt);
    argon2_context parameters{};
    parameters.out = reinterpret_cast<uint8_t*>(&hash);
    parameters.outlen = sizeof hash;
    parameters.pwd = static_cast<uint8_t*>(const_cast<void*>(data));
    parameters.pwdlen = static_cast<uint32_t>(length);
    parameters.salt = salt;
    parameters.saltlen = sizeof salt;
    parameters.t_cost = 1;
    parameters.m_cost = memoryKb;
    parameters.lanes = 1;
    parameters.threads = 1;
    parameters.version = ARGON2_VERSION_13;
    parameters.allocate_cbk = giveMemory;
    parameters.free_cbk = keepMemory;
    if (const int error = argon2d_ctx(&parameters)) {
      throw std::runtime_error(argon2_error_message(error));
    }
  }

}
////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////
