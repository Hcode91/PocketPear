"""Touches for iOS 10, as IOHIDEvents.

From iOS 9 UIKit no longer takes GraphicsServices hand events: backboardd sends IOHIDEvents
(a hand event with one finger event per finger, tagged by BackBoardServices with the window's
render context) to the app's HID event client, whose fetcher thread hands them to
-[UIApplication _enqueueHIDEvent:] on the main thread. Here the events are made in the app with
IOKit's own constructors and given straight to _enqueueHIDEvent:, on the main thread while its
run loop waits. Points are portrait screen points, as on the GraphicsServices path.
"""
import struct

from unicorn.arm_const import *

from guestcall import GuestCalls, fbits

HAND, FINGER = 3, 2                 # kIOHIDDigitizerTransducerType Hand, Finger
RANGE, TOUCH, POSITION = 1, 2, 4    # kIOHIDDigitizerEvent mask bits
IS_DISPLAY_INTEGRATED = (11 << 16) | 25   # kIOHIDEventFieldDigitizerIsDisplayIntegrated


class HidTouches:
    def __init__(self, emu):
        self.emu = emu
        self.uc = emu.uc
        self.calls = None
        self.queue = []             # (stamp, [(slot, x, y, down)], kind) waiting for the main thread

    def install(self, stubs):
        names = self.emu.syms
        self.fn = self.emu.syms.fn
        need = ['_IOHIDEventCreateDigitizerEvent', '_IOHIDEventCreateDigitizerFingerEvent',
                '_IOHIDEventAppendEvent', '_IOHIDEventSetIntegerValue', '_BKSHIDEventSetDigitizerInfo',
                '_CFRelease', '_objc_getClass', '_sel_registerName', '_objc_msgSend']
        missing = [n for n in need if n not in self.fn]
        if missing:
            print(f'[hid] touches unavailable: {missing}')
            return
        self.calls = GuestCalls(self.emu, stubs)
        page = self.emu.find_free(0x1000)
        self.emu.map(page, 0x1000)
        self.emu.write(page, b'UIApplication\0sharedApplication\0_enqueueHIDEvent:\0keyWindow\0_contextId\0')
        self.s_app, self.s_shared, self.s_enqueue = page, page + 14, page + 32
        self.s_key, self.s_context = page + 50, page + 60

    def add(self, stamp, kind, paths):
        self.queue.append((stamp, kind, paths))

    def next_due(self):
        if self.calls is None or not self.queue or self.calls.busy():
            return None
        if not self.emu.frontboard.main_waiting():
            return None
        return 0.0

    def deliver(self):
        if self.next_due() is None or self.emu.displaylinks.saved is not None:
            return
        ui = getattr(self.emu, 'ui', None)
        if ui is not None and ui.calls is not None and ui.calls.busy():
            return
        stamp, kind, paths = self.queue.pop(0)
        self.calls.start(self.send(stamp, kind, paths), 'delivering a touch')

    def send(self, stamp, kind, paths):
        f = self.fn
        lo, hi = stamp & 0xffffffff, stamp >> 32
        touching = any(d for _, _, _, d in paths)
        hand, _ = yield (f['_IOHIDEventCreateDigitizerEvent'],
                         [0, lo, hi, HAND, 0, 0, TOUCH | RANGE if kind != 'drag' else POSITION, 0,
                          fbits(0.0), fbits(0.0), fbits(0.0), fbits(0.0), fbits(0.0),
                          0, int(touching), 0])
        if not hand:
            return
        yield (f['_IOHIDEventSetIntegerValue'], [hand, IS_DISPLAY_INTEGRATED, 1])
        for slot, x, y, down in paths:
            mask = POSITION if kind == 'drag' else TOUCH | RANGE
            finger, _ = yield (f['_IOHIDEventCreateDigitizerFingerEvent'],
                               [0, lo, hi, slot + 1, slot + 2, mask,
                                fbits(x), fbits(y), fbits(0.0), fbits(1.0 if down else 0.0), fbits(0.0),
                                int(down), int(down), 0])
            if finger:
                yield (f['_IOHIDEventAppendEvent'], [hand, finger])
                yield (f['_CFRelease'], [finger])
        send = f['_objc_msgSend']
        cls, _ = yield (f['_objc_getClass'], [self.s_app])
        sel, _ = yield (f['_sel_registerName'], [self.s_shared])
        app, _ = yield (send, [cls, sel])
        # the touch goes to the window whose render context it names: the key window's (the
        # newest context can be a window that is hidden again, such as the keyboard's, and a
        # touch for it reaches no window: Marble Blast's menu froze after its name entry)
        context = 0
        if app:
            sel, _ = yield (f['_sel_registerName'], [self.s_key])
            window, _ = yield (send, [app, sel])
            if window:
                sel, _ = yield (f['_sel_registerName'], [self.s_context])
                context, _ = yield (send, [window, sel])
        if not context:
            contexts = getattr(self.emu.kernel, 'render_contexts', [])
            context = contexts[-1] if contexts else 0
        # BKSHIDEventSetDigitizerInfo(event, context, gesture possible, gesture change, display
        # UUID, initial touch time (double), maximum force)
        yield (f['_BKSHIDEventSetDigitizerInfo'], [hand, context, 0, 0, 0, 0, 0, fbits(0.0)])
        sel, _ = yield (f['_sel_registerName'], [self.s_enqueue])
        yield (send, [app, sel, hand])
        yield (f['_CFRelease'], [hand])
