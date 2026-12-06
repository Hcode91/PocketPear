"""iOS 10's backboardd services, as BackBoardServices asks for them.

On iOS 6 UIKit learns about the screen and the system from GraphicsServices events (backboard.py).
On iOS 10 it asks backboardd directly, over MIG subsystems of BackBoardServices':

* com.apple.backboard.display.services (6001000...): BKSDisplayServicesStart wants "is
  backboardd alive" and the main screen's size and scale before UIApplicationMain goes on.
"""
import struct

from services.base import MigServer


class DisplayServices(MigServer):
    name = 'bks-display'

    def screen(self):
        if getattr(self.k.emu, 'ipad', False):
            return 768.0, 1024.0, 1.0
        return 640.0, 1136.0, 2.0

    # BKSDisplayServicesStart: backboardd is alive.
    def msg_6001000(self, req):
        return self.reply(req, ret=0, data=struct.pack('<I', 1))

    # BKSDisplayServicesGetMainScreenInfo: width and height in pixels, then the x and y scale.
    def msg_6001005(self, req):
        w, h, s = self.screen()
        return self.reply(req, ret=0, data=struct.pack('<ffff', w, h, s, s))

    def default(self, req):
        return self.reply(req, ret=0)


# com.apple.frontboard.workspace: FrontBoard, in SpringBoard. The app's FBSWorkspaceClient
# connects and sends its messages here; none is answered, because the one thing the app needs
# from FrontBoard, its main scene, is made inside the app (frontboard.py).
class SilentService(MigServer):
    name = 'silent'

    def __init__(self, kernel, label):
        super().__init__(kernel)
        self.name = label

    def handle(self, req):
        n = self.seen.get(req.id, 0) + 1
        self.seen[req.id] = n
        if n <= 3:
            print(f'[{self.name}] message {req.id:#x} ({len(req.raw)} bytes), not answered')
        return []


class FrontBoardWorkspace(SilentService):
    def __init__(self, kernel):
        super().__init__(kernel, 'frontboard')


# An XPC service that is not here but whose clients wait for a reply (CrashReporterSupport's
# SimulateCrash sends one synchronously and waits for ever): every message that asks for a
# reply gets an empty dictionary.
class EmptyXpcReplies(SilentService):
    def handle(self, req):
        import xpcwire
        n = self.seen.get(req.id, 0) + 1
        self.seen[req.id] = n
        if n <= 3:
            print(f'[{self.name}] message {req.id:#x} ({len(req.raw)} bytes), answered empty')
        if req.id == 0x77303074:
            # The connection's check-in ("w00t") moves the receive right the client will send
            # its messages to; this service now answers on it too.
            for name, disp in req.ports:
                p = self.k.pr.get(name)
                if disp == 16 and p is not None:
                    p.server = self
            return []
        if not req.local:
            return []
        payload, _ = xpcwire.encode({})
        return [struct.pack('<6I', 0x12, 24 + len(payload), 0, req.local, 0, 0x20000000) + payload]
