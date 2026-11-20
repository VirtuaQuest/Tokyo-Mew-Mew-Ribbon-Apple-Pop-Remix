// Serial port 0 with the controller protocol, for code that talks to pads directly. Memory cards go through the
// HLE BIOS's card functions, which is what this game's library uses.
#include "hw.h"
#include "input.h"
#include "../core/sched.h"
#include <cstdio>

namespace psx::input
{
    Pad g_pads[2];

    int PollReply(int port, uint8_t* out)
    {
        const Pad& p = g_pads[port];
        uint16_t b = uint16_t(~p.buttons);
        if (p.analog)
        {
            out[0] = 0x73;
            out[1] = 0x5A;
            out[2] = uint8_t(b);
            out[3] = uint8_t(b >> 8);
            out[4] = p.rx;
            out[5] = p.ry;
            out[6] = p.lx;
            out[7] = p.ly;
            return 8;
        }
        out[0] = 0x41;
        out[1] = 0x5A;
        out[2] = uint8_t(b);
        out[3] = uint8_t(b >> 8);
        return 4;
    }
}

namespace psx::hw
{
    namespace
    {
        uint16_t g_mode, g_ctrl, g_baud;
        uint32_t g_stat = 0x5;
        uint8_t g_rx;
        bool g_rxFull;
        int g_step;          // Byte of the current exchange.
        bool g_padTalking;
        uint8_t g_reply[8];
        int g_replyLen;

        void OnAck(int64_t)
        {
            g_stat |= 0x200; // Interrupt request.
            IrqRaise(IRQ_SIO0);
        }

        void Transfer(uint8_t tx)
        {
            int port = (g_ctrl >> 13) & 1;
            bool ack = false;
            uint8_t rx = 0xFF;
            if (g_step == 0)
            {
                g_padTalking = (tx == 0x01) && input::g_pads[port].connected;
                if (g_padTalking)
                {
                    ack = true;
                    g_replyLen = input::PollReply(port, g_reply);
                }
            }
            else if (g_padTalking)
            {
                int i = g_step - 1;
                if (i < g_replyLen)
                {
                    rx = g_reply[i];
                    ack = i + 1 < g_replyLen;
                }
            }
            g_step++;
            g_rx = rx;
            g_rxFull = true;
            if (ack && (g_ctrl & 0x1000))
                SchedSet(EV_SIO, 1088, OnAck);
        }
    }

    bool g_sioLog;

    uint32_t SioRead(uint32_t o, int)
    {
        switch (o)
        {
        case 0x0:
        {
            uint8_t v = g_rxFull ? g_rx : 0xFF;
            g_rxFull = false;
            if (g_sioLog && input::g_pads[0].buttons)
                fprintf(stderr, "[sio] read data %02X (step %d, buttons %04X)\n", v, g_step, input::g_pads[0].buttons);
            return v;
        }
        case 0x4:
            return (g_stat & ~0x2u) | (g_rxFull ? 0x2 : 0) | 0x5;
        case 0x8: return g_mode;
        case 0xA: return g_ctrl;
        case 0xE: return g_baud;
        }
        return 0;
    }

    void SioWrite(uint32_t o, uint32_t v, int size)
    {
        static int logged;
        if (g_sioLog && logged < 400 && input::g_pads[0].buttons)
        {
            logged++;
            fprintf(stderr, "[sio] write %02X = %04X (size %d, step %d, pc %08X)\n", o, v, size, g_step, g_cpu.pc);
        }
        switch (o)
        {
        case 0x0:
            Transfer(uint8_t(v));
            break;
        case 0x8: g_mode = uint16_t(v); break;
        case 0xA:
            g_ctrl = uint16_t(v);
            if (v & 0x40)
            {
                g_stat = 0x5;
                g_step = 0;
                g_rxFull = false;
            }
            if (v & 0x10)
                g_stat &= ~0x200u;
            if (!(v & 2))
                g_step = 0; // Deselected: the next byte starts a new exchange.
            break;
        case 0xE: g_baud = uint16_t(v); break;
        }
    }
}
