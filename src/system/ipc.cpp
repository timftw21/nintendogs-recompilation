// IPCSYNC and the IPC FIFOs (DESIGN.txt section 3, GBATEK "DS Inter Process Communication"): the hardware the SDK's PXI protocol runs over.
//
// A write that the other CPU may be waiting for (a sync value, a word into the FIFO) is a scheduling point: the writer gives way, so the other
// CPU runs next (the fixed order of system/machine.cpp makes the interleaving a function of the program alone).

#include "system/machine.h"

namespace ndogs {

namespace {

void ipc_yield(Machine& m, int cpu) {
    // Only a running CPU can give way; the registers are also reached from the BIOS routines and the tools, off the CPU fibers.
    if (m.current_cpu == cpu && m.cpu[cpu].started) m.cpu_ready_to_yield(cpu);
}

u32 sync_read(Machine& m, int cpu, u32) {
    const Ipc& p = m.ipc;
    return (p.sync_out[1 - cpu] & 0xF) | (static_cast<u32>(p.sync_out[cpu]) << 8) | (p.sync_irq_enable[cpu] ? 1u << 14 : 0);
}

void sync_write(Machine& m, int cpu, u32, u32 v) {
    Ipc& p = m.ipc;
    p.sync_out[cpu] = (v >> 8) & 0xF;
    p.sync_irq_enable[cpu] = (v >> 14) & 1;
    // Bit 13 sends the sync interrupt to the other CPU, if that one enabled it (bit 14 of its own register).
    if ((v >> 13) & 1 && p.sync_irq_enable[1 - cpu]) m.raise(1 - cpu, irq::IpcSync);
    m.note_change();
    ipc_yield(m, cpu);
}

u32 cnt_read(Machine& m, int cpu, u32) {
    const Ipc& p = m.ipc;
    const IpcFifo& send = p.fifo[cpu];
    const IpcFifo& recv = p.fifo[1 - cpu];
    u32 v = 0;
    v |= send.count == 0 ? 1u : 0;
    v |= send.count == 16 ? 2u : 0;
    v |= p.send_empty_irq[cpu] ? 4u : 0;
    v |= recv.count == 0 ? 0x100u : 0;
    v |= recv.count == 16 ? 0x200u : 0;
    v |= p.recv_not_empty_irq[cpu] ? 0x400u : 0;
    v |= p.error[cpu] ? 0x4000u : 0;
    v |= p.fifo_enable[cpu] ? 0x8000u : 0;
    return v;
}

void cnt_write(Machine& m, int cpu, u32, u32 v) {
    Ipc& p = m.ipc;
    IpcFifo& send = p.fifo[cpu];
    const IpcFifo& recv = p.fifo[1 - cpu];
    const bool send_irq = (v >> 2) & 1, recv_irq = (v >> 10) & 1;
    // The send-empty interrupt fires when the FIFO is empty and the enable bit gets set, and when it becomes empty with the bit set.
    if (send_irq && !p.send_empty_irq[cpu] && send.count == 0) m.raise(cpu, irq::IpcSendEmpty);
    if (recv_irq && !p.recv_not_empty_irq[cpu] && recv.count > 0) m.raise(cpu, irq::IpcRecvNotEmpty);
    p.send_empty_irq[cpu] = send_irq;
    p.recv_not_empty_irq[cpu] = recv_irq;
    if ((v >> 3) & 1) {  // clear the send FIFO (the other CPU's receive queue)
        const bool was_nonempty = send.count != 0;
        send.count = 0;
        send.head = 0;
        send.last = 0;
        if (was_nonempty && p.send_empty_irq[cpu]) m.raise(cpu, irq::IpcSendEmpty);
    }
    if ((v >> 14) & 1) p.error[cpu] = false;  // acknowledged by writing 1
    p.fifo_enable[cpu] = (v >> 15) & 1;
    m.note_change();
}

void send_write(Machine& m, int cpu, u32, u32 v) {
    Ipc& p = m.ipc;
    IpcFifo& send = p.fifo[cpu];
    if (!p.fifo_enable[cpu]) return;  // a disabled FIFO takes no data
    if (send.count == 16) {
        p.error[cpu] = true;
        return;
    }
    send.data[(send.head + send.count) & 15] = v;
    const bool was_empty = send.count == 0;
    ++send.count;
    ++p.sends[cpu];
    if (was_empty && p.recv_not_empty_irq[1 - cpu]) m.raise(1 - cpu, irq::IpcRecvNotEmpty);
    m.note_change();
    ipc_yield(m, cpu);
}

u32 recv_read(Machine& m, int cpu, u32) {
    Ipc& p = m.ipc;
    IpcFifo& recv = p.fifo[1 - cpu];
    if (recv.count == 0) {
        p.error[cpu] = true;
        return recv.last;
    }
    const u32 v = recv.data[recv.head];
    if (!p.fifo_enable[cpu]) return v;  // A disabled receiver can peek without consuming the word.
    recv.head = (recv.head + 1) & 15;
    --recv.count;
    recv.last = v;
    ++p.receives[cpu];
    if (recv.count == 0 && p.send_empty_irq[1 - cpu]) m.raise(1 - cpu, irq::IpcSendEmpty);
    m.note_change();
    return v;
}

}  // namespace

void register_ipc(std::vector<IoReg>& regs) {
    auto reg = [](u32 a, u8 width, const char* name, IoReadFn r, IoWriteFn w) {
        IoReg x;
        x.address = a;
        x.width = width;
        x.cpus = 3;
        x.name = name;
        x.device = "ipc";
        x.read = r;
        x.write = w;
        return x;
    };
    regs.push_back(reg(0x04000180, 2, "IPCSYNC", sync_read, sync_write));
    regs.push_back(reg(0x04000184, 2, "IPCFIFOCNT", cnt_read, cnt_write));
    regs.push_back(reg(0x04000188, 4, "IPCFIFOSEND", nullptr, send_write));
    regs.push_back(reg(0x04100000, 4, "IPCFIFORECV", recv_read, nullptr));
}

}  // namespace ndogs
