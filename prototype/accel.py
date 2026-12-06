"""The accelerometer, for games that steer by tilting (UIAccelerometer).

Nothing here runs backboardd's accelerometer, so readings are handed to UIKit directly: once a
game gives +[UIAccelerometer sharedAccelerometer] a delegate, -_acceleratedInX:y:z:timestamp:
is called on the main thread while its run loop waits, as UIKit does with each device sample;
it makes the UIAcceleration and calls the delegate.

Readings are in g, in the iPhone's own axes (x right, y towards the top, z out of the screen;
lying flat face up reads 0, 0, -1). The phone side converts its sensor to these (tilt() in
pocketpear_android); on the desktop PP_TILT="x,y,z" sets a fixed reading.
"""
import os
import struct

from unicorn import UC_HOOK_CODE
from unicorn.arm_const import *

from guestcall import GuestCalls
from sched import CLOCK

RATE = 30.0          # readings a second (UIKit's games ask for 30 to 60)


class Accelerometer:
    def __init__(self, emu):
        self.emu = emu
        self.calls = None
        self.target = 0                 # the shared UIAccelerometer, once it has a delegate
        self.due = 0.0
        # PP_TILT: "x,y,z", or a script "seconds:x,y,z;seconds:x,y,z" (guest time) for tests
        self.script = []
        for part in filter(None, os.environ.get('PP_TILT', '').split(';')):
            t, _, v = part.rpartition(':')
            self.script.append((float(t or 0), tuple(float(n) for n in v.split(','))))
        self.value = (0.0, 0.0, -1.0)
        self.sent = 0

    def install(self, stubs):
        syms = self.emu.syms
        set_delegate = syms.get('-[UIAccelerometer setDelegate:] (UIKit)')
        self.accelerated = syms.get('-[UIAccelerometer _acceleratedInX:y:z:timestamp:] (UIKit)')
        if not set_delegate or not self.accelerated or '_sel_registerName' not in syms.fn:
            return
        self.calls = GuestCalls(self.emu, stubs)
        page = self.emu.find_free(0x1000)
        self.emu.map(page, 0x1000)
        self.emu.write(page, b'_acceleratedInX:y:z:timestamp:\0')
        self.s_accel = page
        self.sel = 0
        a = set_delegate & ~1
        self.emu.uc.hook_add(UC_HOOK_CODE, self.on_set_delegate, begin=a, end=a)

    def on_set_delegate(self, uc, address, size, data):
        delegate = uc.reg_read(UC_ARM_REG_R2)
        self.target = uc.reg_read(UC_ARM_REG_R0) if delegate else 0
        if delegate:
            print(f'[accel] the game reads the accelerometer; readings go to {self.target:#x}')

    def set(self, x, y, z):
        self.value = (x, y, z)

    def next_due(self):
        if self.calls is None or not self.target or self.calls.busy():
            return None
        links = self.emu.displaylinks
        if links.saved is not None or not links.main_waiting():
            return None
        return self.due

    def deliver(self):
        if self.next_due() is None or CLOCK.now() < self.due:
            return
        self.due = CLOCK.now() + 1.0 / RATE
        self.calls.start(self.send(), 'an accelerometer reading')

    def send(self):
        if not self.sel:
            self.sel, _ = yield (self.emu.syms.fn['_sel_registerName'], [self.s_accel])
        while self.script and CLOCK.now() >= self.script[0][0]:
            self.value = self.script.pop(0)[1]
        x, y, z = self.value
        # all doubles: x in r2-r3, then y, z and the timestamp on the stack (armv7 softfp)
        words = struct.unpack('<8I', struct.pack('<4d', x, y, z, CLOCK.now()))
        yield (self.accelerated, [self.target, self.sel, *words])
        self.sent += 1
        if self.sent == 1:
            print(f'[accel] {self.sent} reading(s) given, now {x:.2f}, {y:.2f}, {z:.2f}')
