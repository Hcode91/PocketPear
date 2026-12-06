"""mach_msg: the kernel's MIG servers (task, host, vm, port) and stand-ins for system services.

A request's msgh_id names the routine; the reply goes back into the caller's buffer as
header + NDR record + return code (+ out values), with id = request id + 100.
"""
import struct

KERN_SUCCESS, KERN_FAILURE, KERN_INVALID_ARGUMENT = 0, 5, 4
MACH_RCV_TIMED_OUT = 0x10004003
MIG_BAD_ID = -303
MACH_SEND_MSG, MACH_RCV_MSG = 1, 2
NDR = struct.pack('<8B', 0, 0, 0, 0, 1, 0, 0, 0)

NAMES = {200: 'host_info', 201: 'host_kernel_version', 202: 'host_page_size', 205: 'host_get_io_master',
         206: 'host_get_clock_service', 3405: 'task_info', 3409: 'task_get_special_port', 3410: 'task_set_special_port',
         3402: 'task_threads', 3418: 'semaphore_create', 3419: 'semaphore_destroy', 3404: 'mach_ports_lookup', 3206: 'mach_port_deallocate', 3204: 'mach_port_allocate',
         3213: 'mach_port_request_notification', 3214: 'mach_port_insert_right', 3217: 'mach_port_get_attributes',
         3218: 'mach_port_set_attributes', 3216: 'mach_port_set_seqno',
         4800: 'mach_vm_allocate', 4801: 'mach_vm_deallocate', 4802: 'mach_vm_protect', 4811: 'mach_vm_map',
         4813: 'mach_vm_remap', 4816: 'mach_vm_region', 3800: 'vm_region', 3801: 'vm_allocate', 3802: 'vm_deallocate', 3803: 'vm_protect',
         3812: 'vm_map', 3612: 'thread_info', 3616: 'thread_policy', 3617: 'thread_policy_set', 3618: 'thread_policy_get',
         1000: 'clock_get_time', 1001: 'clock_get_attributes', 404: 'bootstrap_look_up',
         3600: 'thread_terminate', 3605: 'thread_suspend', 3606: 'thread_resume', 3603: 'thread_get_state',
         3604: 'thread_set_state', 3402: 'task_threads'}


import json, os
from kernel import _data
_MIG = {int(k): v for k, v in json.loads(_data('migids.json')).items()}
for _k, _v in _MIG.items():
    NAMES.setdefault(_k, _v[len('_kernelrpc_'):] if _v.startswith('_kernelrpc_') else _v)


