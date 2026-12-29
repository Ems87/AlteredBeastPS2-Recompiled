#pragma once

#include "../../iop_state_io.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <fstream>
#include <string>
#include <vector>

namespace ps2x::iop::detail
{
    // PS2 memory card as seen over SIO2: 528-byte pages (512 data + 16 ECC), 16-page erase blocks.
    // The image layout matches PCSX2's .ps2 files, so cards can move between the two.
    class IopMemoryCard
    {
    public:
        static constexpr uint32_t kPageSize = 512u;
        static constexpr uint32_t kSpareSize = 16u;
        static constexpr uint32_t kRawPageSize = kPageSize + kSpareSize;
        static constexpr uint32_t kPagesPerBlock = 16u;
        static constexpr uint32_t kPageCount = 0x4000u; // 8 MB

        // The image is opened on first use, so hosts that never touch SIO2 never create a file.
        void attach(const std::string &path);
        bool ensureOpen();
        bool open(const std::string &path);
        void close();
        [[nodiscard]] bool present() const noexcept { return !m_image.empty(); }
        [[nodiscard]] const std::string &path() const noexcept { return m_path; }

        void setSector(uint32_t page) noexcept;
        void read(uint8_t *destination, size_t size);
        // Flash programming can only clear bits; erase is what sets them again.
        void write(const uint8_t *source, size_t size);
        void eraseBlock();

        uint8_t terminator = 0x55;

        bool saveState(FILE *f) const
        {
            const uint64_t addr = static_cast<uint64_t>(m_transferAddress);
            return iopWritePod(f, terminator) && iopWritePod(f, addr);
        }

        bool loadState(FILE *f)
        {
            uint64_t addr = 0u;
            if (!iopReadPod(f, terminator) || !iopReadPod(f, addr)) return false;
            m_transferAddress = static_cast<size_t>(addr);
            return true;
        }

    private:
        void flush(size_t offset, size_t size);

        std::string m_path;
        std::string m_attachedPath;
        bool m_openFailed = false;
        std::vector<uint8_t> m_image;
        std::fstream m_file;
        size_t m_transferAddress = 0;
    };

    // A DualShock 2 at rest. Real input reaches the game through the EE-side pad library, but IOP drivers
    // such as sio2d judge the bus by the controller in port 1, as on a console where one is always plugged in.
    class IopDualShock2
    {
    public:
        void reset() noexcept;
        // Answers one packet (command byte first, after the 0x01 address byte) with a reply of equal length.
        void transfer(const std::deque<uint8_t> &command, std::deque<uint8_t> &reply);

        bool saveState(FILE *f) const
        {
            return iopWritePod(f, m_analog) && iopWritePod(f, m_config) &&
                   iopWritePod(f, m_pressure) && iopWritePod(f, m_vibrationMap);
        }

        bool loadState(FILE *f)
        {
            return iopReadPod(f, m_analog) && iopReadPod(f, m_config) &&
                   iopReadPod(f, m_pressure) && iopReadPod(f, m_vibrationMap);
        }

    private:
        [[nodiscard]] uint8_t modeId() const noexcept;

        bool m_analog = false;
        bool m_config = false;
        bool m_pressure = false;
        std::array<uint8_t, 6> m_vibrationMap{0x00, 0x01, 0xFF, 0xFF, 0xFF, 0xFF};
    };

    // SIO2 serial controller (0x1F808200-0x1F808280) with DMA channels 11 (in) and 12 (out).
    // Port 0 holds a DualShock 2 and slot 1 a memory card; the second pad port stays empty.
    class IopSio2
    {
    public:
        static constexpr uint32_t kBase = 0x1F808200u;
        static constexpr uint32_t kEnd = 0x1F808284u;
        static constexpr uint32_t kDataIn = 0x1F808260u;
        static constexpr uint32_t kDataOut = 0x1F808264u;
        static constexpr int kIrq = 17;

        void reset();
        IopMemoryCard &card(size_t port) noexcept { return m_cards[port & 1u]; }

        [[nodiscard]] static bool contains(uint32_t address) noexcept { return address >= kBase && address < kEnd; }
        uint32_t read32(uint32_t address);
        void write32(uint32_t address, uint32_t value);
        uint8_t readData();
        void writeData(uint8_t value);

        // DMA11 delivers command bytes in blocks; replies are padded to the same block size for DMA12.
        void dmaIn(const uint8_t *data, size_t size, size_t blockSize);
        void dmaOut(uint8_t *data, size_t size);

