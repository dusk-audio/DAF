// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <mutex>
#include <vector>

#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <unistd.h>

namespace {

static_assert(ATOMIC_INT_LOCK_FREE == 2, "the signal relay requires lock-free integer atomics");
std::atomic<int> quitSignalPipe{-1};
std::atomic<unsigned> quitSignalWriters{0};
std::atomic<int> quitSignalProcess{-1};

void captureQuitSignal(int)
{
    const int savedErrno = errno;
    if (getpid() == quitSignalProcess.load())
    {
        ++quitSignalWriters;
        const int fd = quitSignalPipe.load();
        if (fd >= 0)
        {
            const char signal = 1;
            ssize_t result;
            do { result = write(fd, &signal, sizeof(signal)); }
            while (result == -1 && errno == EINTR);
        }
        --quitSignalWriters;
    }
    errno = savedErrno;
}

void restoreQuitSignal(const int signal, const struct sigaction& previous)
{
    struct sigaction current = {};
    if (sigaction(signal, nullptr, &current) == 0 && !(current.sa_flags & SA_SIGINFO) &&
        current.sa_handler == captureQuitSignal)
        sigaction(signal, &previous, nullptr);
}

// Serialize fork with changes to the dispositions and descriptors. A child
// can release this gate using only a lock-free operation.
class SignalForkLock {
public:
    void lock() noexcept
    {
        while (locked.test_and_set())
            sched_yield();
    }

    void unlock() noexcept { locked.clear(); }

private:
    std::atomic_flag locked = ATOMIC_FLAG_INIT;
};

SignalForkLock signalForkLock;

// Process signals belong to the first standalone application still running. The
// relay holds the observer lock while waking its world, so detach can safely
// free that world after it returns.
class ApplicationSignals {
public:
    using Notify = bool (*)(void*);

    void attach(void* const context, const Notify notify)
    {
        if (getpid() != process)
            return;

        const std::lock_guard<std::mutex> lifecycle(lifecycleMutex);
        {
            const std::lock_guard<std::mutex> lock(observersMutex);
            observers.push_back({context, notify});
        }

        if (!started)
            started = start();
    }

    void detach(void* const context)
    {
        if (getpid() != process)
            return;

        const std::lock_guard<std::mutex> lifecycle(lifecycleMutex);
        {
            const std::lock_guard<std::mutex> lock(observersMutex);
            const auto it = std::find_if(observers.begin(), observers.end(),
                [context](const Observer& observer) { return observer.context == context; });
            if (it == observers.end())
                return;
            observers.erase(it);
            if (!observers.empty() || !started)
                return;
        }

        const std::lock_guard<SignalForkLock> forkGuard(signalForkLock);
        restoreQuitSignal(SIGINT, previousInterrupt);
        restoreQuitSignal(SIGTERM, previousTermination);
        stopRelay();
        forkRelay = nullptr;
        started = false;
    }

private:
    struct Observer { void* context; Notify notify; };
    const pid_t process = getpid();
    std::mutex lifecycleMutex;
    std::mutex observersMutex;
    std::vector<Observer> observers;
    int pipeFds[2] = {-1, -1};
    pthread_t relay = {};
    bool started = false;
    bool forkHandlersInstalled = false;
    struct sigaction previousInterrupt = {};
    struct sigaction previousTermination = {};

    static ApplicationSignals* forkRelay;
    static sigset_t savedForkMask;
    static bool restoreForkMask;

    static void prepareFork()
    {
        signalForkLock.lock();
        restoreForkMask = false;
        if (forkRelay != nullptr)
        {
            sigset_t signals;
            sigemptyset(&signals);
            sigaddset(&signals, SIGINT);
            sigaddset(&signals, SIGTERM);
            restoreForkMask = pthread_sigmask(SIG_BLOCK, &signals, &savedForkMask) == 0;
        }
    }

