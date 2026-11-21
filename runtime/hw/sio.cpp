// Serial port 0 with a DualShock on each port: the poll, the configuration commands libpad probes with (enter and
// leave config mode, analog mode, status, motor mapping) and vibration. Memory cards go through the HLE BIOS's card
// functions, which is what this game's library uses.
#include "../core/state.h"
#include "hw.h"
#include "input.h"
#include "../core/sched.h"
#include <cstdio>
#include <cstring>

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
    bool g_sioLog;

    namespace
    {
        // A DualShock's own state.
        struct DualShock
        {
            bool config = false;
            uint8_t mapping[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF }; // Which command bytes drive the motors.
        };
        DualShock g_ds[2];

        uint16_t g_mode, g_ctrl, g_baud;
        uint32_t g_stat = 0x5;
        uint8_t g_rx;
        bool g_rxFull;
        int g_step;         // Byte of the current exchange.
        bool g_padTalking;
        uint8_t g_command;
        uint8_t g_tx[8];    // Bytes the console sent after the command (for parameters and motors).
        int g_dataBytes;    // Data bytes after the 0x5A of this reply.

        void OnAck(int64_t)
        {
            g_stat |= 0x200; // Interrupt request.
            IrqRaise(IRQ_SIO0);
        }

        uint8_t Id(int port)
        {
            if (g_ds[port].config)
                return 0xF3;
            return input::g_pads[port].analog ? 0x73 : 0x41;
        }

        // The reply's data byte i (after id and 0x5A), given what the console has sent so far.
        uint8_t DataByte(int port, int i)
        {
            input::Pad& pad = input::g_pads[port];
            DualShock& ds = g_ds[port];
            uint16_t b = uint16_t(~pad.buttons);
            bool poll = g_command == 0x42 || (g_command == 0x43 && !ds.config);
            if (poll)
            {
                switch (i)
                {
                case 0: return uint8_t(b);
                case 1: return uint8_t(b >> 8);
                case 2: return pad.rx;
                case 3: return pad.ry;
                case 4: return pad.lx;
                default: return pad.ly;
                }
            }
            switch (g_command)
            {
            case 0x45: // Status: a DualShock, and whether analog is on.
            {
                const uint8_t r[6] = { 0x01, 0x02, uint8_t(pad.analog ? 1 : 0), 0x02, 0x01, 0x00 };
                return r[i];
            }
            case 0x46:
            {
                static const uint8_t r0[6] = { 0x00, 0x00, 0x01, 0x02, 0x00, 0x0A };
                static const uint8_t r1[6] = { 0x00, 0x00, 0x01, 0x01, 0x01, 0x14 };
                return (g_tx[0] == 1 ? r1 : r0)[i];
            }
            case 0x47:
            {
                static const uint8_t r[6] = { 0x00, 0x00, 0x02, 0x00, 0x01, 0x00 };
                return r[i];
            }
            case 0x4C:
            {
                static const uint8_t r0[6] = { 0x00, 0x00, 0x00, 0x04, 0x00, 0x00 };
                static const uint8_t r1[6] = { 0x00, 0x00, 0x00, 0x07, 0x00, 0x00 };
                return (g_tx[0] == 1 ? r1 : r0)[i];
            }
            case 0x4D: return ds.mapping[i];
            default: return 0x00;
            }
        }

        // What a finished command does.
        void Complete(int port)
        {
            input::Pad& pad = input::g_pads[port];
            DualShock& ds = g_ds[port];
            switch (g_command)
            {
            case 0x42:
            {
                // Vibration: the mapped command bytes drive the motors (0 = small, 1 = large).
                uint8_t small = 0, large = 0;
                for (int i = 0; i < 6; i++)
                {
                    if (ds.mapping[i] == 0x00)
                        small = g_tx[i];
                    else if (ds.mapping[i] == 0x01)
                        large = g_tx[i];
                }
                pad.motorSmall = (small & 1) != 0;
                pad.motorLarge = large;
                break;
            }
            case 0x43:
                ds.config = g_tx[0] == 1;
                break;
            case 0x44:
                if (ds.config)
                    pad.analog = g_tx[0] == 1;
                break;
            case 0x4D:
                if (ds.config)
                    memcpy(ds.mapping, g_tx, 6);
                break;
            default:
                break;
            }
        }

        void Transfer(uint8_t tx)
        {
            int port = (g_ctrl >> 13) & 1;
            bool ack = false;
            uint8_t rx = 0xFF;
            bool connected = input::g_pads[port].connected;
            if (g_step == 0)
            {
                // Address: 0x01 is a controller (0x81 would be a memory card, handled by the BIOS).
                g_padTalking = tx == 0x01 && connected;
                ack = g_padTalking;
            }
            else if (g_padTalking)
            {
                DualShock& ds = g_ds[port];
                if (g_step == 1)
                {
                    g_command = tx;
                    rx = Id(port);
                    bool supported = tx == 0x42 || tx == 0x43 || (ds.config && (tx == 0x44 || tx == 0x45 || tx == 0x46 || tx == 0x47 || tx == 0x4C || tx == 0x4D));
                    if (!supported)
                        g_padTalking = false;
                    ack = supported;
                    bool poll = tx == 0x42 || (tx == 0x43 && !ds.config);
                    g_dataBytes = (poll && !input::g_pads[port].analog && !ds.config) ? 2 : 6;
                    memset(g_tx, 0, sizeof(g_tx));
                }
                else if (g_step == 2)
                {
                    rx = 0x5A;
                    ack = true;
                }
                else
                {
                    int i = g_step - 3;
                    if (i < 6)
                        g_tx[i] = tx;
                    if (i < g_dataBytes)
                    {
                        rx = DataByte(port, i);
                        ack = i + 1 < g_dataBytes;
                        if (!ack)
                        {
                            Complete(port);
                            g_padTalking = false;
                        }
                    }
                }
            }
            if (g_sioLog)
                fprintf(stderr, "[sio] port %d step %d: sent %02X, reply %02X%s\n", port, g_step, tx, rx, ack ? " ack" : "");
            g_step++;
            g_rx = rx;
            g_rxFull = true;
            if (ack && (g_ctrl & 0x1000))
                SchedSet(EV_SIO, 1088, OnAck);
        }
    }

    uint32_t SioRead(uint32_t o, int)
    {
        switch (o)
        {
        case 0x0:
        {
            uint8_t v = g_rxFull ? g_rx : 0xFF;
            g_rxFull = false;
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

    void SioWrite(uint32_t o, uint32_t v, int)
    {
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

namespace psx::hw
{
    void SioState(state::Stream& s)
    {
        s.Section(state::Tag("SIO "));
        SchedHandler(EV_SIO, OnAck);
        for (input::Pad& p : input::g_pads)
        {
            s.Do(p.analog);
            s.Do(p.motorSmall);
            s.Do(p.motorLarge);
        }
        s.Do(g_ds);
        s.Do(g_mode);
        s.Do(g_ctrl);
        s.Do(g_baud);
        s.Do(g_stat);
        s.Do(g_rx);
        s.Do(g_rxFull);
        s.Do(g_step);
        s.Do(g_padTalking);
        s.Do(g_command);
        s.Do(g_tx);
        s.Do(g_dataBytes);
    }
}
