#pragma once

#include "../../iop_state_io.h"
#include <cstdint>
#include <string>
#include <vector>

namespace ps2x::iop::detail
{
    struct IopCpuState;
    class IopGuestExecutor;
    class IopMemory;

    class IopIoman
    {
    public:
        explicit IopIoman(IopMemory &memory) noexcept;

        void reset();
        [[nodiscard]] bool dispatchImport(uint16_t ordinal, IopCpuState &cpu, IopGuestExecutor &executor);

        bool saveState(FILE *f) const
        {
            const uint32_t dc = static_cast<uint32_t>(m_devices.size());
            bool ok = iopWritePod(f, dc);
            for (const auto &d : m_devices)
                ok = ok && iopWritePod(f, d.address) && iopWritePod(f, d.gp) && iopWriteStr(f, d.name);
            return ok;
        }

        bool loadState(FILE *f)
        {
            uint32_t dc = 0u;
            bool ok = iopReadPod(f, dc);
            m_devices.clear();
            for (uint32_t i = 0u; ok && i < dc; ++i)
            {
                Device d{};
                ok = iopReadPod(f, d.address) && iopReadPod(f, d.gp) && iopReadStr(f, d.name);
                if (ok) m_devices.push_back(std::move(d));
            }
            return ok;
        }

    private:
        struct Device
        {
            uint32_t address = 0u;
            uint32_t gp = 0u;
            std::string name;
        };

        IopMemory &m_memory;
        std::vector<Device> m_devices;
    };
}
