#pragma once

#include <pthread.h>
#include <stdexcept>

// A readers-writer lock in which a waiting writer goes ahead of new readers.
// std::shared_mutex on glibc lets readers in for as long as any reader is inside,
// so steady reads would keep a writer out for ever.
class RwLock {
public:
    RwLock() {
        pthread_rwlockattr_t attributes;
        pthread_rwlockattr_init(&attributes);
        pthread_rwlockattr_setkind_np(&attributes, PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP);
        const int failed = pthread_rwlock_init(&lock_, &attributes);
        pthread_rwlockattr_destroy(&attributes);
        if (failed) throw std::runtime_error("pthread_rwlock_init failed");
    }
    RwLock(const RwLock&) = delete;
    RwLock& operator=(const RwLock&) = delete;
    ~RwLock() { pthread_rwlock_destroy(&lock_); }

    void lock() { check(pthread_rwlock_wrlock(&lock_)); }
    void unlock() { pthread_rwlock_unlock(&lock_); }
    void lock_shared() { check(pthread_rwlock_rdlock(&lock_)); }
    void unlock_shared() { pthread_rwlock_unlock(&lock_); }

private:
    static void check(int failed) {
        if (failed) throw std::runtime_error("pthread_rwlock failed");
    }

    pthread_rwlock_t lock_;
};

// A mutex for very short sections: a thread that finds it taken spins for a moment
// before it sleeps, as waking a sleeping thread costs far more than the section.
class SpinMutex {
public:
    SpinMutex() {
        pthread_mutexattr_t attributes;
        pthread_mutexattr_init(&attributes);
        pthread_mutexattr_settype(&attributes, PTHREAD_MUTEX_ADAPTIVE_NP);
        const int failed = pthread_mutex_init(&mutex_, &attributes);
        pthread_mutexattr_destroy(&attributes);
        if (failed) throw std::runtime_error("pthread_mutex_init failed");
    }
    SpinMutex(const SpinMutex&) = delete;
    SpinMutex& operator=(const SpinMutex&) = delete;
    ~SpinMutex() { pthread_mutex_destroy(&mutex_); }

    void lock() {
        if (pthread_mutex_lock(&mutex_)) throw std::runtime_error("pthread_mutex_lock failed");
    }
    void unlock() { pthread_mutex_unlock(&mutex_); }

private:
    pthread_mutex_t mutex_;
};
