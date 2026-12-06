"""Typing: the phone's keyboard stands in for the iPhone's.

The iPhone's keyboard can't be used here (iOS 6 draws nothing; iOS 10 draws an empty frame, its
keys come from a keyboard service that isn't running). So twice a second, while the main
thread's run loop waits, this asks UIKit for the key window's first responder. When that is
something that takes text (it answers insertText:, as UITextField and UITextView do), the
phone is told to show its keyboard (sink(True)), and hides it when that ends (sink(False)).

What the player types comes back through type_text / backspace / enter and is handed to the
responder the way the keyboard would: insertText:, deleteBackward, and for Return on a text
field its delegate's textFieldShouldReturn: and the Did End On Exit actions (a text view gets
a newline instead).

On the desktop PP_TYPE="seconds:text;seconds:<enter>;seconds:<back>" types on a timer (guest time).
"""
import os

from guestcall import GuestCalls
from sched import CLOCK

POLL = 0.5
EDITING_DID_END_ON_EXIT = 1 << 19
UTF8 = 0x08000100

STRINGS = ['UIApplication', 'sharedApplication', 'keyWindow', 'firstResponder',
           'respondsToSelector:', 'insertText:', 'deleteBackward', 'UITextField', 'isKindOfClass:',
           'delegate', 'textFieldShouldReturn:', 'sendActionsForControlEvents:', 'resignFirstResponder',
           'performSelectorOnMainThread:withObject:waitUntilDone:', 'self']


class TextInput:
    def __init__(self, emu):
        self.emu = emu
        self.calls = None
        self.sink = None            # sink(show): the phone's keyboard should show or hide
        self.showing = False
        self.responder = 0
        self.pending = []           # ('text', str) / ('back',) / ('enter',)
        self.due = 1.0
        self.script = []
        for part in filter(None, os.environ.get('PP_TYPE', '').split(';')):
            t, _, what = part.partition(':')
            self.script.append((float(t), what))

    def install(self, stubs):
        fn = self.emu.syms.fn
        need = ['_objc_getClass', '_sel_registerName', '_objc_msgSend', '_CFStringCreateWithBytes', '_CFRelease']
        if any(n not in fn for n in need):
            return
        self.fn = fn
        self.calls = GuestCalls(self.emu, stubs)
        self.page = self.emu.find_free(0x2000)
        self.emu.map(self.page, 0x2000)
        self.addr = {}
        at = self.page
        for s in STRINGS:
            self.emu.write(at, s.encode() + b'\0')
            self.addr[s] = at
            at += len(s) + 1
        self.text_buf = self.page + 0x1000      # the typed text, for CFStringCreateWithBytes
        self.sel = {}

    # ----- from the phone
    def type_text(self, text):
        if text:
            self.pending.append(('text', text))

    def backspace(self, count=1):
        for _ in range(max(1, int(count))):
            self.pending.append(('back',))

    def enter(self):
        self.pending.append(('enter',))

    # ----- the main loop
    def next_due(self):
        if self.calls is None or self.calls.busy():
            return None
        links = self.emu.displaylinks
        if links.saved is not None or not links.main_waiting():
            return None
        return CLOCK.now() if self.pending else self.due

    def deliver(self):
        while self.script and CLOCK.now() >= self.script[0][0]:
            what = self.script.pop(0)[1]
            {'<enter>': self.enter, '<back>': self.backspace}.get(what, lambda: self.type_text(what))()
        due = self.next_due()
        if due is None or CLOCK.now() < due:
            return
        if self.pending and self.responder:
            self.calls.start(self.apply(self.pending.pop(0)), 'typing')
        else:
            if not self.responder:
                self.pending.clear()        # typed with nothing to take it
            self.due = CLOCK.now() + POLL
            self.calls.start(self.poll(), 'looking for a text field')

    # ----- guest calls
    def send(self, obj, sel, *args):
        s = self.sel.get(sel)
        if s is None:
            s, _ = yield (self.fn['_sel_registerName'], [self.addr[sel]])
            self.sel[sel] = s
        r, _ = yield (self.fn['_objc_msgSend'], [obj, s, *args])
        return r

    def poll(self):
        cls, _ = yield (self.fn['_objc_getClass'], [self.addr['UIApplication']])
        app = (yield from self.send(cls, 'sharedApplication')) if cls else 0
        window = (yield from self.send(app, 'keyWindow')) if app else 0
        responder = (yield from self.send(window, 'firstResponder')) if window else 0
        if responder:
            sel = self.sel.get('insertText:')
            if sel is None:
                sel, _ = yield (self.fn['_sel_registerName'], [self.addr['insertText:']])
                self.sel['insertText:'] = sel
            takes = (yield from self.send(responder, 'respondsToSelector:', sel)) & 0xff
            if not takes:
                responder = 0
        self.responder = responder
        show = bool(responder)
        if show != self.showing:
            self.showing = show
            print(f'[keyboard] {"a text field is being edited: the phone keyboard shows" if show else "editing ended: the phone keyboard hides"}')
            if self.sink is not None:
                try:
                    self.sink(show)
                except Exception as e:
                    print(f'[keyboard] could not tell the phone: {e}')

    def apply(self, what):
        r = self.responder
        if what[0] == 'text':
            data = what[1].encode('utf-8')[:0xf00]
            self.emu.write(self.text_buf, data)
            s, _ = yield (self.fn['_CFStringCreateWithBytes'], [0, self.text_buf, len(data), UTF8, 0])
            if s:
                yield from self.send(r, 'insertText:', s)
                yield (self.fn['_CFRelease'], [s])
        elif what[0] == 'back':
            yield from self.send(r, 'deleteBackward')
        else:
            cls, _ = yield (self.fn['_objc_getClass'], [self.addr['UITextField']])
            field = cls and ((yield from self.send(r, 'isKindOfClass:', cls)) & 0xff)
            if field:
                # what the keyboard's Return does to a text field
                ok = 1
                delegate = yield from self.send(r, 'delegate')
                if delegate:
                    sel = self.sel.get('textFieldShouldReturn:')
                    if sel is None:
                        sel, _ = yield (self.fn['_sel_registerName'], [self.addr['textFieldShouldReturn:']])
                        self.sel['textFieldShouldReturn:'] = sel
                    if (yield from self.send(delegate, 'respondsToSelector:', sel)) & 0xff:
                        ok = (yield from self.send(delegate, 'textFieldShouldReturn:', r)) & 0xff
                if ok:
                    yield from self.send(r, 'sendActionsForControlEvents:', EDITING_DID_END_ON_EXIT)
                print(f'[keyboard] Return: delegate {delegate:#x}, {"accepted" if ok else "refused by the delegate"}')
            else:
                self.emu.write(self.text_buf, b'\n')
                s, _ = yield (self.fn['_CFStringCreateWithBytes'], [0, self.text_buf, 1, UTF8, 0])
                if s:
                    yield from self.send(r, 'insertText:', s)
                    yield (self.fn['_CFRelease'], [s])
        # a run loop source for the key, as a real keypress is: a game waiting in its own run loop
        # (runMode:beforeDate:) for the text to be finished only looks again when one fires
        sel_self = self.sel.get('self')
        if sel_self is None:
            sel_self, _ = yield (self.fn['_sel_registerName'], [self.addr['self']])
            self.sel['self'] = sel_self
        yield from self.send(r, 'performSelectorOnMainThread:withObject:waitUntilDone:', sel_self, 0, 0)
        self.due = CLOCK.now()          # look again soon: Return may have ended the editing
