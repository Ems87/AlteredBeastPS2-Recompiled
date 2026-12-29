#pragma once

#include "iop_cpu.h"
#include "../../iop_state_io.h"

#include <cstddef>
#include <cstdint>
#include <map>

namespace ps2x::iop::detail
{
    class IopMemory;

    enum class IopThreadState : uint8_t
    {
        Dormant,
        Ready,
        Running,
        Sleep,
        Delay,
        Semaphore,
        EventFlag,
        Suspended,
        Dead,
    };

    struct IopThread
    {
        int id = 0;
        IopThreadState state = IopThreadState::Dormant;
        IopCpuState cpu;
        uint32_t entry = 0;
        uint32_t stackBase = 0;
        uint32_t stackSize = 0;
        uint32_t priority = 0x40;
        uint32_t initialPriority = 0x40;
        uint32_t option = 0;
        uint32_t attr = 0;
        uint64_t wakeCycle = 0;
        int waitId = 0;
        uint32_t waitBits = 0;
        uint32_t waitMode = 0;
        uint32_t waitResultAddress = 0;
        int wakeupCount = 0;
        // The emulator ended this thread's slice although the thread could still run. The IOP kernel does
        // not time-slice: such a thread keeps the CPU until it blocks or a higher-priority thread becomes
        // ready, and with interrupts suspended (CpuSuspendIntr) not even that can preempt it.
        bool sliceEnded = false;
        bool sliceEndedWithInterruptsOff = false;
    };

    class IopKernel
    {
    public:
        explicit IopKernel(IopMemory &memory) noexcept;

        void reset();

        [[nodiscard]] bool dispatchThreadImport(uint16_t ordinal, IopCpuState &cpu, uint64_t currentCycle);
        [[nodiscard]] bool dispatchSemaphoreImport(uint16_t ordinal, IopCpuState &cpu);
        [[nodiscard]] bool dispatchEventImport(uint16_t ordinal, IopCpuState &cpu);

        [[nodiscard]] int createInternalEventFlag(uint32_t attr, uint32_t option, uint32_t bits);
        [[nodiscard]] bool setInternalEventFlag(int id, uint32_t bits);

        void sleepCurrent(IopCpuState &cpu);
        void delayCurrentUntil(uint64_t wakeCycle, IopCpuState &cpu);

        [[nodiscard]] IopThread *beginNextReady(uint64_t currentCycle);
        [[nodiscard]] uint64_t nextWakeCycle(uint64_t fallback) const;
        void endTimeslice(IopThread &thread, uint32_t returnSentinel);
        void cleanupDeadThreads();
        void terminateThreadsInRange(uint32_t base, uint32_t size);

        [[nodiscard]] size_t threadCount() const noexcept { return m_threads.size(); }
        [[nodiscard]] bool inThread() const noexcept { return m_currentThread != nullptr; }
        // Priority of the thread now running, or -1 outside any thread.
        [[nodiscard]] int currentPriority() const noexcept
        {
            return m_currentThread != nullptr ? static_cast<int>(m_currentThread->priority) : -1;
        }
        // Whether a thread that would run before one of `priority` is ready (lower value = more urgent;
        // without time-slicing an equal-priority thread that already runs keeps the CPU).
        [[nodiscard]] bool hasReadyAtOrAbove(int priority) const noexcept;
        // Whether the emulator stopped a thread mid-run while it held interrupts off (CpuSuspendIntr).
        [[nodiscard]] bool hasCriticalSectionInProgress() const noexcept;
        // Whether a WaitEventFlag / WaitSema issued now could return without blocking (unknown IDs count as
        // ready so the regular import reports the error).
        [[nodiscard]] bool eventFlagReady(int id, uint32_t bits, uint32_t mode) const;
        [[nodiscard]] bool semaphoreReady(int id) const;

        bool saveState(FILE *f) const
        {
            const uint32_t thCount = static_cast<uint32_t>(m_threads.size());
            const uint32_t semCount = static_cast<uint32_t>(m_semaphores.size());
            const uint32_t efCount = static_cast<uint32_t>(m_eventFlags.size());
            const int curId = m_currentThread ? m_currentThread->id : 0;
            bool ok = iopWritePod(f, m_maybeDeadThreads) &&
                      iopWritePod(f, m_nextThreadId) &&
                      iopWritePod(f, m_nextSemaphoreId) &&
                      iopWritePod(f, m_nextEventFlagId) &&
                      iopWritePod(f, curId) &&
                      iopWritePod(f, thCount);
            for (const auto &[id, th] : m_threads)
                ok = ok && iopWritePod(f, th);
            ok = ok && iopWritePod(f, semCount);
            for (const auto &[id, sem] : m_semaphores)
                ok = ok && iopWritePod(f, sem);
            ok = ok && iopWritePod(f, efCount);
            for (const auto &[id, ef] : m_eventFlags)
                ok = ok && iopWritePod(f, ef);
            return ok;
        }

        bool loadState(FILE *f)
        {
            uint32_t thCount = 0u, semCount = 0u, efCount = 0u;
            int curId = 0;
            bool ok = iopReadPod(f, m_maybeDeadThreads) &&
                      iopReadPod(f, m_nextThreadId) &&
                      iopReadPod(f, m_nextSemaphoreId) &&
                      iopReadPod(f, m_nextEventFlagId) &&
                      iopReadPod(f, curId) &&
                      iopReadPod(f, thCount);
            m_threads.clear();
            for (uint32_t i = 0u; ok && i < thCount; ++i)
            {
                IopThread th{};
                ok = iopReadPod(f, th);
                if (ok) m_threads.emplace(th.id, th);
            }
            ok = ok && iopReadPod(f, semCount);
            m_semaphores.clear();
            for (uint32_t i = 0u; ok && i < semCount; ++i)
            {
                Semaphore sem{};
                ok = iopReadPod(f, sem);
                if (ok) m_semaphores.emplace(sem.id, sem);
            }
            ok = ok && iopReadPod(f, efCount);
            m_eventFlags.clear();
            for (uint32_t i = 0u; ok && i < efCount; ++i)
            {
                EventFlag ef{};
                ok = iopReadPod(f, ef);
                if (ok) m_eventFlags.emplace(ef.id, ef);
            }
            m_currentThread = nullptr;
            if (ok && curId != 0)
            {
                auto it = m_threads.find(curId);
                if (it != m_threads.end())
                    m_currentThread = &it->second;
            }
            return ok;
        }

    private:
        struct Semaphore
        {
            int id = 0;
            uint32_t attr = 0;
            uint32_t option = 0;
            int current = 0;
            int maximum = 1;
        };

        struct EventFlag
        {
            int id = 0;
            uint32_t bits = 0;
            uint32_t attr = 0;
            uint32_t option = 0;
        };

        [[nodiscard]] bool referThreadStatus(int id, uint32_t outputAddress);
        void wakeOneSemaphore(int id);
        [[nodiscard]] static bool eventSatisfied(const EventFlag &event, uint32_t bits, uint32_t mode);
        void wakeEventWaiters(EventFlag &event);

        IopMemory &m_memory;
        std::map<int, IopThread> m_threads;
        // Set whenever a thread may have become Dead; endTimeslice runs every slice and must not walk all threads.
        bool m_maybeDeadThreads = false;
        std::map<int, Semaphore> m_semaphores;
        std::map<int, EventFlag> m_eventFlags;
        uint32_t m_nextThreadId = 1;
        uint32_t m_nextSemaphoreId = 1;
        uint32_t m_nextEventFlagId = 1;
        IopThread *m_currentThread = nullptr;
    };
}
