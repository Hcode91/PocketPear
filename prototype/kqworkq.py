"""iOS 10's kevent work queues: how libdispatch learns about events.

On iOS 6 libdispatch keeps a kqueue of its own and a manager thread that waits in kevent(). From
iOS 8 on (with the KEVENT work queue feature, which iOS 10's libdispatch requires) it hands its
events to the kernel instead: kevent_qos(-1, ..., KEVENT_FLAG_WORKQ) registers them on the
process's work queue kqueue, and when one fires the kernel starts a work queue thread with the
events already on its stack (WQ_FLAG_THREAD_KEVENT, the list in r3 and the count in r5). The
thread runs libdispatch's handlers and comes back with workq_kernreturn(WQOPS_THREAD_KEVENT_RETURN),
carrying any changes to apply, and parks until the next events.

Here one guest thread plays that worker: it waits (in the scheduler) until the work queue kqueue
has something ready, then starts at libpthread's _start_wqthread with the events, and parks again
when it returns. The kqueue itself is kqueue.KQueue, shared with kevent/kevent64.
"""
import os
import struct

from unicorn.arm_const import *

from kqueue import KQueue

KEVENT_QOS = '<QhHiQIIqQQQQ'          # struct kevent_qos_s, 72 bytes
KEVENT_QOS_SIZE = struct.calcsize(KEVENT_QOS)
KEVENT_FLAG_IMMEDIATE, KEVENT_FLAG_ERROR_EVENTS, KEVENT_FLAG_WORKQ = 0x1, 0x2, 0x20
EV_ERROR, EV_RECEIPT = 0x4000, 0x40

WQ_FLAG_THREAD_OVERCOMMIT = 0x00010000
WQ_FLAG_THREAD_REUSE = 0x00020000
WQ_FLAG_THREAD_NEWSPI = 0x00040000
WQ_FLAG_THREAD_KEVENT = 0x00080000
WQ_FLAG_THREAD_EVENT_MANAGER = 0x00100000
QOS_CLASS_DEFAULT = 0x15

# bsdthread_register's answer on iOS 10: dispatch functions, fine priorities, bsdthread_ctl,
# setself, the maintenance QoS and the kevent work queue.
PTHREAD_FEATURES_IOS10 = 0x01 | 0x02 | 0x04 | 0x08 | 0x10 | 0x40 | 0x40000000   # ... | QOS_DEFAULT
# Without QOS_DEFAULT libpthread's qos encode answers 0 for every class, so libdispatch's
# priority table comes out empty and dispatch_get_global_queue returns NULL.

MAX_EVENTS = 16
KEVENT_DATA_SIZE = 0x8000


def read_changes(k, changes, n):
    out = []
    for i in range(n):
        (ident, filt, flags, qos, udata, fflags, xflags, data,
         e0, e1, e2, e3) = struct.unpack(KEVENT_QOS, k.emu.read(changes + i * KEVENT_QOS_SIZE, KEVENT_QOS_SIZE))
        if os.environ.get('PP_WQTRACE'):
            print(f'[kq] change ident {ident:#x} filter {filt} flags {flags:#x} qos {qos:#x} fflags {fflags:#x} data {data:#x}')
        out.append((ident, filt, flags, fflags, data, udata, (e0, e1), qos & 0xffffffff))
    return out


def pack_event(ev):
    ident, filt, flags, fflags, data, udata, ext = ev
    return struct.pack(KEVENT_QOS, ident, filt, flags, 0, udata, fflags & 0xffffffff, 0, data,
                       ext[0], ext[1], 0, 0)


# sched.block takes a timeout in seconds from now; the kqueue keeps absolute deadlines.
def rel(deadline):
    if deadline is None:
        return None
    from sched import CLOCK
    return max(0.0, deadline - CLOCK.now())


