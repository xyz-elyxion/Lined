#pragma once

// Threading shim for the shell. mingw can be built with the win32 threads model,
// where libstdc++ has no std::thread at all, so the shell uses the OS primitives
// directly: _beginthreadex on Windows, pthreads elsewhere. MSVC is happy either
// way.

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <process.h>
#else
#include <pthread.h>
#include <unistd.h>
#endif

class Thread {
 public:
  using Function = void (*)(void*);

  Thread() = default;
  ~Thread() { join(); }
  Thread(const Thread&) = delete;
  Thread& operator=(const Thread&) = delete;

  bool start(Function function, void* argument) {
    if (started()) return false;
    auto* entry = new Entry{function, argument};
#ifdef _WIN32
    handle_ = reinterpret_cast<HANDLE>(_beginthreadex(nullptr, 0, &Thread::run, entry, 0, nullptr));
    if (!handle_) {
      delete entry;
      return false;
    }
#else
    if (pthread_create(&handle_, nullptr, &Thread::run, entry) != 0) {
      delete entry;
      return false;
    }
    running_ = true;
#endif
    return true;
  }

  void join() {
#ifdef _WIN32
    if (!handle_) return;
    WaitForSingleObject(handle_, INFINITE);
    CloseHandle(handle_);
    handle_ = nullptr;
#else
    if (!running_) return;
    pthread_join(handle_, nullptr);
    running_ = false;
#endif
  }

  // Fire and forget: the worker owns its argument and frees it when done.
  void detach() {
#ifdef _WIN32
    if (!handle_) return;
    CloseHandle(handle_);
    handle_ = nullptr;
#else
    if (!running_) return;
    pthread_detach(handle_);
    running_ = false;
#endif
  }

 private:
  struct Entry {
    Function function;
    void* argument;
  };

  bool started() const {
#ifdef _WIN32
    return handle_ != nullptr;
#else
    return running_;
#endif
  }

#ifdef _WIN32
  static unsigned __stdcall run(void* raw) {
#else
  static void* run(void* raw) {
#endif
    auto* entry = static_cast<Entry*>(raw);
    entry->function(entry->argument);
    delete entry;
#ifdef _WIN32
    return 0;
#else
    return nullptr;
#endif
  }

#ifdef _WIN32
  HANDLE handle_ = nullptr;
#else
  pthread_t handle_{};
  bool running_ = false;
#endif
};

inline void sleep_ms(int milliseconds) {
#ifdef _WIN32
  Sleep(static_cast<DWORD>(milliseconds));
#else
  usleep(static_cast<useconds_t>(milliseconds) * 1000);
#endif
}
