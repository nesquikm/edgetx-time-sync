#pragma once
// Zeroes a buffer that held a password in a way the compiler must keep.
// A plain memset() of a local that is about to go out of scope is a dead
// store, and GCC drops it; stores through a volatile pointer are observable
// behaviour, so every byte is written.
#include <stddef.h>

namespace tsync {

inline void secureZero(void* p, size_t n) {
  volatile unsigned char* q = static_cast<volatile unsigned char*>(p);
  while (n > 0) {
    *q++ = 0;
    --n;
  }
}

}  // namespace tsync