        [[nodiscard]] bool takeInterrupt() noexcept;

        bool saveState(FILE *f) const
        {
            const uint32_t inSz = static_cast<uint32_t>(m_fifoIn.size());
            const uint32_t outSz = static_cast<uint32_t>(m_fifoOut.size());
            const uint64_t qPos = static_cast<uint64_t>(m_queuePosition);
            const uint64_t cLen = static_cast<uint64_t>(m_commandLength);
            const uint64_t dBlk = static_cast<uint64_t>(m_dmaBlockSize);
            bool ok = iopWritePod(f, m_send3) && iopWritePod(f, m_send1) && iopWritePod(f, m_send2) &&
                      iopWritePod(f, m_ctrl) && iopWritePod(f, m_recv1) && iopWritePod(f, m_recv2) &&
                      iopWritePod(f, m_recv3) && iopWritePod(f, m_unknown278) && iopWritePod(f, m_unknown27c) &&
                      iopWritePod(f, m_istat) && iopWritePod(f, m_interruptPending) &&
                      iopWritePod(f, qPos) && iopWritePod(f, cLen) && iopWritePod(f, dBlk) &&
                      iopWritePod(f, m_port) && iopWritePod(f, m_queueRead) && iopWritePod(f, m_queueComplete) &&
                      iopWritePod(f, inSz);
            for (uint8_t b : m_fifoIn) ok = ok && iopWritePod(f, b);
            ok = ok && iopWritePod(f, outSz);
            for (uint8_t b : m_fifoOut) ok = ok && iopWritePod(f, b);
            ok = ok && m_cards[0].saveState(f) && m_cards[1].saveState(f) && m_pad.saveState(f);
            return ok;
        }

        bool loadState(FILE *f)
        {
            uint32_t inSz = 0u, outSz = 0u;
            uint64_t qPos = 0u, cLen = 0u, dBlk = 0u;
            bool ok = iopReadPod(f, m_send3) && iopReadPod(f, m_send1) && iopReadPod(f, m_send2) &&
                      iopReadPod(f, m_ctrl) && iopReadPod(f, m_recv1) && iopReadPod(f, m_recv2) &&
                      iopReadPod(f, m_recv3) && iopReadPod(f, m_unknown278) && iopReadPod(f, m_unknown27c) &&
                      iopReadPod(f, m_istat) && iopReadPod(f, m_interruptPending) &&
                      iopReadPod(f, qPos) && iopReadPod(f, cLen) && iopReadPod(f, dBlk) &&
                      iopReadPod(f, m_port) && iopReadPod(f, m_queueRead) && iopReadPod(f, m_queueComplete) &&
                      iopReadPod(f, inSz);
            m_queuePosition = static_cast<size_t>(qPos);
            m_commandLength = static_cast<size_t>(cLen);
            m_dmaBlockSize = static_cast<size_t>(dBlk);
            m_fifoIn.clear();
            for (uint32_t i = 0u; ok && i < inSz; ++i) { uint8_t b = 0u; ok = iopReadPod(f, b); if (ok) m_fifoIn.push_back(b); }
            ok = ok && iopReadPod(f, outSz);
            m_fifoOut.clear();
            for (uint32_t i = 0u; ok && i < outSz; ++i) { uint8_t b = 0u; ok = iopReadPod(f, b); if (ok) m_fifoOut.push_back(b); }
            ok = ok && m_cards[0].loadState(f) && m_cards[1].loadState(f) && m_pad.loadState(f);
            return ok;
        }

    private:
        void softReset();
        void process();
        void memoryCard();
        void pad();

        std::array<uint32_t, 16> m_send3{};
        std::array<uint32_t, 4> m_send1{};
        std::array<uint32_t, 4> m_send2{};
        uint32_t m_ctrl = 0x3BCu;
        uint32_t m_recv1 = 0x1D100u;
        uint32_t m_recv2 = 0xFu;
        uint32_t m_recv3 = 0u;
        uint32_t m_unknown278 = 0u;
        uint32_t m_unknown27c = 0u;
        uint32_t m_istat = 0u;
        bool m_interruptPending = false;

        std::deque<uint8_t> m_fifoIn;
        std::deque<uint8_t> m_fifoOut;
        size_t m_queuePosition = 0;
        size_t m_commandLength = 0;
        size_t m_dmaBlockSize = 0;
        uint32_t m_port = 0;
        bool m_queueRead = false;
        bool m_queueComplete = false;

        std::array<IopMemoryCard, 2> m_cards;
        IopDualShock2 m_pad;
    };
}
