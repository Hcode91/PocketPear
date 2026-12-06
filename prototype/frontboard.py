"""FrontBoard, for iOS 9 and 10 firmware: the app's main scene, made inside the app.

From iOS 9 an app does not get its window from SpringBoard directly. UIApplicationMain makes an
FBSUIApplicationWorkspace, which connects to FrontBoard (com.apple.frontboard.workspace inside
SpringBoard), and then waits: FrontBoard decides the app should be on screen and sends a "create
scene" event describing it (the display, its frame, orientation, foreground). Only then does
UIKit run -[UIApplication _runWithMainScene:...], which calls the app delegate's launch
methods.

There is no SpringBoard here. The workspace service is a port that takes the client's messages
and never answers (services/bks.py); the create-scene event is built here with the frameworks'
own classes, on the main thread while its run loop waits, and handed to the workspace exactly
as its client would hand over one that arrived from FrontBoard:

    [workspace client:[workspace _client] handleCreateScene:event withCompletion:nil]

Once UIKit has the scene, FrontBoard's launch transaction ends (workspaceDidEndTransaction:),
which runs what UIKit queued on the scene's activation: _runWithMainScene and the app
delegate's launch.

A few things UIKit asks other daemons for at that point are answered here too: the app's
bundle for UserNotifications (LaunchServices) and its notification permissions
(usernotificationsd).
"""
import struct

from unicorn import UC_HOOK_CODE
from unicorn.arm_const import *

from guestcall import GuestCalls, fbits