def install(Kernel):
    def workq_kq(self):
        kq = getattr(self, '_workq_kq', None)
        if kq is None:
            kq = self._workq_kq = KQueue(self)
        return kq

    def apply_changes(self, kq, changes):
        errors = []
        for ident, filt, flags, fflags, data, udata, ext, qos in changes:
            err = kq.change(ident, filt, flags, fflags, data, udata, ext, qos)
            if err or flags & EV_RECEIPT:
                errors.append((ident, filt, flags | EV_ERROR, 0, err, udata, ext))
            if self.emu.trace_sys:
                print(f'[kq] workq: filter {filt} ident {ident:#x} flags {flags:#x} fflags {fflags:#x} -> {err}')
        return errors

    # kevent_qos(fd, changelist, nchanges, eventlist, nevents, data_out, data_available, flags)
    def sys_kevent_qos(self):
        fd, changes, nchanges, events, nevents, data_out, data_avail = self.args(7)
        # the stub passes seven arguments in registers; the kernel reads the eighth (flags) from
        # the caller's stack, above the four registers the stub pushed
        flags = self.emu.r32(self.uc.reg_read(UC_ARM_REG_SP) + 16 + 12)
        if self.emu.trace_sys:
            print(f'[kq] kevent_qos fd={fd:#x} nchanges={nchanges} nevents={nevents} flags={flags:#x}')
        if flags & KEVENT_FLAG_WORKQ or fd == 0xffffffff:
            kq = self.workq_kq()
        else:
            kq = self.fds.get(fd)
            if not isinstance(kq, KQueue):
                self.ret(9, True)
                return
        errors = self.apply_changes(kq, read_changes(self, changes, nchanges))
        if kq is getattr(self, '_workq_kq', None):
            self.kevent_worker()           # there is (now) something to wait for
        out = errors[:nevents]
        area = [data_out, self.emu.r32(data_avail)] if data_out and data_avail else None
        def gather():
            evs = kq.collect(nevents, area)
            if area is not None:
                self.emu.w32(data_avail, area[1])
            return evs
        # Events of the work queue kqueue go to its event thread, never back to the caller,
        # which only gets errors (and receipts) for its changes.
        if not out and nevents and not (kq is getattr(self, '_workq_kq', None)):
            out = gather()
        if not out and nevents and not flags & (KEVENT_FLAG_IMMEDIATE | KEVENT_FLAG_WORKQ):
            def complete(timed_out):
                evs = gather()
                for i, ev in enumerate(evs):
                    self.emu.write(events + i * KEVENT_QOS_SIZE, pack_event(ev))
                self.ret(len(evs))
            self.emu.sched.block(f'kevent_qos on kq {fd}', kq.ready_any, complete, None)
            return
        for i, ev in enumerate(out):
            self.emu.write(events + i * KEVENT_QOS_SIZE, pack_event(ev))
        self.ret(len(out))

    # The work queue's event thread: made on first need, then waiting until the work queue kqueue
    # has events, which it is started with.
    def kevent_worker(self):
        t = getattr(self, '_kevent_thread', None)
        if t is not None and not t.dead:
            if t.ready is not None:        # waiting: a new timer may be due sooner
                t.deadline = self.workq_kq().next_deadline()
            return
        t = self.wq_thread(0, WQ_FLAG_THREAD_NEWSPI | WQ_FLAG_THREAD_KEVENT | QOS_CLASS_DEFAULT)
        t.name = 'workq kevent'
        t.kevent_worker = True
        self._kevent_thread = t
        self.kevent_wait(t)

    def kevent_wait(self, t):
        kq = self.workq_kq()
        t.ready = kq.ready_any
        t.why = 'workq kevent wait'
        t.deadline = kq.next_deadline()
        def complete(timed_out):
            data_out = self.kevent_data_area(t)
            # Events of notes registered for the event manager start the thread as the manager
            # (libdispatch runs its timers and other manager work only there); the rest after.
            manager = kq.manager_ready()
            evs = kq.collect(MAX_EVENTS, data_out, manager=manager)
            if not evs:                     # a timer came due without firing: wait again
                self.emu.sched.block('workq kevent wait', kq.ready_any, complete, rel(kq.next_deadline()))
                return
            self.kevent_start(t, evs, data_out[0], manager)
        t.complete = complete

    # Starts the event thread (its registers already restored by the scheduler) at
    # _start_wqthread with evs on its stack, below its pthread_t.
    # Where the kernel puts messages it receives for the event thread's machport events: like
    # XNU, a 32 KB area at the top of the thread's stack, with the event list below it.
    def kevent_data_area(self, t):
        top = t.wq_stack + self.WQ_GUARD + self.WQ_STACK - 0x200
        return [top - KEVENT_DATA_SIZE, KEVENT_DATA_SIZE]

    def kevent_start(self, t, evs, below=None, manager=False):
        base = t.wq_stack
        self_p = base + self.WQ_GUARD + self.WQ_STACK
        top = self_p - 0x200 - KEVENT_DATA_SIZE
        lst = (top - len(evs) * KEVENT_QOS_SIZE) & ~0xf
        for i, ev in enumerate(evs):
            self.emu.write(lst + i * KEVENT_QOS_SIZE, pack_event(ev))
        flags = WQ_FLAG_THREAD_NEWSPI | WQ_FLAG_THREAD_KEVENT
        flags |= WQ_FLAG_THREAD_EVENT_MANAGER if manager else QOS_CLASS_DEFAULT
        if getattr(t, 'kevent_started', False):
            flags |= WQ_FLAG_THREAD_REUSE
        t.kevent_started = True
        for r, v in zip((UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3, UC_ARM_REG_R4, UC_ARM_REG_R5),
                        (self_p, t.port, base + self.WQ_GUARD, lst, flags, len(evs))):
            self.uc.reg_write(r, v & 0xffffffff)
        self.uc.reg_write(UC_ARM_REG_SP, lst - 16)
        self.uc.reg_write(UC_ARM_REG_LR, 0)
        self.uc.reg_write(UC_ARM_REG_PC, self.wq_start & ~1)
        cpsr = self.uc.reg_read(UC_ARM_REG_CPSR)
        self.uc.reg_write(UC_ARM_REG_CPSR, (cpsr | 0x20) if self.wq_start & 1 else (cpsr & ~0x20))
        if self.emu.trace_sys:
            print(f'[kq] workq kevent thread {t.tid} started with {len(evs)} event(s)')

    # WQOPS_THREAD_KEVENT_RETURN: the event thread is done; item/affinity are changes to apply.
    def kevent_return(self, changes, n):
        kq = self.workq_kq()
        self.apply_changes(kq, read_changes(self, changes, n) if changes and n else [])
        t = self.cur
        self.ret(0)
        self.kevent_wait(t)
        complete = t.complete
        self.emu.sched.block('workq kevent wait', kq.ready_any, complete, rel(kq.next_deadline()))

    Kernel.workq_kq = workq_kq
    Kernel.apply_changes = apply_changes
    Kernel.sys_kevent_qos = sys_kevent_qos
    Kernel.kevent_worker = kevent_worker
    Kernel.kevent_wait = kevent_wait
    Kernel.kevent_start = kevent_start
    Kernel.kevent_data_area = kevent_data_area
    Kernel.kevent_return = kevent_return
