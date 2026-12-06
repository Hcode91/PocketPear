"""System answers that never change while an app runs, computed once and then given straight back.

-[UIDevice systemVersion] asks MobileGestalt, which on this system reads and parses
SystemVersion.plist from disk on every call (open, stat, read, a property list parse). On a
device that is cheap enough; Bioshock asks from its renderer for every draw
(IsIOSVersionGreaterOrEqualTo8), several hundred times a second, which cost more than the draws.
The first call asks MobileGestalt as UIKit would; the string is retained and returned from then
on. PP_NO_FIXED_ANSWERS=1 turns it off.

-[UIDevice identifierForVendor] asks installd for the vendor's ID, which is not here, so it
answers nil, and iOS 10's -[UIDevice uniqueIdentifier] (built from it) is nil too: 1 vs 100
puts the UDID in a URL with stringByReplacingOccurrencesOfString:withString: and dies on the
nil. It answers a fixed NSUUID made from the app's bundle ID instead, the same every run.
"""
import uuid
from unicorn.arm_const import *

from guestcall import InlineCalls


class FixedAnswers:
    def __init__(self, emu):
        self.emu = emu
        self.uc = emu.uc
        self.version = None
        self.vendor_id = None

    # Replaces -[UIDevice systemVersion] when the functions it needs are present.
    def install(self, stubs):
        names = self.emu.syms
        self.fn = self.emu.syms.fn
        method = names.get('-[UIDevice systemVersion] (UIKit)')
        need = ['_sel_registerName', '_objc_msgSend', '_CFStringCreateWithCString']
        if method is None or any(n not in self.fn for n in need):
            return
        self.calls = InlineCalls(self.emu, stubs)
        page = self.emu.find_free(0x1000)
        self.emu.map(page, 0x1000)
        self.emu.write(page, b'deviceInfoForKey:\0ProductVersion\0retain\0')
        self.str = {'deviceInfoForKey:': page, 'ProductVersion': page + 18, 'retain': page + 33}
        stubs.replace(method, self.system_version, method in self.emu.syms.thumb)
        vendor = names.get('-[UIDevice identifierForVendor] (UIKit)')
        if vendor is not None and '_objc_getClass' in self.fn:
            bundle = str((getattr(self.emu, 'info', {}) or {}).get('CFBundleIdentifier', 'app'))
            text = str(uuid.uuid5(uuid.NAMESPACE_DNS, 'pocketpear.' + bundle)).upper().encode()
            self.emu.write(page + 0x100, b'NSUUID\0alloc\0initWithUUIDString:\0' + text + b'\0')
            self.str.update({'NSUUID': page + 0x100, 'alloc': page + 0x107, 'initWithUUIDString:': page + 0x10d,
                             'uuid': page + 0x121})
            stubs.replace(vendor, self.identifier_for_vendor, vendor in self.emu.syms.thumb)

    def system_version(self):
        if self.version is not None:
            self.uc.reg_write(UC_ARM_REG_R0, self.version)
            return
        me = self.uc.reg_read(UC_ARM_REG_R0)
        self.calls.run(self.ask(me))

    # Asks MobileGestalt for ProductVersion once, as UIKit would, and keeps the string (retained)
    # for every later call.
    def ask(self, me):
        send = self.fn['_objc_msgSend']
        if getattr(self.emu, 'ios', 6) >= 10 and '_MGCopyAnswer' in self.fn:
            # iOS 10's UIDevice has no deviceInfoForKey:; ask MobileGestalt directly
            # (MGCopyAnswer returns a retained string).
            key, _ = yield (self.fn['_CFStringCreateWithCString'], [0, self.str['ProductVersion'], 0x08000100])
            v, _ = yield (self.fn['_MGCopyAnswer'], [key])
            if v:
                self.version = v
            return v
        sel, _ = yield (self.fn['_sel_registerName'], [self.str['deviceInfoForKey:']])
        key, _ = yield (self.fn['_CFStringCreateWithCString'], [0, self.str['ProductVersion'], 0x08000100])
        v, _ = yield (send, [me, sel, key])
        if v:
            retain, _ = yield (self.fn['_sel_registerName'], [self.str['retain']])
            yield (send, [v, retain])
            self.version = v
        return v

    def identifier_for_vendor(self):
        if self.vendor_id is not None:
            self.uc.reg_write(UC_ARM_REG_R0, self.vendor_id)
            return
        self.calls.run(self.make_vendor_id())

    # [[NSUUID alloc] initWithUUIDString:...], made once and kept for every later call.
    def make_vendor_id(self):
        send = self.fn['_objc_msgSend']
        cls, _ = yield (self.fn['_objc_getClass'], [self.str['NSUUID']])
        alloc, _ = yield (self.fn['_sel_registerName'], [self.str['alloc']])
        init, _ = yield (self.fn['_sel_registerName'], [self.str['initWithUUIDString:']])
        text, _ = yield (self.fn['_CFStringCreateWithCString'], [0, self.str['uuid'], 0x08000100])
        obj, _ = yield (send, [cls, alloc])
        obj, _ = yield (send, [obj, init, text]) if obj else (0, 0)
        if obj:
            self.vendor_id = obj
        return obj
