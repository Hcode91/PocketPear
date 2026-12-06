"""The User-Agent header on a UIWebView's requests, for iOS 10 firmware.

A common way for an app to learn the browser's user agent is to load a page into a UIWebView it
never shows and read the "User-Agent" header of the request its delegate is asked about in
webView:shouldStartLoadWithRequest:navigationType:, refusing the load. On a device WebKit has
added that header by then. Here WebKit's frame loader finds no user agent for the frame and the
request reaches the delegate without one, so such an app waits for ever (Wipeout's
WebViewUserAgent spins the run loop until it has one).

-[UIWebView webView:decidePolicyForNavigationAction:request:frame:decisionListener:] is pointed
at a stand-in that gives the request the WebView's own user agent when it has none, then calls
the original. It is set up from frontboard.py with the other method changes, on the main thread.
"""
import struct

from unicorn.arm_const import *

from guestcall import InlineCalls

SELECTOR = 'webView:decidePolicyForNavigationAction:request:frame:decisionListener:'


class WebAgent:
    def __init__(self, emu):
        self.emu = emu
        self.uc = emu.uc
        self.original = 0
        self.calls = None

    def install(self, stubs, fn):
        self.fn = fn
        if any(n not in fn for n in ('_objc_msgSend', '_sel_registerName', '_CFStringCreateWithCString')):
            return
        self.calls = InlineCalls(self.emu, stubs)
        page = self.emu.find_free(0x1000)
        self.emu.map(page, 0x1000)
        self.stub = page
        stubs.replace(page, self.decide, False)
        self.emu.write(page + 0x40, b'User-Agent\0valueForHTTPHeaderField:\0URL\0userAgentForURL:\0'
                                    b'setValue:forHTTPHeaderField:\0')
        self.s = {'hdr': page + 0x40, 'get': page + 0x4b, 'URL': page + 0x64, 'ua': page + 0x68,
                  'set': page + 0x79}

    # Called from frontboard.py's guest calls: the method's implementation becomes the stand-in.
    def swizzle(self, msg_cls, sel):
        if self.calls is None:
            return
        cls = yield from msg_cls('UIWebView')
        s = yield from sel(SELECTOR)
        m, _ = yield (self.fn['_class_getInstanceMethod'], [cls, s])
        if not m:
            return
        self.original, _ = yield (self.fn['_method_setImplementation'], [m, self.stub])
        print('[webagent] UIWebView navigation requests get a User-Agent')

    def decide(self):
        args = [self.uc.reg_read(UC_ARM_REG_R0 + i) for i in range(4)]
        sp = self.uc.reg_read(UC_ARM_REG_SP)
        args += list(struct.unpack('<3I', self.emu.read(sp, 12)))
        self.calls.run(self.add_agent(args))

    def add_agent(self, args):
        send, sel = self.fn['_objc_msgSend'], self.fn['_sel_registerName']
        _self, _cmd, webview, _action, request, _frame, _listener = args
        if request and webview and self.original:
            hdr, _ = yield (self.fn['_CFStringCreateWithCString'], [0, self.s['hdr'], 0x08000100])
            get, _ = yield (sel, [self.s['get']])
            have, _ = yield (send, [request, get, hdr])
            if not have:
                url_sel, _ = yield (sel, [self.s['URL']])
                url, _ = yield (send, [request, url_sel])
                ua_sel, _ = yield (sel, [self.s['ua']])
                ua, _ = yield (send, [webview, ua_sel, url])
                if ua:
                    set_sel, _ = yield (sel, [self.s['set']])
                    yield (send, [request, set_sel, ua, hdr])
        r, _ = yield (self.original, args)
        return r
