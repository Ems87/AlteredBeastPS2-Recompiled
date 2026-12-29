#pragma once

#include "ps2x/iop/iop_types.h"
#include "iop_state_io.h"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ps2x::iop::detail
{
    class IopModuleManager
    {
    public:
        IopModuleManager();

        void reset();
        void setServiceModuleKeys(std::vector<std::string> keys);

        [[nodiscard]] ModuleLoadResult loadHle(std::string_view path);
        void observePhysicalLoad(int32_t moduleId, std::string_view path);
        [[nodiscard]] bool stopHle(int32_t moduleId, int32_t *result);
        void observePhysicalStop(int32_t moduleId);

        [[nodiscard]] bool isLoaded(std::span<const std::string_view> aliases) const;
        [[nodiscard]] bool recognizes(std::string_view path) const;

        bool saveState(FILE *f) const
        {
            const uint32_t rc = static_cast<uint32_t>(m_records.size());
            const uint32_t hc = static_cast<uint32_t>(m_hleIdsByKey.size());
            const uint32_t lc = static_cast<uint32_t>(m_loadedKeyReferences.size());
            bool ok = iopWritePod(f, m_nextHleId) && iopWritePod(f, rc);
            for (const auto &[id, rec] : m_records)
                ok = ok && iopWritePod(f, id) && iopWriteStr(f, rec.key) &&
                     iopWritePod(f, rec.references) && iopWritePod(f, rec.physical);
            ok = ok && iopWritePod(f, hc);
            for (const auto &[k, v] : m_hleIdsByKey)
                ok = ok && iopWriteStr(f, k) && iopWritePod(f, v);
            ok = ok && iopWritePod(f, lc);
            for (const auto &[k, v] : m_loadedKeyReferences)
                ok = ok && iopWriteStr(f, k) && iopWritePod(f, v);
            return ok;
        }

        bool loadState(FILE *f)
        {
            uint32_t rc = 0u, hc = 0u, lc = 0u;
            bool ok = iopReadPod(f, m_nextHleId) && iopReadPod(f, rc);
            m_records.clear();
            for (uint32_t i = 0u; ok && i < rc; ++i)
            {
                int32_t id = 0; Record rec{};
                ok = iopReadPod(f, id) && iopReadStr(f, rec.key) &&
                     iopReadPod(f, rec.references) && iopReadPod(f, rec.physical);
                if (ok) m_records.emplace(id, std::move(rec));
            }
            ok = ok && iopReadPod(f, hc);
            m_hleIdsByKey.clear();
            for (uint32_t i = 0u; ok && i < hc; ++i)
            {
                std::string k; int32_t v = 0;
                ok = iopReadStr(f, k) && iopReadPod(f, v);
                if (ok) m_hleIdsByKey.emplace(std::move(k), v);
            }
            ok = ok && iopReadPod(f, lc);
            m_loadedKeyReferences.clear();
            for (uint32_t i = 0u; ok && i < lc; ++i)
            {
                std::string k; uint32_t v = 0u;
                ok = iopReadStr(f, k) && iopReadPod(f, v);
                if (ok) m_loadedKeyReferences.emplace(std::move(k), v);
            }
            return ok;
        }

    private:
        struct Record
        {
            std::string key;
            uint32_t references = 0u;
            bool physical = false;
        };

        void addLoadedKey(std::string_view key);
        void removeLoadedKey(std::string_view key);

        std::unordered_set<std::string> m_builtinKeys;
        std::unordered_set<std::string> m_serviceKeys;
        std::unordered_map<int32_t, Record> m_records;
        std::unordered_map<std::string, int32_t> m_hleIdsByKey;
        std::unordered_map<std::string, uint32_t> m_loadedKeyReferences;
        int32_t m_nextHleId = 0x40000000;
    };
}
