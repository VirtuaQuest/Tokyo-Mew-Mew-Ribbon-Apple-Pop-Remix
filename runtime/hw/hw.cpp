#include "hw.h"
#include "gpu.h"
#include "spu.h"
#include "../core/gte.h"
#include "../core/sched.h"

namespace psx::hw
{
    void DmaReset();
    void TimersReset();
    void CdReset();
    void MdecReset();

    void Reset()
    {
        g_iStat = 0;
        g_iMask = 0;
        DmaReset();
        TimersReset();
        CdReset();
        MdecReset();
        gpu::Reset();
        spu::Reset();
        gte::Reset();
        GpuStartTiming();
        SpuStart();
    }
}
