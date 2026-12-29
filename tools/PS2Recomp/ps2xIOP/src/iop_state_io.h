#pragma once

#include <cstdio>
#include <cstdint>
#include <string>
#include <type_traits>

namespace ps2x::iop::detail
{
    template <typename T>
    inline bool iopWritePod(FILE *f, const T &v)
    {
        static_assert(std::is_trivially_copyable_v<T>);
        return std::fwrite(&v, sizeof(T), 1u, f) == 1u;
    }

    template <typename T>
    inline bool iopReadPod(FILE *f, T &v)
    {
        static_assert(std::is_trivially_copyable_v<T>);
        return std::fread(&v, sizeof(T), 1u, f) == 1u;
    }

    inline bool iopWriteStr(FILE *f, const std::string &s)
    {
        const uint32_t len = static_cast<uint32_t>(s.size());
        if (!iopWritePod(f, len))
            return false;
        return len == 0u || std::fwrite(s.data(), 1u, len, f) == len;
    }

    inline bool iopReadStr(FILE *f, std::string &s)
    {
        uint32_t len = 0u;
        if (!iopReadPod(f, len) || len > (16u * 1024u * 1024u))
            return false;
        s.resize(len);
        return len == 0u || std::fread(s.data(), 1u, len, f) == len;
    }
}