# A Mach message to one of the kernel's own ports (task, host, thread, clock, semaphore...).
class MachMsg:
    def __init__(self, kernel):
        self.k = kernel
        self.emu = kernel.emu
        self.seen = {}

    # A message to a kernel port: the routine named by its id (migids.json) runs as mig_<name> and
    # returns the reply body, which is written back as the reply message.
    def msg(self, msg_p, option, send_size, rcv_size, rcv_name, timeout, notify):
        if not (option & MACH_SEND_MSG):
            if option & MACH_RCV_MSG:
                # Nothing will ever arrive on a receive-only wait yet.
                return MACH_RCV_TIMED_OUT
            return KERN_SUCCESS
        bits, size, remote, local, reserved, mid = struct.unpack('<6I', self.emu.read(msg_p, 24))
        if remote == 0 or remote == 0xffffffff:
            return 0x10000003          # MACH_SEND_INVALID_DEST
        size = send_size or size        # the kernel goes by send_size; msgh_size is not trusted
        body = self.emu.read(msg_p + 24, max(0, size - 24))
        name = NAMES.get(mid, '?')
        dest = self.k.pr.kind(remote) or f'port {remote:#x}'
        n = self.seen.get(mid, 0) + 1
        self.seen[mid] = n
        if n <= 3 or self.emu.trace:
            print(f'[mach] msg id {mid} ({name}) to {dest}, size {size} bits {bits:#x} send_size {send_size} opt {option:#x}')
        if dest == 'bootstrap':
            out = self.k.bootstrap.handle(mid, body)
            h = out is not None
        else:
            h = getattr(self, 'mig_' + name.replace('?', ''), None)
            out = h(body, remote) if h else None
        from ports import trailer, TOKEN_KERNEL, TOKEN_LAUNCHD
        token = TOKEN_LAUNCHD if dest == 'bootstrap' else TOKEN_KERNEL
        if isinstance(out, bytearray):     # pre-built complex reply body (after the header)
            if option & MACH_RCV_MSG:
                rid = 0x20000000 if mid == 0x10000000 else mid + 100     # XPC pipe replies
                header = struct.pack('<6I', 0x80000000 | 0x12, 24 + len(out), 0, local, 0, rid)
                self.emu.write(msg_p, header + bytes(out) + trailer(option, token=token))
            return KERN_SUCCESS
        if out is None:
            # Unknown routine: most kernel MIG calls are setters whose reply is only a return
            # code, so answer success. A getter will see a short reply and fail its own size check.
            out = struct.pack('<i', KERN_SUCCESS if (h is None and dest != 'bootstrap') else (MIG_BAD_ID if h is None else KERN_FAILURE))
            simple = True
            ports = None
        elif isinstance(out, tuple):      # (ports to transfer, trailing data) for complex replies
            ports, trailing = out
            simple = False
        else:
            simple = True
        if not (option & MACH_RCV_MSG):
            return KERN_SUCCESS
        if simple:
            reply = NDR + out
            header = struct.pack('<6I', 0x12, 24 + len(reply), 0, local, 0, mid + 100)
            self.emu.write(msg_p, header + reply + trailer(option, token=token))
        else:
            # complex: header, body count, port descriptors, NDR, trailing data
            # a port is a name (a send right) or (name, disposition as received)
            desc = b''.join(struct.pack('<IIHBB', *((p[0], 0, 0, p[1], 0) if isinstance(p, tuple) else (p, 0, 0, 0x11, 0)))
                            for p in ports)
            reply = struct.pack('<I', len(ports)) + desc + (NDR + trailing if trailing else b'')
            header = struct.pack('<6I', 0x80000012, 24 + len(reply), 0, local, 0, mid + 100)
            self.emu.write(msg_p, header + reply + trailer(option, token=token))
        return KERN_SUCCESS

    # ---------------------------------------------------------------- host
    def mig_host_info(self, body, port):
        flavor, count = struct.unpack_from('<iI', body, 8)
        if flavor == 1:   # HOST_BASIC_INFO
            # max_cpus, avail_cpus, memory_size, cpu_type (ARM), cpu_subtype (armv7s), threadtype,
            # physical_cpu, logical_cpu, logical_cpu_max, max_mem
            info = struct.pack('<iiIiiiiiiQ', 2, 2, 1 << 30, 12, 11, 0, 2, 2, 2, 1 << 30)[:min(count, 12) * 4]
        elif flavor == 5:  # HOST_PRIORITY_INFO
            info = struct.pack('<8i', 31, 31, 0, 31, 47, 0, 47, 79)
        else:
            return None
        n = len(info) // 4
        return struct.pack('<iI', KERN_SUCCESS, n) + info

    def mig_host_page_size(self, body, port):
        return struct.pack('<iI', KERN_SUCCESS, 4096)

    # ---------------------------------------------------------------- task
    def mig_task_get_special_port(self, body, port):
        which, = struct.unpack_from('<i', body, 8)
        if which == 4:        # TASK_BOOTSTRAP_PORT
            p = getattr(self.k, 'bootstrap_port', None) or self.k.new_port('bootstrap')
            self.k.bootstrap_port = p
            return ([p], None)
        if self.emu.ios >= 10:
            # Others, as a device answers them: the task's own ports, the host, or (for ports
            # nobody set) MACH_PORT_NULL. libdispatch's manager asks and stops on a failure.
            special = {1: self.k.task_port, 2: self.k.host_port, 3: self.k.task_port}.get(which, 0)
            return ([special], None)
        return None

    # task_info: TASK_DYLD_INFO tells libSystem where dyld keeps its list of loaded images.
    def mig_task_info(self, body, port):
        flavor, count = struct.unpack_from('<iI', body, 8)
        if flavor == 17:   # TASK_DYLD_INFO: all_image_info_addr(64), size(64), format
            addr = getattr(self.k, 'all_image_info_addr', 0)
            info = struct.pack('<QQi', addr, 0, 1)
        elif flavor in (3, 18, 20):    # TASK_BASIC_INFO variants
            info = bytes(count * 4)
        else:
            return None
        return struct.pack('<iI', KERN_SUCCESS, len(info) // 4) + info

    def mig_thread_policy_set(self, body, port): return struct.pack('<i', KERN_SUCCESS)
    def mig_thread_policy(self, body, port): return struct.pack('<i', KERN_SUCCESS)

    def mig_task_get_exception_ports(self, body, port):
        # No exception handlers: 32 null port descriptors and an empty mask list.
        desc = struct.pack('<IIHBB', 0, 0, 0, 0x11, 0) * 32
        return bytearray(struct.pack('<I', 32) + desc + NDR + struct.pack('<I', 0))

    # vm_map (the MIG routine): maps memory, at an address the caller chose or anywhere free with
    # the alignment its mask asks for.
    def mig_vm_map(self, body, port):
        # complex request: body count, memory object port descriptor, NDR, then the arguments
        address, size, mask, flags = struct.unpack_from('<IIII', body, 4 + 12 + 8)
        if flags & 1 or not address:            # VM_FLAGS_ANYWHERE
            align = max(4096, (mask + 1) if mask else 4096)
            a = self.emu.find_free(size + align)
            a = (a + align - 1) & ~(align - 1)
        else:
            a = address
        print('[mach] vm_map body', [hex(x) for x in struct.unpack_from('<%dI' % (len(body)//4), body)])
        print(f'[mach] vm_map addr={address:#x} size={size:#x} mask={mask:#x} flags={flags:#x} -> {a:#x}')
        self.emu.map(a, size)
        self.emu.write(a, bytes((size + 0xfff) & ~0xfff))
        return struct.pack('<iI', KERN_SUCCESS, a)

    # mach_vm_map (iOS 10): as vm_map, with 64-bit address, size and mask.
    def mig_mach_vm_map(self, body, port):
        address, size, mask = struct.unpack_from('<QQQ', body, 24)
        flags, = struct.unpack_from('<I', body, 48)
        if flags & 1 or not address:            # VM_FLAGS_ANYWHERE
            align = max(4096, (mask + 1) if mask else 4096)
            a = self.emu.find_free(size + align)
            a = (a + align - 1) & ~(align - 1)
        else:
            a = address
        self.emu.map(a, size)
        self.emu.write(a, bytes((size + 0xfff) & ~0xfff))
        return struct.pack('<iQ', KERN_SUCCESS, a)

    # vm_remap / mach_vm_remap: maps a copy of another range of the task's memory. libobjc does
    # this for imp_implementationWithBlock: it maps a copy of its trampoline code page beside a
    # data page, so Core Data's and other frameworks' block-based methods jump through it. The
    # copy is taken now; a later write to the source is not seen (true sharing is not needed by
    # anything that remaps here).
    def _remap(self, address, size, mask, flags, src):
        size = (size + 0xfff) & ~0xfff
        if flags & 1:                           # VM_FLAGS_ANYWHERE
            align = max(4096, (mask + 1) if mask else 4096)
            a = self.emu.find_free(size + align)
            a = (a + align - 1) & ~(align - 1)
        else:
            # Fixed: libobjc remaps over a page it allocated and freed itself, which may still be
            # mapped here (freed memory is not always unmapped), so the range is taken over.
            a = address & ~0xfff
        src &= ~0xfff                           # libobjc passes a Thumb function address
        data = self.emu.read(src, size)
        self.emu.map(a, size)
        self.emu.write(a, data)
        print(f'[mach] remap {src:#x} -> {a:#x} size {size:#x} flags {flags:#x}')
        return a

    def mig_vm_remap(self, body, port):
        # complex request: body count, source task port descriptor, NDR, then the arguments
        address, size, mask, flags, src, copy, inherit = struct.unpack_from('<7I', body, 24)
        a = self._remap(address, size, mask, flags, src)
        return struct.pack('<iIii', KERN_SUCCESS, a, 7, 7)

    def mig_mach_vm_remap(self, body, port):
        address, size, mask = struct.unpack_from('<QQQ', body, 24)
        flags, src, copy, inherit = struct.unpack_from('<IQII', body, 48)
        a = self._remap(address, size, mask, flags, src)
        return struct.pack('<iQii', KERN_SUCCESS, a, 7, 7)

    # mach_ports_lookup: the task's registered ports, all null here.
    def mig_mach_ports_lookup(self, body, port):
        # The ports launchd registered for the task: an out-of-line array of three, all null.
        n = 3
        a = self.emu.find_free(4096)
        self.emu.map(a, 4096)
        self.emu.write(a, bytes(4 * n))
        desc = struct.pack('<IIBBBB', a, n, 1, 0, 0x11, 2)      # 32-bit layout: address, count, deallocate, copy, disposition, type=OOL_PORTS
        return bytearray(struct.pack('<I', 1) + desc + NDR + struct.pack('<I', n))

    def mig_semaphore_create(self, body, port):
        policy, value = struct.unpack_from('<ii', body, 8)
        p = self.k.new_port('semaphore')
        self.k.pr.get(p).value = value
        return ([p], None)

    def mig_semaphore_destroy(self, body, port): return struct.pack('<i', KERN_SUCCESS)

    def mig_host_get_clock_service(self, body, port):
        which, = struct.unpack_from('<i', body, 8)
        return ([self.k.new_port(f'clock{which}')], None)

    def mig_clock_get_time(self, body, port):
        # clock0 is SYSTEM_CLOCK (time since boot), clock1 CALENDAR_CLOCK (wall time)
        import time
        from sched import CLOCK
        t = time.time() if self.k.pr.kind(port) == 'clock1' else CLOCK.now()
        return struct.pack('<iIi', KERN_SUCCESS, int(t), int((t % 1) * 1e9))

    def mig_mach_port_deallocate(self, body, port): return struct.pack('<i', KERN_SUCCESS)

    # ---------------------------------------------------------------- threads
    ARM_REGS = None

    def thread_for(self, port):
        for t in self.emu.sched.threads:
            if t.port == port and not t.dead:
                return t
        return None

    def mig_task_threads(self, body, port):
        ports = [t.port for t in self.emu.sched.threads if not t.dead]
        a = self.emu.find_free(4096)
        self.emu.map(a, 4096)
        self.emu.write(a, struct.pack(f'<{len(ports)}I', *ports))
        desc = struct.pack('<IIBBBB', a, len(ports), 1, 0, 0x11, 2)
        return bytearray(struct.pack('<I', 1) + desc + NDR + struct.pack('<I', len(ports)))

    def mig_thread_suspend(self, body, port):
        t = self.thread_for(port)
        if t is None:
            return struct.pack('<i', 15)
        t.suspended = getattr(t, 'suspended', 0) + 1
        return struct.pack('<i', KERN_SUCCESS)

    def mig_thread_resume(self, body, port):
        t = self.thread_for(port)
        if t is None:
            return struct.pack('<i', 15)
        t.suspended = max(0, getattr(t, 'suspended', 0) - 1)
        return struct.pack('<i', KERN_SUCCESS)

    def regs(self):
        from unicorn.arm_const import (UC_ARM_REG_R0, UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC,
                                       UC_ARM_REG_CPSR)
        return [UC_ARM_REG_R0 + i for i in range(13)] + [UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_CPSR]

    # thread_get_state: another thread's registers (the garbage collector and crash reporters ask
    # for these).
    def mig_thread_get_state(self, body, port):
        flavor, count = struct.unpack_from('<iI', body, 8)
        t = self.thread_for(port)
        if t is None:
            return struct.pack('<i', 15)
        if flavor != 1:                       # ARM_THREAD_STATE only
            return struct.pack('<i', KERN_INVALID_ARGUMENT)
        if t is self.emu.sched.cur:
            vals = [self.emu.uc.reg_read(r) for r in self.regs()]
        else:
            vals = [t.ctx.reg_read(r) for r in self.regs()]
        n = min(count, 17)
        return struct.pack('<iI', KERN_SUCCESS, n) + struct.pack(f'<{n}I', *vals[:n])

    # thread_set_state: sets another, stopped thread's registers.
    def mig_thread_set_state(self, body, port):
        flavor, count = struct.unpack_from('<iI', body, 8)
        t = self.thread_for(port)
        if t is None or flavor != 1 or t is self.emu.sched.cur:
            return struct.pack('<i', KERN_INVALID_ARGUMENT)
        vals = struct.unpack_from(f'<{min(count, 17)}I', body, 16)
        for r, v in zip(self.regs(), vals):
            t.ctx.reg_write(r, v)
        return struct.pack('<i', KERN_SUCCESS)

    def mig_mach_port_set_context(self, body, port):
        name, ctx = struct.unpack_from('<IQ', body, 8)
        p = self.k.pr.get(name)
        if p is None:
            return struct.pack('<i', 15)
        p.context = ctx
        return struct.pack('<i', KERN_SUCCESS)

    def mig_mach_port_get_context(self, body, port):
        name, = struct.unpack_from('<I', body, 8)
        p = self.k.pr.get(name)
        if p is None:
            return struct.pack('<i', 15)
        if self.k.emu.trace_sys or os.environ.get('PP_IPC'):
            print(f'[mach] get_context {name:#x} -> {p.context:#x}')
        return struct.pack('<iQ', KERN_SUCCESS, p.context)

    # mach_port_type: what rights the task holds for a port name.
    def mig_mach_port_type(self, body, port):
        name, = struct.unpack_from('<I', body, 8)
        p = self.k.pr.get(name)
        if p is None:
            return struct.pack('<i', 15)                       # KERN_INVALID_NAME
        if p.kind in ('receive', 'service-local'):
            t = 0x30000                                        # receive + send
        elif p.kind == 'set':
            t = 0x80000
        elif p.kind == 'dead':
            t = 0x100000
        else:
            t = 0x10000                                        # send
        return struct.pack('<iI', KERN_SUCCESS, t)
    # mach_port_request_notification: no notification is ever sent; the previous request (none)
    # comes back as a send-once right, which is what MIG checks for.
    def mig_mach_port_request_notification(self, body, port): return ([(0, 18)], b'')
    def mig_mach_port_set_attributes(self, body, port): return struct.pack('<i', KERN_SUCCESS)

    # mach_port_get_attributes: the queue limit (IOKit reads it before raising it for its HID
    # event port), the receive status, or the dead-name request table size.
    def mig_mach_port_get_attributes(self, body, port):
        name, flavor, count = struct.unpack_from('<III', body, 8)
        if flavor == 1:                         # MACH_PORT_LIMITS_INFO: mpl_qlimit
            info = [5]
        elif flavor == 2:                       # MACH_PORT_RECEIVE_STATUS (mach_port_status_t)
            p = self.k.pr.get(name)
            n = len(p.queue) if p is not None and hasattr(p, 'queue') else 0
            info = [0, 0, 0, 0, 5, n, 0, 0, 0, 0]
        elif flavor == 3:                       # MACH_PORT_DNREQUESTS_SIZE
            info = [0]
        else:
            return struct.pack('<iI', 4, 0)     # KERN_INVALID_ARGUMENT
        info = info[:count]
        return struct.pack('<iI', KERN_SUCCESS, len(info)) + struct.pack(f'<{len(info)}i', *info)
