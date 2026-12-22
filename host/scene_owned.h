#pragma once
// The callback always executes in the process that owns it. A join may claim
// unstarted work on the calling thread. Once claimed, it must be drained even
// on cancel, fault or unload. One reusable work item per owner.
#include <windows.h>
#include <atomic>
#include <cstdint>
#include <xmmintrin.h>

template<class Runner> struct OwnedSceneJob : Runner {
    PTP_WORK work = nullptr;
    std::atomic<bool> claimed{true};
    uint64_t ticket = 0;
    void (*fn)(void *) = nullptr;
    void *user = nullptr;
    DWORD exception = 0;

    static void CALLBACK Run(PTP_CALLBACK_INSTANCE, void *context, PTP_WORK) {
        static_cast<OwnedSceneJob *>(context)->runIfWaiting();
    }
    bool runIfWaiting() {
        if (claimed.exchange(true, std::memory_order_acq_rel)) return false;
        const unsigned sse = _mm_getcsr();
        exception = this->execute(fn, user);
        _mm_setcsr(sse);
        return true;
    }
    uint64_t submit(void (*task)(void *), void *data, uint64_t &sequence) {
        if (ticket || !task) return 0;
        if (!work) work = CreateThreadpoolWork(Run, this, nullptr);
        if (!work) return 0;
        if (++sequence == 0) ++sequence;
        ticket = sequence;
        fn = task;
        user = data;
        exception = 0;
        claimed.store(false, std::memory_order_release);
        SubmitThreadpoolWork(work);
        return ticket;
    }
    bool finish(uint64_t expected, bool cancel) {
        if (!expected || expected != ticket) return false;
        bool ours = cancel ? !claimed.exchange(true, std::memory_order_acq_rel) : runIfWaiting();
        WaitForThreadpoolWorkCallbacks(work, ours ? TRUE : FALSE);
        ticket = 0;
        fn = nullptr;
        user = nullptr;
        return !cancel && !exception;
    }
    ~OwnedSceneJob() {
        if (ticket) finish(ticket, true);
        if (work) CloseThreadpoolWork(work);
    }
};