class FrontBoard:
    def __init__(self, emu):
        self.emu = emu
        self.uc = emu.uc
        self.workspace = None
        self.stage = 0      # 0: no scene yet, 1: scene handed over, 2: app running with it
        self.tries = 0
        self.next_try = 0.0
        self.calls = None

    def install(self, stubs):
        names = {}
        for n, a in zip(self.emu.syms.names, self.emu.syms.addrs):
            names.setdefault(n, a)
        self.fn = {n.split(' (')[0]: a for n, a in names.items() if ' (' in n}
        a = names.get('-[FBSWorkspace setDelegate:] (FrontBoardServices)')
        need = ['_objc_getClass', '_sel_registerName', '_objc_msgSend', '_CFStringCreateWithCString']
        if a is None or any(n not in self.fn for n in need):
            return
        self.uc.hook_add(UC_HOOK_CODE, self.on_set_delegate, begin=a & ~1, end=a & ~1)
        # The app's notification permissions come from usernotificationsd, which is not here;
        # UIKit waits for its answer for ever. None are granted.
        for m in ('_userNotificationTypes', '_userNotificationCategories'):
            t = names.get(f'-[UIApplication {m}] (UIKit)')
            if t is not None:
                stubs.replace(t & ~1, lambda: self.uc.reg_write(UC_ARM_REG_R0, 0), t in self.emu.syms.thumb)
        self.calls = GuestCalls(self.emu, stubs)
        if self.emu.ios >= 10:
            from webagent import WebAgent
            self.emu.webagent = WebAgent(self.emu)
            self.emu.webagent.install(stubs, self.fn)
        page = self.emu.find_free(0x1000)
        self.emu.map(page, 0x1000)
        self.strings, self.strings_end = page + 0x40, page + 0x1000
        self.cache = {}
        # a global block that does nothing, for completion handlers that are always called:
        # bx lr (ARM), its descriptor, then the block itself
        glob = names.get('__NSConcreteGlobalBlock (libsystem_blocks.dylib)')
        self.emu.write(page, struct.pack('<I', 0xE12FFF1E))
        self.emu.write(page + 8, struct.pack('<II', 0, 20))
        self.emu.write(page + 16, struct.pack('<IiiII', glob or 0, 0x50000000, 0, page, page + 8))
        self.noop_block = page + 16

    def on_set_delegate(self, uc, address, size, data):
        ws, delegate = uc.reg_read(UC_ARM_REG_R0), uc.reg_read(UC_ARM_REG_R2)
        if delegate:
            self.workspace = ws
            print(f'[frontboard] workspace {ws:#x}, delegate {delegate:#x}')

    # ---------------------------------------------------------------- scheduling
    # The main thread is free only when its run loop waits: CFRunLoop receives on a port set.
    # A wait on a single port is a synchronous call (an XPC reply) and must not be borrowed.
    def launch_orientation(self):
        """The orientation the scene starts in, as SpringBoard picks it: Info.plist's
        UIInterfaceOrientation, else the first supported one when portrait is not supported.
        Landscape right is preferred among the two landscapes, as the touch mapping assumes."""
        values = {'UIInterfaceOrientationPortrait': 1, 'UIInterfaceOrientationPortraitUpsideDown': 2,
                  'UIInterfaceOrientationLandscapeRight': 3, 'UIInterfaceOrientationLandscapeLeft': 4}
        info = getattr(self.emu, 'info', {}) or {}
        o = values.get(str(info.get('UIInterfaceOrientation', '')))
        if o:
            return o
        supported = [values[v] for v in info.get('UISupportedInterfaceOrientations') or [] if v in values]
        if not supported or 1 in supported:
            return 1
        return 3 if 3 in supported else supported[0]

    def main_waiting(self):
        main = self.emu.sched.threads[0]
        if main.dead or main.ready is None or not main.why.startswith('mach_msg receive on '):
            return False
        try:
            port = int(main.why.rsplit(' ', 1)[1], 16)
        except ValueError:
            return False
        return self.emu.kernel.pr.kind(port) == 'set'

    def next_due(self):
        if self.calls is None or self.stage >= 2 or self.workspace is None or self.calls.busy():
            return None
        if not self.main_waiting():
            return None
        return self.next_try     # stage 1 asks again only after the run loop had time to turn

    def deliver(self):
        from sched import CLOCK
        due = self.next_due()
        if due is None or due > CLOCK.now() or self.emu.displaylinks.saved is not None:
            return
        self.next_try = CLOCK.now() + 0.05
        if getattr(self.emu.ui, 'calls', None) is not None and self.emu.ui.calls.busy():
            return
        if self.stage == 0:
            self.stage = 1
            print('[frontboard] creating the main scene')
            self.calls.start(self.create_scene(), 'creating the main scene')
        else:
            self.calls.start(self.run_main(), 'running the app with its scene')

    # ---------------------------------------------------------------- guest calls
    def cstring(self, s):
        if s in self.cache:
            return self.cache[s]
        b = s.encode() + b'\0'
        a = self.strings
        self.emu.write(a, b)
        self.strings += (len(b) + 3) & ~3
        self.cache[s] = a
        return a

    def create_scene(self):
        send = self.fn['_objc_msgSend']

        def sel(name):
            r, _ = yield (self.fn['_sel_registerName'], [self.cstring(name)])
            return r

        def cls(name):
            r, _ = yield (self.fn['_objc_getClass'], [self.cstring(name)])
            return r

        def msg(obj, name, *args):
            s = yield from sel(name)
            r, _ = yield (send, [obj, s] + list(args))
            return r

        pw, ph = getattr(self.emu, 'screen_points', (320, 568))

        # +[NSBundle un_applicationBundle] (UserNotifications) finds the app's bundle through
        # LaunchServices' daemon, which is not here, and UNUserNotificationCenter asserts on the
        # nil it then gets. For an app it is the main bundle, so it is answered by mainBundle.
        bundle = yield from cls('NSBundle')
        m, _ = yield (self.fn['_class_getClassMethod'], [bundle, (yield from sel('un_applicationBundle'))])
        main, _ = yield (self.fn['_class_getClassMethod'], [bundle, (yield from sel('mainBundle'))])
        if m and main:
            imp, _ = yield (self.fn['_method_getImplementation'], [main])
            yield (self.fn['_method_setImplementation'], [m, imp])
            print('[frontboard] un_applicationBundle answered by mainBundle')

        agent = getattr(self.emu, 'webagent', None)
        if agent is not None:
            yield from agent.swizzle(cls, sel)

        spec = yield from msg((yield from cls('UIApplicationSceneSpecification')), 'specification')
        settings = yield from msg((yield from msg((yield from cls('UIMutableApplicationSceneSettings')), 'alloc')), 'init')
        # setFrame: takes a CGRect by value: x, y in r2, r3 and width, height on the stack
        yield from msg(settings, 'setFrame:', fbits(0.0), fbits(0.0), fbits(float(pw)), fbits(float(ph)))
        yield from msg(settings, 'setInterfaceOrientation:', self.launch_orientation())
        yield from msg(settings, 'setLevel:', fbits(1.0))
        yield from msg(settings, 'setBackgrounded:', 0)
        ca = yield from msg((yield from cls('CADisplay')), 'mainDisplay')
        display = yield from msg((yield from msg((yield from cls('FBSDisplay')), 'alloc')), 'initWithCADisplay:isMainDisplay:', ca, 1)
        diff = yield from msg((yield from cls('FBSSceneSettingsDiff')), 'diffFromSettings:toSettings:', 0, settings)
        client = yield from msg((yield from msg((yield from cls('UIMutableApplicationSceneClientSettings')), 'alloc')), 'init')
        cdiff = yield from msg((yield from cls('FBSSceneClientSettingsDiff')), 'diffFromSettings:toSettings:', 0, client)
        context = yield from msg((yield from cls('UIApplicationSceneTransitionContext')), 'transitionContext')
        # lifecycle action 1, a launch: this is what makes UIKit run the app with the scene
        yield from msg(context, '_setLifecycleActionType:', 1)
        ident, _ = yield (self.fn['_CFStringCreateWithCString'], [0, self.cstring('pocketpear-main-scene'), 0x08000100])

        event = yield from msg((yield from msg((yield from cls('FBSWorkspaceCreateSceneEvent')), 'alloc')), 'init')
        yield from msg(event, 'setSceneID:', ident)
        yield from msg(event, 'setSpecification:', spec)
        yield from msg(event, 'setDisplay:', display)
        yield from msg(event, 'setSettingsDiff:', diff)
        yield from msg(event, 'setClientSettingsDiff:', cdiff)
        yield from msg(event, 'setTransitionContext:', context)
        client_obj = yield from msg(self.workspace, '_client')
        print(f'[frontboard] scene event {event:#x} (display {display:#x}, client {client_obj:#x})')
        # FrontBoard launches the process first (UIKit answers with what it supports), then
        # gives it its scene.
        yield from msg(self.workspace, 'client:handleLaunch:withCompletion:', client_obj, 0, self.noop_block)
        yield from msg(self.workspace, 'client:handleCreateScene:withCompletion:', client_obj, event, self.noop_block)
        print('[frontboard] main scene handed to the workspace')
        self.ident = ident

    # The workspace makes the scene on its own queue, a run loop source on the main thread, so
    # it exists only once the run loop has turned. Then the app runs with it: on a phone
    # FrontBoard's activation answer makes UIKit call _runWithMainScene, and nothing here
    # sends that answer.
    def run_main(self):
        send = self.fn['_objc_msgSend']

        def msg(obj, name, *args):
            s, _ = yield (self.fn['_sel_registerName'], [self.cstring(name)])
            r, _ = yield (send, [obj, s] + list(args))
            return r

        c, _ = yield (self.fn['_objc_getClass'], [self.cstring('UIApplication')])
        app = yield from msg(c, 'sharedApplication')
        if (yield from msg(app, '_hasCalledRunWithMainScene')) & 0xff:
            self.stage = 2
            return
        scene = yield from msg(app, '_mainScene')
        if not scene:
            scene = yield from msg(self.workspace, 'sceneWithIdentifier:', self.ident)
            if self.tries == 0 or scene:
                print(f'[frontboard] UIKit has no main scene; the workspace has {scene:#x}')
        if not scene:
            self.tries += 1
            if self.tries > 200:
                print('[frontboard] the main scene never appeared')
                self.stage = 2
            return
        self.stage = 2
        # FrontBoard ends its launch transaction, and UIKit runs what it queued on the scene's
        # activation: the app delegate's launch, through _runWithMainScene.
        print(f'[frontboard] ending the launch transaction (scene {scene:#x})')
        yield from msg(app, 'workspaceDidEndTransaction:', self.workspace)
        hc = yield from msg(app, '_hasCalledRunWithMainScene')
        print(f'[frontboard] launch transaction ended (app running with its scene: {hc & 0xff})')
        # -[UIApplication _run] spins its initialisation run loop mode, returning after each
        # handled source, until this has happened; it was not a source, so stop that run loop
        # once to let it see that and go on to the main mode.
        loop, _ = yield (self.fn['_CFRunLoopGetMain'], [])
        yield (self.fn['_CFRunLoopStop'], [loop])
