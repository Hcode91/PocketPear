"""Guest threads and a cooperative scheduler.

Every guest thread is a saved Unicorn register context. The run loop restores one, runs it for
a time slice (an instruction count) or until it blocks in a system call, saves it, and picks the
next runnable thread. A blocking call marks the thread blocked with a wake condition and a
completion that writes the call's return registers once it can go on.
"""
import os
import time

EPOCH = 1384000000.0          # the guest's wall clock starts here (November 2013)


class Clock:
    """Guest time. Three modes (PP_CLOCK):

    virtual  each time slice advances it a little and an idle machine jumps straight to its next
             deadline, so a run is the same every time (desktop tests).
    paced    the same, except an idle jump never takes guest time ahead of real time: when the
             game would get ahead (a light game, done with its frame early) it waits for the
             clock on the wall. A game slower than real time is left alone and runs as in
             virtual mode, without skipping frames to catch up. The phone app uses this.
    real     follows the host clock (PP_REALTIME=1 also selects it)."""
    def __init__(self):
        mode = os.environ.get('PP_CLOCK', '').lower()
        if os.environ.get('PP_REALTIME'):
            mode = 'real'
        self.real = mode == 'real'
        self.paced = mode == 'paced'
        self.t = 0.0
        self.base = time.monotonic()
        self.sync = (0.0, self.base)           # paced: a guest time and the host time it was at

    def now(self):
        if self.real:
            return time.monotonic() - self.base
        return self.t

    def tick(self, dt):
        if not self.real:
            self.t += dt

    def wall(self):
        return EPOCH + self.now()

    # Moves the guest clock on to when: in real-time mode by sleeping, in paced mode no faster than
    # real time, otherwise straight away (a waiting game costs no wall time).
    def advance_to(self, when):
        if self.real:
            time.sleep(max(0, min(when - self.now(), 0.05)))
            return
        if not self.paced or when <= self.t:
            self.t = max(self.t, when)
            return
        g0, r0 = self.sync
        due = r0 + (when - g0)                 # the host time this guest time belongs at
        host = time.monotonic()
        if due <= host:
            # behind real time (or level with it): jump, and count from here, so a slow
            # stretch is never made up for afterwards by running fast
            self.t = when
            self.sync = (when, host)
            return
        # ahead of real time: wait, a little at a time so input and display stay responsive
        time.sleep(min(due - host, 0.02))
        self.t = max(self.t, min(when, g0 + (time.monotonic() - r0)))

    def keep_pace(self):
        """Paced: guest time that ran ahead of the wall clock without waiting (a game spinning
        on its own frame limiter, which yields but never sleeps) waits for it here."""
        if not self.paced:
            return
        g0, r0 = self.sync
        due = r0 + (self.t - g0)
        host = time.monotonic()
        if due > host + 0.002:
            time.sleep(min(due - host, 0.02))
        elif due < host - 0.1:
            self.sync = (self.t, host)        # behind: never made up for later

    def nudge(self):
        """Each time query moves virtual time on a little so loops reading it see it move."""
        if not self.real:
            self.t += 1e-6
            charge = getattr(self, 'charge', None)
            if charge is not None:
                charge()


CLOCK = Clock()


class Thread:
    _next = 1

    def __init__(self, ctx, name, port):
        self.tid = Thread._next
        Thread._next += 1
        self.ctx = ctx
        self.name = name
        self.port = port            # its Mach thread port name
        self.ready = None           # None when runnable, else a function -> bool
        self.deadline = None        # monotonic time at which a timed wait gives up
        self.complete = None        # called on wake: complete(timed_out)
        self.why = ''
        self.dead = False
        self.pthread = 0

    def __repr__(self):
        return f'<thread {self.tid} {self.name}{" blocked: " + self.why if self.ready else ""}>'


class Scheduler:
    def __init__(self, emu):
        self.emu = emu
        self.threads = []
        self.cur = None
        self.rr = 0

    def add(self, t):
        self.threads.append(t)

    def block(self, why, ready, complete, timeout=None):
        """Called from a system call handler: stop the current thread until ready() is true
        or the timeout (seconds) passes; complete(timed_out) then writes the return value."""
        t = self.cur
        t.ready, t.complete, t.why = ready, complete, why
        # A wait of more than a year is a wait for ever (CFRunLoop arms its timer for the
        # "distant future"); jumping the guest clock there would run it past 2038.
        if timeout is not None and timeout > 365 * 86400:
            timeout = None
        t.deadline = (CLOCK.now() + timeout) if timeout is not None else None
        self.emu.uc.emu_stop()

    # Whether thread t can run now: not dead or suspended, and either not waiting or its wait is
    # over.
    def runnable(self, t, now):
        if t.dead or getattr(t, 'suspended', 0):
            return False
        if t.ready is None:
            return True
        if t.ready():
            return 'ready'
        if t.deadline is not None and now >= t.deadline:
            return 'timeout'
        return False

    def pick(self):
        """The next thread to run (round robin), waking it if its wait is over. Sleeps when
        every thread waits on a deadline; returns None when nothing can ever run again."""
        while True:
            now = CLOCK.now()
            if any(t.dead for t in self.threads):   # finished threads leave the round
                cur = self.threads[self.rr % len(self.threads)] if self.threads else None
                self.threads = [t for t in self.threads if not t.dead]
                self.ended = getattr(self, 'ended', 0) + 1
                self.rr = self.threads.index(cur) if cur in self.threads else 0
            n = len(self.threads)
            for i in range(n):
                t = self.threads[(self.rr + i) % n]
                state = self.runnable(t, now)
                if state:
                    self.rr = (self.rr + i + 1) % n
                    return t, state
            deadlines = [t.deadline for t in self.threads if not t.dead and t.ready and t.deadline is not None]
            ext = self.emu.next_external() if hasattr(self.emu, 'displaylinks') else None
            if ext is not None and (not deadlines or ext <= min(deadlines)):
                CLOCK.advance_to(ext)          # a display link tick or a touch is next
                return None, 'external'
            if not deadlines:
                return None, None
            if os.environ.get('PP_LONGWAIT') and min(deadlines) - now > 600:
                for t in self.threads:
                    if t.deadline == min(deadlines):
                        print(f'[sched] clock jumps {min(deadlines) - now:.0f}s for thread {t.tid}: {t.why}')
            CLOCK.advance_to(min(deadlines))

    def wake_state(self, t, state):
        """Restore t's registers and finish the call it was blocked in."""
        self.emu.uc.context_restore(t.ctx)
        if t.ready is not None:
            complete = t.complete
            t.ready = t.complete = t.deadline = None
            t.why = ''
            if complete:
                complete(state == 'timeout')
