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
