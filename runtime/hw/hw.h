#pragma once
// The console's hardware, as the bus sees it.
#include <cstdint>
#include <vector>

namespace disc { class Image; }
namespace psx::state { class Stream; }

namespace psx::hw
{
    void Reset();

    // DMA (0x1F801080).
    uint32_t DmaRead(uint32_t offset);
    void DmaWrite(uint32_t offset, uint32_t value);
    // A device that was busy tells the DMA it can continue (MDEC, CD-ROM).
    void DmaKick(int channel);
    extern bool g_dmaLog;

    // Root counters (0x1F801100).
    uint32_t TimerRead(uint32_t offset);
    void TimerWrite(uint32_t offset, uint32_t value);
    void TimersOnHblank(int count);       // Timer 1 in hblank mode counts these.
    void TimersSetBlanking(bool hblank, bool vblank);

    // GPU.
    uint32_t GpuReadData();
    uint32_t GpuReadStat();
    void GpuWriteGp0(uint32_t value);
    void GpuWriteGp1(uint32_t value);
    void GpuDmaWrite(const uint32_t* words, uint32_t count);
    void GpuDmaRead(uint32_t* words, uint32_t count);
    void GpuStartTiming();

    // CD-ROM (0x1F801800).
    uint8_t CdRead(uint32_t offset);
    void CdWrite(uint32_t offset, uint8_t value);
    void CdDmaRead(uint8_t* out, uint32_t bytes);
    void CdInsert(disc::Image* image);
    // Stereo 44.1 kHz samples of CD audio (CD-DA and XA), mixed in by the SPU.
    void CdGetAudio(int16_t* out, int frames);

    // SPU (0x1F801C00).
    uint16_t SpuRead(uint32_t offset);
    void SpuWrite(uint32_t offset, uint16_t value);
    void SpuDmaWrite(const uint16_t* data, uint32_t count);
    void SpuDmaRead(uint16_t* data, uint32_t count);
    void SpuStart();

    // MDEC (0x1F801820).
    uint32_t MdecReadData();
    uint32_t MdecReadStat();
    void MdecWriteCommand(uint32_t value);
    void MdecWriteControl(uint32_t value);
    // DMA0 feeds it, DMA1 drains it. They return how many words moved.
    uint32_t MdecDmaIn(const uint32_t* words, uint32_t count);
    uint32_t MdecDmaOut(uint32_t* words, uint32_t count);
    bool MdecInReady();
    bool MdecOutReady();

    // Serial port 0: controllers and memory cards (0x1F801040).
    // Save states.
    void TimersState(state::Stream& s);
    void DmaState(state::Stream& s);
    void MdecState(state::Stream& s);
    void SioState(state::Stream& s);
    void GpuState(state::Stream& s);
    void CdState(state::Stream& s);
    void SpuState(state::Stream& s);

    uint32_t SioRead(uint32_t offset, int size);
    void SioWrite(uint32_t offset, uint32_t value, int size);
    extern bool g_sioLog;
}
