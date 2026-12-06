"""A stand-in for launchd's bootstrap server: the guest's Mach service names.

The app checks in the ports it serves (GraphicsServices' event port, for one) and looks up the
system's. Names it checks in become receive rights it holds; names the system would serve are
answered by the stand-ins in services/ when one exists, and as unknown otherwise.
"""
import struct

BOOTSTRAP_UNKNOWN_SERVICE = 1102
# Services whose clients cope with a failed lookup (MobileGestalt answers from its cache).
FAILED_XPC_LOOKUPS = {'com.apple.mobilegestalt.xpc'}
BOOTSTRAP_SERVICE_ACTIVE = 1103
NDR = struct.pack('<8B', 0, 0, 0, 0, 1, 0, 0, 0)
MOVE_RECEIVE, MOVE_SEND = 16, 17


def port_reply(port, disposition):
    """A complex MIG reply body carrying one port."""
    return bytearray(struct.pack('<I', 1) + struct.pack('<IIHBB', port, 0, 0, disposition, 0))


# launchd's bootstrap service: looks up and registers named services. The services the app needs
# from the system (SpringBoard's purple ports, backboardd, the render server, syslog...) are made
# on first look-up by the stand-ins in services/; anything else is unknown, as on a device without
# that daemon.
class Bootstrap:
    def __init__(self, kernel):
        self.k = kernel
        self.services = {}        # name -> port name in the guest's space
        self.providers = {}       # name -> factory() -> port, for system services we stand in for
        from services.springboard import Workspace, SystemApp
        self.providers['PurpleWorkspacePort'] = lambda: Workspace(kernel).port
        self.providers['PurpleSystemAppPort'] = lambda: SystemApp(kernel).port
        from services.backboard import HIDServices
        self.providers['com.apple.backboard.hid.services'] = lambda: HIDServices(kernel).port
        from services.syslog import SysLogger
        self.providers['com.apple.system.logger'] = lambda: SysLogger(kernel).port
        from services.bks import DisplayServices
        self.providers['com.apple.backboard.display.services'] = lambda: DisplayServices(kernel).port
        from services.bks import FrontBoardWorkspace
        self.providers['com.apple.frontboard.workspace'] = lambda: FrontBoardWorkspace(kernel).port
        # Services an iOS 10 app only tells things (no reply awaited): a port that takes the
        # messages is enough, where a failed lookup would crash libxpc's connection handler.
        from services.bks import SilentService
        for n in ('com.apple.assertiond.processinfoservice',):
            self.providers[n] = (lambda n=n: SilentService(kernel, n.split('.')[-2]).port)
        from services.bks import EmptyXpcReplies
        for n, label in (('com.apple.ReportCrash.SimulateCrash', 'reportcrash'), ('com.apple.lsd.mapdb', 'lsd')):
            self.providers[n] = (lambda label=label: EmptyXpcReplies(kernel, label).port)
        from services.carender import RenderServer
        self.providers['com.apple.CARenderServer'] = lambda: RenderServer(kernel).port

    def name(self, body, off):
        return body[off:off + 128].split(b'\0')[0].decode('utf-8', 'replace')

    # iOS 8 and later ask launchd over an XPC pipe (message id 0x10000000): a dictionary with the
    # routine number and the service name; the answer is a dictionary with the port.
    def handle_xpc(self, body):
        import xpcwire
        o = body.find(struct.pack("<I", xpcwire.MAGIC))
        if o < 0: print("[launchd] XPC body", bytes(body[:64]).hex())
        if o < 0:
            return None
        req = xpcwire.decode(body[o:])
        routine = req.get('routine') if isinstance(req, dict) else None
        name = req.get('name') if isinstance(req, dict) else None
        if not getattr(self, '_xpc_shown', False):
            self._xpc_shown = True
            print(f'[launchd] XPC request {req}')
        p = None
        if name is not None:
            p = self.services.get(name)
            if p is None and name in self.providers:
                p = self.services[name] = self.providers[name]()
        if routine == 206 and name is not None:     # check in: the caller gets the receive right
            p = self.services.get(name)
            if p is None or self.k.pr.kind(p) != 'receive':
                p = self.k.new_port('receive')
                self.k.pr.get(p).label = name
                self.services[name] = p
            print(f'[launchd] XPC check-in {name!r} -> {p:#x}')
            self.k.launcher.note_check_in(name, p)
            return self.xpc_reply({'port': xpcwire.Port(p, 'recv')})
        if routine == 204 and name is not None:     # register: a send right the caller made
            ndesc, = struct.unpack_from('<I', body, 0)
            port = struct.unpack_from('<I', body, 4)[0] if ndesc else 0
            if port:
                self.services[name] = port
                self.k.launcher.note_check_in(name, port, replace=True)
            print(f'[launchd] XPC register {name!r} -> {port:#x}')
            return self.xpc_reply({})
        if routine != 207: print("[launchd] XPC routine", req)
        print(f'[launchd] XPC routine {routine} {name!r} -> {"unknown" if p is None else hex(p)}')
        if p is None and routine == 804 and name is not None and self.k.emu.ios >= 10 \
                and name not in FAILED_XPC_LOOKUPS:
            # A daemon that is not here. iOS 10 frameworks often talk to one over NSXPC with a
            # synchronous call, and a failed lookup leaves that call waiting for ever; a service
            # that answers every message with an empty dictionary makes it fail the way a
            # dropped reply does (NSXPC calls the error handler).
            from services.bks import EmptyXpcReplies
            p = self.services[name] = EmptyXpcReplies(self.k, name.split('.')[-1]).port
            print(f'[launchd] {name!r} is not here; its messages get empty replies')
        if p is None:
            reply = {'error': BOOTSTRAP_UNKNOWN_SERVICE}
        else:
            reply = {'port': xpcwire.Port(p, 'send')}
        return self.xpc_reply(reply)

    def xpc_reply(self, reply):
        import xpcwire
        payload, ports = xpcwire.encode(reply)
        desc = b''.join(struct.pack('<IIHBB', q.name, 0, 0, MOVE_RECEIVE if q.kind == 'recv' else MOVE_SEND, 0)
                        for q in ports)
        return bytearray(struct.pack('<I', len(ports)) + desc + payload)

    def handle(self, mid, body):
        """Returns a reply body (bytes: simple RetCode reply; bytearray: complex) or None if unknown."""
        if mid == 0x10000000:
            return self.handle_xpc(body)
        if mid == 402:                          # bootstrap_check_in
            name = self.name(body, 8)
            p = self.services.get(name)
            if p is None or self.k.pr.kind(p) != 'receive':
                p = self.k.new_port('receive')
                self.k.pr.get(p).label = name
                self.services[name] = p
            print(f'[launchd] check-in {name!r} -> {p:#x}')
            self.k.launcher.note_check_in(name, p)
            return port_reply(p, MOVE_RECEIVE)
        if mid == 403:                          # bootstrap_register
            port, = struct.unpack_from('<I', body, 4)
            name = self.name(body, 24)
            self.services[name] = port
            print(f'[launchd] register {name!r} -> {port:#x}')
            self.k.launcher.note_check_in(name, port, replace=True)
            return struct.pack('<i', 0)
        if mid == 404:                          # bootstrap_look_up
            name = self.name(body, 8)
            p = self.services.get(name)
            if p is None and name in self.providers:
                p = self.services[name] = self.providers[name]()
            print(f'[launchd] look-up {name!r} -> {"unknown" if p is None else hex(p)}')
            if p is None:
                return struct.pack('<i', BOOTSTRAP_UNKNOWN_SERVICE)
            return port_reply(p, MOVE_SEND)
        return None
