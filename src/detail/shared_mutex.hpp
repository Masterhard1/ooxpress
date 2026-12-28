#pragma once

// Portable reader-writer lock for hot internal paths (tombstone registry, table cache).
// On Windows it uses the native SRWLOCK: std::shared_mutex in MinGW/libstdc++ goes through
// winpthreads and costs ~10x more for an uncontended shared lock/unlock than the SRWLock.
// On POSIX platforms pthread_rwlock is used; std::shared_mutex is the fallback.
//
// Interface matches C++ SharedMutex requirements, so std::shared_lock/std::unique_lock work.

#if defined(_WIN32)
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#else
#  include <pthread.h>
#  include <shared_mutex>
#endif

namespace ooxpress::detail {

class SharedMutex {
public:
#if defined(_WIN32)
    SharedMutex() noexcept = default;
    SharedMutex(const SharedMutex&) = delete;
    SharedMutex& operator=(const SharedMutex&) = delete;

    void lock() noexcept { AcquireSRWLockExclusive(&m_lock); }
    [[nodiscard]] bool try_lock() noexcept { return TryAcquireSRWLockExclusive(&m_lock) != 0; }
    void unlock() noexcept { ReleaseSRWLockExclusive(&m_lock); }
    void lock_shared() noexcept { AcquireSRWLockShared(&m_lock); }
    [[nodiscard]] bool try_lock_shared() noexcept { return TryAcquireSRWLockShared(&m_lock) != 0; }
    void unlock_shared() noexcept { ReleaseSRWLockShared(&m_lock); }

private:
    SRWLOCK m_lock = SRWLOCK_INIT;
#elif defined(__unix__) || defined(__APPLE__)
    SharedMutex() noexcept { (void)pthread_rwlock_init(&m_lock, nullptr); }
    ~SharedMutex() { (void)pthread_rwlock_destroy(&m_lock); }
    SharedMutex(const SharedMutex&) = delete;
    SharedMutex& operator=(const SharedMutex&) = delete;

    void lock() noexcept { (void)pthread_rwlock_wrlock(&m_lock); }
    [[nodiscard]] bool try_lock() noexcept { return pthread_rwlock_trywrlock(&m_lock) == 0; }
    void unlock() noexcept { (void)pthread_rwlock_unlock(&m_lock); }
    void lock_shared() noexcept { (void)pthread_rwlock_rdlock(&m_lock); }
    [[nodiscard]] bool try_lock_shared() noexcept { return pthread_rwlock_tryrdlock(&m_lock) == 0; }
    void unlock_shared() noexcept { (void)pthread_rwlock_unlock(&m_lock); }

private:
    pthread_rwlock_t m_lock{};
#else
    void lock() noexcept { m_mutex.lock(); }
    [[nodiscard]] bool try_lock() noexcept { return m_mutex.try_lock(); }
    void unlock() noexcept { m_mutex.unlock(); }
    void lock_shared() noexcept { m_mutex.lock_shared(); }
    [[nodiscard]] bool try_lock_shared() noexcept { return m_mutex.try_lock_shared(); }
    void unlock_shared() noexcept { m_mutex.unlock_shared(); }

private:
    std::shared_mutex m_mutex;
#endif
};

} // namespace ooxpress::detail
