// Copyright (c) 2011-2016 The Cryptonote developers
// Copyright (c) 2014-2017 XDN-project developers
////////////////////////////////////////////////////////////////////////////

#include <new>
#include "hash.h"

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
		if (munmap(data, MAP_SIZE) != 0) {
			std::terminate();
		}
	  }
#endif

}
////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////
////////////////////////////////////////////////////////////////////////////