    static void finishFork()
    {
        const bool restore = restoreForkMask;
        const sigset_t mask = savedForkMask;
        signalForkLock.unlock();
        if (restore)
            pthread_sigmask(SIG_SETMASK, &mask, nullptr);
    }

    static void finishForkInChild()
    {
        if (ApplicationSignals* const inherited = forkRelay)
        {
            quitSignalPipe = -1;
            // The other threads are absent in the child, including any writers.
            quitSignalWriters = 0;
            restoreQuitSignal(SIGINT, inherited->previousInterrupt);
            restoreQuitSignal(SIGTERM, inherited->previousTermination);
            close(inherited->pipeFds[0]);
            close(inherited->pipeFds[1]);
            forkRelay = nullptr;
        }
        finishFork();
    }

    bool start()
    {
        if (!forkHandlersInstalled)
        {
            if (pthread_atfork(prepareFork, finishFork, finishForkInChild) != 0)
                return false;
            forkHandlersInstalled = true;
        }

        const std::lock_guard<SignalForkLock> forkGuard(signalForkLock);
       #ifdef __linux__
        if (pipe2(pipeFds, O_CLOEXEC) != 0)
            return false;
       #else
        if (pipe(pipeFds) != 0)
            return false;
        if (fcntl(pipeFds[0], F_SETFD, FD_CLOEXEC) == -1 ||
            fcntl(pipeFds[1], F_SETFD, FD_CLOEXEC) == -1)
        {
            close(pipeFds[0]);
            close(pipeFds[1]);
            return false;
        }
       #endif
        if (fcntl(pipeFds[1], F_SETFL, O_NONBLOCK) == -1 ||
            pthread_create(&relay, nullptr, relaySignals, this) != 0)
        {
            close(pipeFds[0]);
            close(pipeFds[1]);
            return false;
        }

        struct sigaction action = {};
        sigemptyset(&action.sa_mask);
        sigaddset(&action.sa_mask, SIGINT);
        sigaddset(&action.sa_mask, SIGTERM);
        action.sa_handler = captureQuitSignal;
        action.sa_flags = SA_RESTART;
        quitSignalProcess = static_cast<int>(process);
        quitSignalPipe = pipeFds[1];
        if (sigaction(SIGINT, &action, &previousInterrupt) == 0)
        {
            if (sigaction(SIGTERM, &action, &previousTermination) == 0)
            {
                forkRelay = this;
                return true;
            }
            restoreQuitSignal(SIGINT, previousInterrupt);
        }

        stopRelay();
        return false;
    }

    void stopRelay()
    {
        quitSignalPipe = -1;
        // A signal may have interrupted another thread just before teardown.
        while (quitSignalWriters.load() != 0)
            sched_yield();

        // Wake the reader even if a forked process still has the write end.
        const char stop = 0;
        ssize_t result;
        do { result = write(pipeFds[1], &stop, sizeof(stop)); }
        while (result == -1 && errno == EINTR);
        close(pipeFds[1]);
        pthread_join(relay, nullptr);
        close(pipeFds[0]);
    }

    static void* relaySignals(void* const context)
    {
        auto& self = *static_cast<ApplicationSignals*>(context);
        char signals[64];
        for (;;)
        {
            const ssize_t count = read(self.pipeFds[0], signals, sizeof(signals));
            if (count == -1 && errno == EINTR)
                continue;
            if (count <= 0 || quitSignalPipe.load() < 0)
                return nullptr;

            const std::lock_guard<std::mutex> lock(self.observersMutex);
            for (const Observer& observer : self.observers)
                if (observer.notify(observer.context))
                    break;
        }
    }
};

ApplicationSignals* ApplicationSignals::forkRelay = nullptr;
sigset_t ApplicationSignals::savedForkMask = {};
bool ApplicationSignals::restoreForkMask = false;

ApplicationSignals& applicationSignals()
{
    static ApplicationSignals signals;
    return signals;
}

} // namespace
