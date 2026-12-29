#pragma once

#include "../../iop_state_io.h"
#include <cstdint>
#include <map>

namespace ps2x::iop::detail
{
    struct IopCpuState;
    class IopGuestExecutor;
    class IopMemory;

    class IopIntrman
    {
    public:
        explicit IopIntrman(IopMemory &memory) noexcept;

        void reset();
        [[nodiscard]] bool dispatchImport(uint16_t ordinal, IopCpuState &cpu, IopGuestExecutor &executor);
        [[nodiscard]] bool dispatchInterrupt(int irq, IopGuestExecutor &executor) const;

        bool saveState(FILE *f) const
        {
            const uint32_t hc = static_cast<uint32_t>(m_handlers.size());
            const uint32_t ec = static_cast<uint32_t>(m_enabled.size());
            bool ok = iopWritePod(f, hc);
            for (const auto &[k, v] : m_handlers)
                ok = ok && iopWritePod(f, k) && iopWritePod(f, v);
            ok = ok && iopWritePod(f, ec);
            for (const auto &[k, v] : m_enabled)
                ok = ok && iopWritePod(f, k) && iopWritePod(f, v);
            return ok;
        }

        bool loadState(FILE *f)
        {
            uint32_t hc = 0u, ec = 0u;
            bool ok = iopReadPod(f, hc);
            m_handlers.clear();
            for (uint32_t i = 0u; ok && i < hc; ++i)
            {
                int k = 0; Handler v{};
                ok = iopReadPod(f, k) && iopReadPod(f, v);
                if (ok) m_handlers.emplace(k, v);
            }
            ok = ok && iopReadPod(f, ec);
            m_enabled.clear();
            for (uint32_t i = 0u; ok && i < ec; ++i)
            {
                int k = 0; bool v = false;
                ok = iopReadPod(f, k) && iopReadPod(f, v);
                if (ok) m_enabled.emplace(k, v);
            }
            return ok;
        }

    private:
        struct Handler
        {
            uint32_t function = 0u;
            uint32_t argument = 0u;
            uint32_t gp = 0u;
        };

        IopMemory &m_memory;
        std::map<int, Handler> m_handlers;
        std::map<int, bool> m_enabled;
    };
}
