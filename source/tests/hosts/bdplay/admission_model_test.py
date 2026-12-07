#!/usr/bin/env python3
"""admission_model_test: the bdplay controller's waiting records as an exhaustive model (hosts/bdplay/controller.c with
Helper's modules). Pure Python, no build, no device. Run by tests/run_tests.py (job
admission_model_test).

What it covers, honestly: it executes a model, not the C code. The model is built from the controller's seam inventory at
the code's own granularity: a controller step is atomic only between interleaving points (a blocking call, a separate
read of the life record); E1, a new Open, the Open hook's deadline, the clock, io, the engines, TEXT and engage act at
each of them. Every way a waiting record ends, forward or terminal, must be decided at one moment against its playback and
its due, with nothing blocking between the decision and its effect; a playback's end settles its records once, through
K5 only; parts held elsewhere (a late sync save's unit, a row edit for a file still read) live and die with their
request. The proposed policy (every flag on) is the fixed controller's; the code before the fixes ("today") must show
exactly its known gaps; each mutant (one rule removed) is caught by the invariant it targets; a refuse-everything policy
misses its goals. The C code's agreement is tests/hosts/bdplay/admission_test.c's business (one case per rule, each with its
mutant). Every run is explored breadth first and bounded: a run that reaches MAX_STATES is cut and fails, never passes.

Invariants: END (an effect for a playback not live then), DL (an effect or an applied receipt at or after its true due),
K5 (a receipt of a controller- or engine-authority record after E1 given by anything but K5), DUP (a second settlement
path), TWICE, TRUTH (a receipt the authority's effect contradicts), FORCED (TEXT keeps an encoding its choice did not
apply), LOST (the sync save's unit never reaches engage), OVERWRITE (an older unit overwrites a newer one at engage),
SILENT (a row edit neither recorded nor logged), STUCK (a child's fallback not taken), ONE (no receipt in the horizon).
"""
import sys
from collections import deque
from dataclasses import dataclass, replace

MAX_STATES = 500000   # per run; the largest (COMMIT, with A1 and A1b) needs about 435 000
T = 5          # horizon (clock ticks)
INF = 99       # a due fabricated from a failed clock read (ctl_child :420, ctl_open :2806): never late in practice
DISC = {1: 'A', 2: 'B', 3: 'C'}


@dataclass(frozen=True)
class R:
    ph: str = 'idle'
    gen: int = 0
    due: int = 0      # the due the code compares (INF: fabricated)
    tdue: int = 0     # the true due
    pdue: int = 0     # parent's / job's due as the code compares it
    tpdue: int = 0    # its true value
    cdue: int = 0     # NATURAL: the decided candidate's due (code); LOOKUP: unused
    tcdue: int = 0
    rv: tuple = ()    # receipts given
    rem: str = ''     # remote evidence waiting to be read
    a: str = ''       # kind scratch (TEXT state, commit sub-state, ...)
    b: str = ''
    n: int = 0


@dataclass(frozen=True)
class S:
    t: int = 0
    lg: int = 1
    ls: str = 'A'     # A: OPENING/ACTIVE (live), E: ENDING, I: IDLE
    cg: int = 1       # bd.gen
    cd: int = 0       # bd.gen_done
    job: str = 'none'
    cf: int = 0       # the binding's clock read fails (ctl_open :2806, ctl_child :420)
    r: tuple = ()
    x: tuple = ()     # kind state (SUBMEM slots, row edit)


def live(s, g):
    return g != 0 and s.ls == 'A' and s.lg == g


def put(s, i, r):
    rs = list(s.r); rs[i] = r
    return replace(s, r=tuple(rs))


def fwd(s, g, tdue, v):
    """a forward effect for playback g, due tdue (None: untimed)"""
    if not live(s, g):
        v.append('END')
    if tdue is not None and s.t >= tdue:
        v.append('DL')


def settle(s, i, val, v, k5=False, engage=False, applied=False):
    r = s.r[i]
    if not engage and not k5 and not live(s, r.gen):
        v.append('K5')
    if r.rv:
        v.append('TWICE')
    if applied and s.t >= r.tdue:
        v.append('DL')
    return put(s, i, replace(r, rv=r.rv + (val,)))


def end(s, i, val, v, **kw):
    """the record's terminal receipt, and the record ends"""
    ns = settle(s, i, val, v, **kw)
    return put(ns, i, replace(ns.r[i], ph='done'))


class Kind:
    NAME = ''
    ENVS = ('E1',)
    MAXGEN = 1
    MID = frozenset()
    FLAGS = ()
    GOALS = set()

    def __init__(self, p):
        self.p = p

    def f(self, k):
        return self.p.get(k, False)

    def inits(self):
        return [S(r=(R(),))]

    def busy(self, s):
        return any(r.ph in self.MID for r in s.r)

    def env(self, s, add):
        if s.t < T:
            add('TICK', replace(s, t=s.t + 1))
        if 'E1' in self.ENVS and s.ls == 'A':
            add('E1', replace(s, ls='E', job='invalid' if s.job in ('posted', 'claimed') else s.job))
        if 'E3' in self.ENVS and s.ls == 'E':
            add('E3', replace(s, ls='I'))
        if 'OPEN' in self.ENVS and s.ls == 'I' and s.lg < self.MAXGEN:
            add('OPEN', replace(s, lg=s.lg + 1, ls='A'))

    def life(self, s, add):                       # ctl_life :2884 (K5 ctl_settle :2763, adopt :2779)
        if self.busy(s):
            return
        settle_ = s.cg and not s.cd and not live(s, s.cg)
        adopt = s.ls == 'A' and s.lg != s.cg
        if not (settle_ or adopt):
            return
        v, g = [], []
        ns = s
        if settle_:
            ns = self.k5(replace(ns, cd=1), s.cg, v, g)
        if ns.ls == 'A' and ns.lg != ns.cg:
            ns = self.adopt(replace(ns, cg=ns.lg, cd=0))
        add('LIFE', ns, v, g)

    def k5(self, s, g, v, goals):
        return s

    def adopt(self, s):
        return s

    def remote(self, s, add):
        pass

    def ctl(self, s, add):
        pass

    def final(self, s):
        v = []
        for r in s.r:
            if r.gen and r.ph not in ('idle', 'queued', 'refused') and self.deferred(r) and not r.rv and r.tdue <= T:
                v.append('ONE')
        return v

    def deferred(self, r):
        return False


# ---- LINE: EDIT_LINE (sync_line_ask :1346, sync_line_poll :1374, line_apply :1361; K5 line_end :2767) -------------
class LINE(Kind):
    NAME = 'LINE'
    FLAGS = ('decide_first', 'ended_before_late')
    GOALS = {'applied', 'late', 'aborted', 'changed'}

    def deferred(self, r):
        return True

    def remote(self, s, add):
        r = s.r[0]
        if r.ph == 'asked' and not r.rem:
            add('ANS_OK', put(s, 0, replace(r, rem='ok')))       # the engine's answer, identity as asked
            add('ANS_BAD', put(s, 0, replace(r, rem='bad')))     # D, the edit, the file or the session moved (:1384-1386)
        if r.ph == 'asked' and not r.a:
            add('ENG_CHG', put(s, 0, replace(r, a='chg')))       # another engine bound (:1377 same == 0)

    def ctl(self, s, add):
        r, p = s.r[0], self.p
        if r.ph == 'idle':
            add('REQ', put(s, 0, replace(r, ph='queued')))
            return
        if r.ph == 'queued':                                     # ctl_admit :2343 (one life view, the clock)
            if p.get('refuse_all') or s.cd or not live(s, s.cg):
                add('HANDLE', put(s, 0, replace(r, ph='refused')))
            else:
                add('HANDLE', put(s, 0, replace(r, ph='asked', gen=s.cg, due=s.t + 2, tdue=s.t + 2)))
            return
        if r.ph != 'asked':
            return
        lv, late = live(s, r.gen), s.t >= r.due
        v, g = [], []
        if not self.f('decide_first'):                           # today: :1379-1387 settle before any check
            if not r.rem:
                if r.a == 'chg' or late:
                    add('POLL', end(s, 0, 'STALE', v), v, ['late' if late else 'changed'])
                return
            if r.rem == 'bad':
                add('POLL', end(s, 0, 'STALE', v), v, ['changed'])
                return
            if not lv:                                           # line_apply :1362 ENDED: K5's
                return
            if late:
                add('POLL', put(s, 0, replace(settle(s, 0, 'STALE', v).r[0], ph='done')), v, ['late'])
                return
            fwd(s, r.gen, r.tdue, v)
            add('POLL', put(s, 0, replace(settle(s, 0, 'APPLIED', v, applied=True).r[0], ph='done')), v, ['applied'])
            return
        # proposed: one ctl_check first (ENDED before LATE), then the branch on what was read
        if self.f('ended_before_late'):
            if not lv:
                return
            if late:
                add('POLL', put(s, 0, replace(settle(s, 0, 'STALE', v).r[0], ph='done')), v, ['late'])
                return
        else:                                                    # mutant: LATE decided before ENDED
            if late:
                add('POLL', put(s, 0, replace(settle(s, 0, 'STALE', v).r[0], ph='done')), v, ['late'])
                return
            if not lv:
                return
        if not r.rem:
            if r.a == 'chg':
                add('POLL', put(s, 0, replace(settle(s, 0, 'STALE', v).r[0], ph='done')), v, ['changed'])
            return
        if r.rem == 'bad':
            add('POLL', put(s, 0, replace(settle(s, 0, 'STALE', v).r[0], ph='done')), v, ['changed'])
            return
        fwd(s, r.gen, r.tdue, v)
        add('POLL', put(s, 0, replace(settle(s, 0, 'APPLIED', v, applied=True).r[0], ph='done')), v, ['applied'])

    def k5(self, s, g, v, goals):
        r = s.r[0]
        if r.ph == 'asked' and r.gen == g:
            goals.append('aborted')
            s = put(s, 0, replace(settle(s, 0, 'ABORTED', v, k5=True).r[0], ph='done'))
        return s


# ---- ENC: SET_ENCODING (encoding_request :2110, encoding_tick :2129, enc_supersede :2101; TEXT text_mode.h
#      ub_text_parse :1115, ub_text_choice_done_locked :1486; forced :1144, :1180) ------------------------------------
class ENC(Kind):
    NAME = 'ENC'
    FLAGS = ('decide_first', 'forced_on_applied')
    GOALS = {'applied', 'refused', 'stale', 'aborted'}
    OUT = {'A': 'APPLIED', 'R': 'REFUSED', 'G': 'STALE'}

    def deferred(self, r):
        return True

    def inits(self):
        return [S(r=(R(a='P', b='old'),))]

    def remote(self, s, add):                                    # TEXT's thread, under its control lock
        r = s.r[0]
        if r.ph != 'pend':
            return
        if r.a == 'P':
            for res in ('A', 'R'):
                b = r.b if self.f('forced_on_applied') else 'new'    # today :1180 forced = po.encoding before completion
                add('PARSE' + res, put(s, 0, replace(r, a='p' + res, b=b)))
        if r.a in ('pA', 'pR'):                                  # done_locked: the one liveness read (pub_live_gen)
            out = r.a[1] if live(s, r.gen) else 'G'
            inst = int(out == 'A')
            b = 'new' if (out == 'A' or r.b == 'new') else r.b
            add('DONE', put(s, 0, replace(r, a=out, n=inst, b=b)))

    def charcode(self, s, add):                                  # a later unticketed reparse (:1579-1580) uses forced
        r = s.r[0]
        if r.a in ('A', 'R', 'G') and r.b == 'new' and not r.n and r.ph in ('pend', 'done'):
            add('CHARCODE', s, ['FORCED'])

    def ctl(self, s, add):
        r, p = s.r[0], self.p
        self.charcode(s, add)
        if r.ph == 'idle':
            add('REQ', put(s, 0, replace(r, ph='queued')))
            return
        if r.ph == 'queued':
            if p.get('refuse_all') or s.cd or not live(s, s.cg):
                add('HANDLE', put(s, 0, replace(r, ph='refused')))
            else:
                add('HANDLE', put(s, 0, replace(r, ph='pend', gen=s.cg, due=s.t + 2, tdue=s.t + 2)))
            return
        if r.ph != 'pend':
            return
        if self.f('decide_first') and not live(s, r.gen):        # proposed: ENDED is K5's (enc_supersede)
            return
        o = r.a if r.a in ('A', 'R', 'G') else 'P'
        a = r.a
        if o == 'P':
            if s.t < r.due:
                return
            a = 'G'                                              # :2137 choice_cancel: nothing installs; then the truth
            o = 'G'
        v = []
        ns = put(s, 0, replace(r, a=a))
        ns = settle(ns, 0, self.OUT[o], v)
        if (o == 'A') != bool(r.n):
            v.append('TRUTH')
        add('ENCT', put(ns, 0, replace(ns.r[0], ph='done')), v,
            ['applied' if o == 'A' else 'refused' if o == 'R' else 'stale'])

    def k5(self, s, g, v, goals):
        r = s.r[0]
        if r.ph == 'pend' and r.gen == g:
            a = r.a if r.a in ('A', 'R', 'G') else 'G'
            val = {'A': 'APPLIED', 'R': 'REFUSED', 'G': 'ABORTED'}[a]
            goals.append('aborted' if a == 'G' else 'applied' if a == 'A' else 'refused')
            if (a == 'A') != bool(r.n):
                v.append('TRUTH')
            s = put(s, 0, replace(settle(s, 0, val, v, k5=True).r[0], ph='done', a=a))
        return s


# ---- START: SELECT's candidate (engine_select :1972, probe_results :1882, cand_start :1849 -> start_engine :1613,
#      cand_tick :1993, cand_commit :1720, cand_end :1781, cand_drop :1701) -----------------------------------------
class START(Kind):
    NAME = 'START'
    MID = frozenset({'b5', 'stop', 'start', 'commitlog', 'endlog'})
    FLAGS = ('post_checked', 'publish_checked', 'settle_before_log')
    GOALS = {'applied', 'timeout', 'refused', 'aborted'}

    def deferred(self, r):
        return True

    def remote(self, s, add):
        r = s.r[0]
        if r.ph == 'probing' and not r.rem:
            add('PASS', put(s, 0, replace(r, rem='pass')))       # io: the probe passed
            add('FAIL', put(s, 0, replace(r, rem='fail')))       # io: rc != 0
        if r.ph == 'loading' and not r.rem:
            add('READY', put(s, 0, replace(r, rem='ready')))     # the engine read the file
            add('EFAIL', put(s, 0, replace(r, rem='failed')))    # the engine failed for good

    def t1(self, s, v, why='TIMEOUT'):                           # cand_fail(UB_FAIL_TIMEOUT) / C4 -> cand_end
        r = s.r[0]
        if self.f('settle_before_log'):
            return put(s, 0, replace(settle(s, 0, why, v).r[0], ph='done'))
        return put(s, 0, replace(r, ph='endlog', b=why))         # today: :1785 log line before :1818 the receipt

    def ctl(self, s, add):
        r, p = s.r[0], self.p
        v, g = [], []
        if r.ph == 'idle':
            add('REQ', put(s, 0, replace(r, ph='queued')))
            return
        if r.ph == 'queued':                                     # ctl_admit, then engine_select: b5 :1983 (slow)
            if p.get('refuse_all') or s.cd or not live(s, s.cg):
                add('HANDLE', put(s, 0, replace(r, ph='refused')))
            else:
                add('HANDLE', put(s, 0, replace(r, ph='b5', gen=s.cg, due=s.t + 2, tdue=s.t + 2)))
            return
        if r.ph == 'b5':                                         # :1986 cand_probe after the b5 write
            if self.f('post_checked'):
                if not live(s, r.gen):
                    add('POST', put(s, 0, replace(r, ph='held')))
                    return
                if s.t >= r.due:
                    add('POST', self.t1(s, v), v, ['timeout'])
                    return
            fwd(s, r.gen, r.tdue, v)
            add('POST', put(s, 0, replace(r, ph='probing')), v)
            return
        if r.ph == 'probing' and r.rem:                          # probe_results: cand_start / cand_refuse_result
            if not live(s, r.gen):
                add('RES', put(s, 0, replace(r, ph='held', rem='')))     # ENDED: K5's (cand_verdict :1749)
                return
            if s.t >= r.due:
                add('RES', self.t1(s, v), v, ['timeout'])
                return
            if r.rem == 'fail':
                add('RES', self.t1(s, v, 'REFUSED'), v, ['refused'])
                return
            fwd(s, r.gen, r.tdue, v)                             # CP1: the switch (own_stop :1618) right after the check
            add('RES', put(s, 0, replace(r, ph='stop', rem='')), v)
            return
        if r.ph == 'stop':                                       # own_stop, settings_resolve (play_dat), e->start: slow
            add('STARTENG', put(s, 0, replace(r, ph='start')))
            return
        if r.ph == 'start':                                      # CP2: :1631 ub_life_set_loaded, pres_bind, LOADING
            if self.f('publish_checked'):
                if not live(s, r.gen):
                    add('PUB', put(s, 0, replace(r, ph='held')))         # own_stop; K5's
                    return
                if s.t >= r.due:
                    add('PUB', self.t1(s, v), v, ['timeout'])            # own_stop; T1
                    return
                fwd(s, r.gen, r.tdue, v)
                add('PUB', put(s, 0, replace(r, ph='loading')), v)
                return
            if live(s, r.gen):                                   # today: set_loaded checks liveness only
                fwd(s, r.gen, r.tdue, v)
                add('PUB', put(s, 0, replace(r, ph='loading')), v)
            else:                                                # :1855 UB_STALE: the receipt ABORTED here, not by K5
                v.append('DUP')                                  # the same value K5 gives: a second path, not a wrong one
                add('PUB', put(s, 0, replace(settle(s, 0, 'ABORTED', v, k5=True).r[0], ph='done')), v)
            return
        if r.ph == 'loading':                                    # cand_tick: snapshot, then the checked function
            if not live(s, r.gen):
                return
            if s.t >= r.due:
                add('TCK', self.t1(s, v), v, ['timeout'])
                return
            if r.rem == 'ready':
                if self.f('settle_before_log') or not self.f('logs_slow'):
                    fwd(s, r.gen, r.tdue, v)
                    add('TCK', put(s, 0, replace(settle(s, 0, 'APPLIED', v, applied=True).r[0], ph='done')), v, ['applied'])
                else:
                    add('TCK', put(s, 0, replace(r, ph='commitlog')))   # :1725 the log line between check and effect
                return
            if r.rem == 'failed':
                add('TCK', self.t1(s, v, 'REFUSED'), v, ['refused'])
            return
        if r.ph == 'commitlog':
            fwd(s, r.gen, r.tdue, v)
            add('CMT', put(s, 0, replace(settle(s, 0, 'APPLIED', v, applied=True).r[0], ph='done')), v, ['applied'])
            return
        if r.ph == 'endlog':
            add('ENDR', put(s, 0, replace(settle(s, 0, r.b, v).r[0], ph='done')), v,
                ['timeout' if r.b == 'TIMEOUT' else 'refused'])

    def k5(self, s, g, v, goals):
        r = s.r[0]
        if r.gen == g and r.ph in ('b5', 'probing', 'held', 'loading', 'stop', 'start'):
            goals.append('aborted')
            s = put(s, 0, replace(settle(s, 0, 'ABORTED', v, k5=True).r[0], ph='done'))
        return s


# ---- A1: a SELECT overtaking a candidate whose file was read (cand_overtake :1947 -> cand_commit :1720) ----------------
class A1(Kind):
    NAME = 'A1'
    MID = frozenset({'a1', 'a1log', 'commitlog'})
    FLAGS = ('a1_on_admission', 'settle_before_log')
    GOALS = {'a1_commit', 'a2', 'applied', 'aborted'}

    def deferred(self, r):
        return r.n == 0                                          # the old candidate (r[0]) only

    def inits(self):
        return [S(r=(R(ph='loading', gen=1, due=2, tdue=2, rem='ready'), R(n=1)))]

    def ctl(self, s, add):
        r0, r1, p = s.r[0], s.r[1], self.p
        v = []
        if r1.ph == 'idle':
            add('REQ', put(s, 1, replace(r1, ph='queued')))
        elif r1.ph == 'queued':
            if p.get('refuse_all') or s.cd or not live(s, s.cg):
                add('HANDLE', put(s, 1, replace(r1, ph='refused')))
            elif r0.ph != 'loading':
                add('HANDLE', put(s, 1, replace(r1, ph='new', gen=s.cg)))
            elif self.f('a1_on_admission'):                      # A1 on the admission's own (life, now) sample
                ns = put(s, 1, replace(r1, ph='new', gen=s.cg))
                if s.t < r0.due:
                    fwd(s, r0.gen, r0.tdue, v)
                    ns = put(ns, 0, replace(settle(ns, 0, 'APPLIED', v, applied=True).r[0], ph='done'))
                    add('HANDLE', ns, v, ['a1_commit'])
                else:                                            # live but late: A2
                    ns = put(ns, 0, replace(settle(ns, 0, 'PREEMPTED', v).r[0], ph='done'))
                    add('HANDLE', ns, v, ['a2'])
            else:
                add('HANDLE', put(s, 1, replace(r1, ph='a1', gen=s.cg)))   # today: a second life read follows
            return
        if r1.ph == 'a1':                                        # cand_commit(old) :1721 own ctl_check
            if live(s, r0.gen) and s.t < r0.due:
                if self.f('settle_before_log') or not self.f('logs_slow'):
                    fwd(s, r0.gen, r0.tdue, v)
                    ns = put(s, 0, replace(settle(s, 0, 'APPLIED', v, applied=True).r[0], ph='done'))
                    add('A1', put(ns, 1, replace(r1, ph='new')), v, ['a1_commit'])
                else:
                    add('A1', put(s, 1, replace(r1, ph='a1log')))
            else:                                                # :1955-1962 every non-GO is A2 (PREEMPTED)
                ns = put(s, 0, replace(settle(s, 0, 'PREEMPTED', v).r[0], ph='done'))
                add('A1', put(ns, 1, replace(r1, ph='new')), v, ['a2'])
            return
        if r1.ph == 'a1log':
            fwd(s, r0.gen, r0.tdue, v)
            ns = put(s, 0, replace(settle(s, 0, 'APPLIED', v, applied=True).r[0], ph='done'))
            add('A1LOG', put(ns, 1, replace(r1, ph='new')), v, ['a1_commit'])
            return
        if r0.ph == 'loading' and live(s, r0.gen):               # cand_tick for the old candidate
            if s.t >= r0.due:
                add('TCK', put(s, 0, replace(settle(s, 0, 'TIMEOUT', v).r[0], ph='done')), v)
            elif self.f('settle_before_log') or not self.f('logs_slow'):
                fwd(s, r0.gen, r0.tdue, v)
                add('TCK', put(s, 0, replace(settle(s, 0, 'APPLIED', v, applied=True).r[0], ph='done')), v, ['applied'])
            else:
                add('TCK', put(s, 0, replace(r0, ph='commitlog')))
            return
        if r0.ph == 'commitlog':
            fwd(s, r0.gen, r0.tdue, v)
            add('CMT', put(s, 0, replace(settle(s, 0, 'APPLIED', v, applied=True).r[0], ph='done')), v, ['applied'])

    def busy(self, s):
        return s.r[0].ph in self.MID or s.r[1].ph in self.MID

    def k5(self, s, g, v, goals):
        r0, r1 = s.r
        if r0.gen == g and r0.ph == 'loading':
            goals.append('aborted')
            s = put(s, 0, replace(settle(s, 0, 'ABORTED', v, k5=True).r[0], ph='done'))
        if r1.ph == 'new':
            s = put(s, 1, replace(s.r[1], ph='done'))
        return s


# ---- A6: the committed engine's one silent retry (engine_failure_tick :2058, ctl_bind :407, cand_probe :1691) --------
class A6(Kind):
    NAME = 'A6'
    MID = frozenset({'a6log'})
    FLAGS = ('post_checked',)
    GOALS = {'retry_posted'}

    def inits(self):
        return [S(r=(R(ph='run', gen=1),))]

    def remote(self, s, add):
        r = s.r[0]
        if r.ph == 'run' and not r.rem:
            add('EFAIL', put(s, 0, replace(r, rem='failed')))

    def ctl(self, s, add):
        r, p = s.r[0], self.p
        v = []
        if r.ph == 'run' and r.rem == 'failed' and live(s, r.gen) and not p.get('refuse_all'):
            ns = put(s, 0, replace(r, due=s.t + 2, tdue=s.t + 2, rem=''))   # ctl_bind: live now, due now + 10 s
            if self.f('post_checked') or not self.f('logs_slow'):   # bound, then the probe at once; the log after
                fwd(s, r.gen, s.t + 2, v)
                add('EFT', put(ns, 0, replace(ns.r[0], ph='probing')), v, ['retry_posted'])
            else:
                add('EFT', put(ns, 0, replace(ns.r[0], ph='a6log')))     # :2072 log, :2073 zero, :2075 cand_probe
            return
        if r.ph == 'a6log':
            fwd(s, r.gen, r.tdue, v)
            add('POST', put(s, 0, replace(r, ph='probing')), v, ['retry_posted'])

    def k5(self, s, g, v, goals):
        r = s.r[0]
        if r.gen == g and r.ph in ('run', 'probing'):
            s = put(s, 0, replace(r, ph='done'))
        return s


# ---- NATURAL: the firmware's Open (ctl_open :2801, hint_open_step :2816, open_decide :2864, open_inputs :2829,
#      cand_start -> start_engine -> ub_life_decide_open lifecycle.c:158) ---------------------------------------------
class NATURAL(Kind):
    NAME = 'NATURAL'
    MID = frozenset({'inputs', 'starting'})
    FLAGS = ('post_checked', 'claim_fail_closed', 'child_fail_late')
    GOALS = {'ready', 'dropped', 'decided_without', 'decided_with'}

    def inits(self):
        return [S(job='posted', r=(R(),), cf=cf) for cf in (0, 1)]

    def env(self, s, add):
        super().env(s, add)
        r = s.r[0]
        if s.job == 'claimed' and s.t >= r.tpdue:               # the hook's own deadline (lifecycle.c:458-462)
            add('ABANDON', replace(s, job='abandoned'))

    def remote(self, s, add):
        r = s.r[0]
        if r.ph == 'wait' and not r.rem:
            add('HINT', put(s, 0, replace(r, rem='hint')))
        if r.ph == 'probing' and r.rem != 'pass':
            add('PASS', put(s, 0, replace(r, rem='pass')))
        if r.ph == 'loading' and r.rem != 'ready':
            add('READY', put(s, 0, replace(r, rem='ready')))

    def job_ok(self, s, r, true=False):                          # ctl_check on the job: CLAIMED, its gen, its due
        return s.job == 'claimed' and live(s, r.gen) and s.t < (r.tpdue if true else r.pdue)

    def ctl(self, s, add):
        r, p = s.r[0], self.p
        v = []
        if r.ph == 'idle':
            if s.job == 'posted' and live(s, s.cg) and not s.cd and not p.get('refuse_all'):
                cf = s.cf
                child = s.t + 1
                cand = s.t + 3
                if cf:
                    child = s.t if self.f('child_fail_late') else INF   # :420 due = now(0)
                    cand = s.t + 2 if self.f('claim_fail_closed') else INF   # :2806 claim 0, :1860 claim + 10 s
                add('CLAIM', replace(put(s, 0, R(ph='wait', gen=s.cg, due=child, tdue=s.t + 1, pdue=s.t + 2,
                                                   tpdue=s.t + 2, cdue=cand, tcdue=s.t + 3)), job='claimed', cf=0))
            return
        if r.ph == 'wait':                                       # hint_open_step
            if not self.job_ok(s, r):
                stuck = ['STUCK'] if r.n and s.job == 'abandoned' else []   # the job ended by its own deadline
                add('HOS', put(s, 0, replace(r, ph='done')), stuck, ['dropped'])
                return
            if s.t >= r.tdue and s.t < r.due and r.rem != 'hint' and not r.n:
                add('HOS', put(s, 0, replace(r, n=1)))           # looked: the child's true due passed, the code waits
                return
            if s.t >= r.due:
                add('HOS', put(s, 0, replace(r, ph='inputs', b='without')), [], ['decided_without'])
            elif r.rem == 'hint':
                add('HOS', put(s, 0, replace(r, ph='inputs', b='with')), [], ['decided_with'])
            return
        if r.ph == 'inputs':                                     # open_inputs: play_dat, the log line; :2878 cand_probe
            if self.f('post_checked') and not self.job_ok(s, r):
                add('POST', put(s, 0, replace(r, ph='done')), [], ['dropped'])
                return
            if not (s.job == 'claimed' and live(s, r.gen)):
                v.append('END')
            if s.t >= r.tpdue:
                v.append('DL')
            add('POST', put(s, 0, replace(r, ph='probing', rem='')), v)
            return
        if r.ph == 'probing' and r.rem == 'pass':                # cand_start on the job's scope
            if not self.job_ok(s, r):
                add('RES', put(s, 0, replace(r, ph='done')), [], ['dropped'])
            else:
                add('RES', put(s, 0, replace(r, ph='starting')))
            return
        if r.ph == 'starting':                                   # ub_life_decide_open: the job's truth under life_lock
            if self.job_ok(s, r, true=True):
                add('DECIDE', replace(put(s, 0, replace(r, ph='loading', rem='')), job='decided'))
            else:
                add('DECIDE', put(s, 0, replace(r, ph='done')), [], ['dropped'])
            return
        if r.ph == 'loading':                                    # cand_tick / cand_commit on the candidate's scope
            if not live(s, r.gen):
                return
            if s.t >= r.cdue:
                add('TCK', put(s, 0, replace(r, ph='done')))     # T1
            elif r.rem == 'ready':
                fwd(s, r.gen, r.tcdue, v)
                add('TCK', put(s, 0, replace(r, ph='done')), v, ['ready'])

    def k5(self, s, g, v, goals):
        r = s.r[0]
        if r.gen == g and r.ph not in ('idle', 'done'):
            s = put(s, 0, replace(r, ph='done'))
        return s


# ---- LOOKUP: CP_ENC, the candidate's child (cand_enc_begin :1907, eget_send :1915, eget_answer :1928,
#      cand_enc_use :1899, cand_tick CP_ENC :1999) ----------------------------------------------------------------------
class LOOKUP(Kind):
    NAME = 'LOOKUP'
    MID = frozenset({'anslog'})
    FLAGS = ('send_checked', 'use_child_checked', 'child_fail_late')
    GOALS = {'used', 'auto'}

    def inits(self):
        return [S(r=(R(ph='begin', gen=1, pdue=3, tpdue=3, b=orphan),), cf=cf) for cf in (0, 1) for orphan in ('', 'orphan')]

    def remote(self, s, add):
        r = s.r[0]
        if r.ph == 'enc' and r.b == 'orphan':
            add('ORPH', put(s, 0, replace(r, b='freed')))        # an older candidate's GET answered: the slot frees
        if r.ph == 'enc' and r.a == 'asked' and not r.rem:
            add('ANS', put(s, 0, replace(r, rem='ans')))

    def parent(self, s, r):
        return live(s, r.gen), s.t >= r.pdue

    def auto(self, s, r, v, label, add):                        # cand_enc_use(0) :1899: the parent checked, Auto, start
        lv, plate = self.parent(s, r)
        if not lv:
            add(label, put(s, 0, replace(r, ph='held')))         # ENDED: K5's
            return
        if plate:
            add(label, put(s, 0, replace(r, ph='done')))         # LATE: T1
            return
        fwd(s, r.gen, r.tpdue, v)
        add(label, put(s, 0, replace(r, ph='done', a='auto')), v, ['auto'])

    def send(self, s, r, label, add, checked):                   # eget_send
        v = []
        if checked:
            lv, plate = self.parent(s, r)
            if not lv:
                return
            if plate:
                add(label, put(s, 0, replace(r, ph='done')), [])     # T1
                return
        if s.t >= r.due:
            self.auto(s, r, v, label, add)
            return
        if r.b == 'orphan':
            add(label, put(s, 0, replace(r, ph='enc')))
            return
        fwd(s, r.gen, None, v)                                   # the GET for this candidate
        add(label, put(s, 0, replace(r, ph='enc', a='asked', b='')), v)

    def ctl(self, s, add):
        r, p = s.r[0], self.p
        v = []
        if r.ph == 'begin':                                      # cand_enc_begin: checked, then the child bound
            if p.get('refuse_all') or not live(s, r.gen) or s.t >= r.pdue:
                add('BEGIN', put(s, 0, replace(r, ph='done')))
                return
            due = min(r.pdue, s.t + 1)
            if s.cf:
                due = s.t if self.f('child_fail_late') else INF
            r2 = replace(r, due=due, tdue=min(r.tpdue, s.t + 1))
            self.send(replace(s, cf=0), r2, 'BEGIN', add, checked=True)
            return
        if r.ph == 'enc' and r.b == 'freed':                     # eget_answer orphan :1932 -> eget_send
            self.send(s, replace(r, b=''), 'OANS', add, checked=self.f('send_checked'))
            return
        if r.ph == 'enc' and r.rem == 'ans':                     # eget_answer for this candidate
            if self.f('use_child_checked'):                      # one decision: parent, then the child, then the value
                lv, plate = self.parent(s, r)
                if not lv:
                    return
                if plate:
                    add('ANS', put(s, 0, replace(r, ph='done')))
                elif s.t >= r.due:
                    self.auto(s, r, v, 'ANS', add)
                else:
                    fwd(s, r.gen, r.tdue, v)
                    add('ANS', put(s, 0, replace(r, ph='done', a='used')), v, ['used'])
                return
            if s.t >= r.due:                                     # :1933 the child's due, then :1938 log, then use
                self.auto(s, r, v, 'ANS', add)
            elif self.f('logs_slow'):
                add('ANS', put(s, 0, replace(r, ph='anslog')))
            else:
                self.use(s, r, 'ANS', add)
            return
        if r.ph == 'anslog':
            self.use(s, r, 'USE', add)
            return
        if r.ph == 'enc':                                        # cand_tick CP_ENC :1999-2004 (parent checked first)
            lv, plate = self.parent(s, r)
            if not lv:
                return
            if plate:
                stuck = ['STUCK'] if r.n else []                 # T1 after the code looked past the child's true due
                add('TCK', put(s, 0, replace(r, ph='done')), stuck)
                return
            if s.t >= r.due:
                self.auto(s, r, v, 'TCK', add)
            elif s.t >= r.tdue and not r.n:
                add('TCK', put(s, 0, replace(r, n=1)))           # looked: the child's true due passed, the code waits

    def use(self, s, r, label, add):                             # cand_enc_use :1900 checks the parent only
        v = []
        lv, plate = self.parent(s, r)
        if not lv:
            add(label, put(s, 0, replace(r, ph='held')))
        elif plate:
            add(label, put(s, 0, replace(r, ph='done')))
        else:
            fwd(s, r.gen, r.tdue, v)
            add(label, put(s, 0, replace(r, ph='done', a='used')), v, ['used'])

    def k5(self, s, g, v, goals):
        r = s.r[0]
        if r.gen == g and r.ph not in ('done',):
            s = put(s, 0, replace(r, ph='done'))
        return s


# ---- COMMIT: the user's sync save, the SUBMEM slots, a second save and a newer fact (sync_commit_stage_for :1181,
#      :1192-1194 the occupied-slot path, prod_sends :960, prod_submit_commit :865, sm_commit_restage :878, sm_disc :731,
#      fact_select :769 / fact_sync :785, sync_tick P3 :1273, prod_outcome :981) ------------------------------------
#  x = (all, prev, stage, adm, drops, sup, nrec): all/prev = (disc, units, pend) frozensets; stage = (disc, units) or ();
#  adm = the (disc, unit) engage admitted, in order; sup = late_superseded; nrec = a newer unit for disc A was recorded.
#  Units: x (an older disc X's fact), O (an older SEL of the save's own file for A, recorded before the save),
#  S (the save's SYNC unit), N (a newer unit for A: a second save on A), T (a second save on another disc).
class COMMIT(Kind):
    NAME = 'COMMIT'
    ENVS = ('E1', 'E3', 'OPEN')
    MAXGEN = 3
    DISCS = {1: 'A', 2: 'B', 3: 'A'}                             # A comes back in the third playback
    FLAGS = ('own_unit', 'late_superseded', 'sup_at_record', 'second_save_staged', 'submit_sup', 'sup_chosen_only')
    GOALS = {'saved', 'unknown_restaged', 'rollover', 'superseded', 'second_saved', 'sel_superseded', 'remembered_reopen'}
    E = frozenset()

    def deferred(self, r):
        return r.n == 0

    def inits(self):
        prev = ('X', frozenset({'x'}), frozenset({'x'}))         # an older disc's facts not staged yet
        out = []
        for older in (0, 1):
            u = frozenset({'O'}) if older else self.E
            out.append(S(r=(R(), R(n=1)), x=(('A', u, u), prev, (), (), 0, 0, 0)))
        return out

    def adopt(self, s):                                          # ctl_adopt -> open_inputs -> sm_disc :731 (unchanged)
        allr, prev, stage, adm, drops, sup, nrec = s.x
        new = self.DISCS[s.cg]
        if allr[0] != new:
            if allr[2]:
                if prev[2]:
                    drops += 1                                   # :739 "two discs since" (logged)
                prev = allr
            elif not prev[2]:
                prev = allr
            allr = (new, self.E, self.E)
        return replace(s, x=(allr, prev, stage, adm, drops, sup, nrec))

    def remote(self, s, add):
        allr, prev, stage, adm, drops, sup, nrec = s.x
        r = s.r[0]
        if stage:
            g = ['rollover'] if stage[0] == 'A' and 'S' in stage[1] and allr[0] != 'A' else []
            add('STAGE_DONE', replace(s, x=(allr, prev, (), adm + tuple((stage[0], u) for u in sorted(stage[1])),
                                            drops, sup, nrec)), [], g)
        if r.a == 'sub':                                         # its result (its place at engage was taken at the send)
            add('SAVED', put(s, 0, replace(r, a='saved')))

    def occupied(self, r):                                       # sm.commit holds a unit not yet at engage
        return r.ph != 'idle' and (r.a in ('want', 'sub') or r.b == 'late')

    def ctl(self, s, add):
        r, r1, p = s.r[0], s.r[1], self.p
        allr, prev, stage, adm, drops, sup, nrec = s.x
        v = []
        if r.ph == 'idle':
            add('REQ', put(s, 0, replace(r, ph='queued')))
            return
        if r.ph == 'queued':                                     # admission; fact_sync into the record of disc A
            if p.get('refuse_all') or s.cd or not live(s, s.cg) or allr[0] != 'A':
                add('HANDLE', put(s, 0, replace(r, ph='refused')))
            else:
                allr = (allr[0], allr[1] | {'S'}, allr[2])
                add('HANDLE', replace(put(s, 0, replace(r, ph='saving', gen=s.cg, due=s.t + 2, tdue=s.t + 2, a='want')),
                                      x=(allr, prev, stage, adm, drops, sup, nrec)))
            return
        if r.ph == 'saving' and r.a == 'saved' and not r.rv:     # commit_adopt: TIME only (engage's truth)
            if s.t < r.due:
                add('ADOPT', put(s, 0, replace(settle(s, 0, 'SAVED', v, engage=True).r[0], ph='done')), v, ['saved'])
        if r.ph == 'saving' and not r.rv and s.t >= r.due:      # P3 :1273: UNKNOWN; never submitted: restaged
            ns = settle(s, 0, 'UNKNOWN', v, engage=True)
            ns = put(ns, 0, replace(ns.r[0], ph='done'))
            if r.a == 'want':
                ns = self.restage(ns)
            add('P3', ns, v)
        # a second sync save after the first one's edit ended (P3 or its result), in whatever playback is live
        if r1.ph == 'idle' and r.ph == 'done' and live(s, s.cg) and not s.cd and not p.get('refuse_all'):
            u = 'N' if allr[0] == 'A' else 'T'
            if self.occupied(r) and not self.f('second_save_staged'):
                ns = put(s, 0, replace(r, a='', b=''))           # mutant: the new save takes sm.commit over
            else:
                ns = s                                           # :1192-1194 extended: staged as a fact, UNKNOWN now
            na = (allr[0], (allr[1] - {'S'}) | {u}, (allr[2] - {'S'}) | {u})
            nsup = sup
            if u == 'N' and self.f('sup_at_record') and self.occupied(ns.r[0]):
                nsup = 1                                         # late_superseded, set where the newer fact is recorded
            add('SAVE2', put(replace(ns, x=(na, prev, stage, adm, drops, nsup, nrec or u == 'N')), 1,
                             replace(r1, ph='done', gen=s.cg)), [], ['second_saved'])
        # A1: a newer file F for disc A reaches READY while sm.commit's unit is not at engage (SELECT has no post rule;
        # an earlier fact_select: A's SYNC leaves the slot, sm_newer_fact marks the waiting unit superseded)
        if (r.ph in ('saving', 'done') and self.occupied(r) and not nrec and allr[0] == 'A' and live(s, s.cg)
                and not s.cd and not p.get('refuse_all')):
            na = ('A', (allr[1] - {'S'}) | {'F'}, (allr[2] - {'S'}) | {'F'})
            nsup = 1 if self.f('sup_at_record') else sup
            add('SELNEW', replace(s, x=(na, prev, stage, adm, drops, nsup, True)))
        # A1b: the remembered file reopened for disc A while sm.commit's unit is unsent and A's record holds no SYNC (A came
        # back after another disc); engage moves recency only (subtitle_memory.h:247-255): unit M, never newer
        # (A back in the third playback; M is kept in the record's set only: recency is no fact any invariant reads)
        if (s.cg == 3 and r.ph in ('saving', 'done') and self.occupied(r) and allr[0] == 'A' and 'S' not in allr[1]
                and 'M' not in allr[1] and live(s, s.cg) and not s.cd and not p.get('refuse_all')):
            nsup = 1 if self.f('sup_at_record') and not self.f('sup_chosen_only') else sup
            add('SELREM', replace(s, x=(('A', allr[1] | {'M'}, allr[2]), prev, stage, adm, drops, nsup, nrec)),
                [], ['remembered_reopen'])
        if stage:
            return
        if prev[2]:                                              # prod_sends :964: the previous disc's facts first
            nsup = sup
            if (self.f('late_superseded') and not self.f('sup_at_record') and prev[0] == 'A' and r.b == 'late'
                    and prev[2] & {'O', 'N', 'S'}):
                nsup = 1                                         # the at-send variant (mutant)
            add('SEND', replace(s, x=(allr, (prev[0], prev[1], self.E), (prev[0], prev[2]), adm, drops, nsup, nrec)))
        elif r.b == 'late':                                      # proposed: the late unit from sm.commit, before cur
            if sup and self.f('late_superseded'):
                add('SEND', put(s, 0, replace(r, b='dropped')), [], ['superseded'])   # one log line
            else:
                add('SEND', replace(put(s, 0, replace(r, b='')), x=(allr, prev, ('A', frozenset({'S'})), adm, drops, sup,
                                                                    nrec)), [], ['unknown_restaged'])
        elif r.a == 'want' and r.ph == 'saving':
            if s.t >= r.due:                                     # prod_submit_commit :868 checked: late -> restaged
                add('SEND', self.restage(put(s, 0, replace(r, a=''))))
            elif sup and self.f('submit_sup'):                   # A1: superseded: never sent; P3 ends it UNKNOWN
                add('SEND', put(s, 0, replace(r, a='')), [], ['sel_superseded'])
            else:                                                # the client is stop-and-wait, one seq space (:958-960):
                add('SEND', replace(put(s, 0, replace(r, a='sub')),   # engage takes it in send order
                                    x=(allr, prev, stage, adm + (('A', 'S'),), drops, sup, nrec)))
        elif allr[2]:
            nsup = sup
            if (self.f('late_superseded') and not self.f('sup_at_record') and allr[0] == 'A' and r.b == 'late'
                    and allr[2] & {'O', 'N', 'S'}):
                nsup = 1
            add('SEND', replace(s, x=((allr[0], allr[1], self.E), prev, (allr[0], allr[2]), adm, drops, nsup, nrec)))

    def restage(self, s):                                        # sm_commit_restage :878 (today) / the late flag (proposed)
        r = s.r[0]
        allr, prev, stage, adm, drops, sup, nrec = s.x
        if self.f('own_unit'):
            return put(s, 0, replace(r, a='', b='late'))         # the unit stays in sm.commit
        if allr[0] == 'A' and 'S' in allr[1]:
            allr = (allr[0], allr[1], allr[2] | {'S'})
        elif prev[0] == 'A' and 'S' in prev[1]:
            prev = (prev[0], prev[1], prev[2] | {'S'})
        else:
            return put(s, 0, replace(r, a='', b='dropped'))     # :883 "not staged" (logged)
        return replace(put(s, 0, replace(r, a='')), x=(allr, prev, stage, adm, drops, sup, nrec))

    def final(self, s):
        v = super().final(s)
        allr, prev, stage, adm, drops, sup, nrec = s.x
        if s.r[0].gen and ('A', 'S') not in adm and not nrec:
            v.append('LOST')                                     # the save never reached engage, nothing newer did either
        order = [u for d, u in adm if d == 'A' and u in ('S', 'N', 'F')]
        if ('N' in order or 'F' in order) and order[-1] == 'S':
            v.append('OVERWRITE')                                # the older save overwrote a newer unit at engage
        return v


# ---- ROW: the player's own Synchronization row while the chosen file is still loading (attr_apply :2925,
#      sync_row_edit :1204, sync_commit_stage_for :1184 STALE; cand_commit :1720) --------------------------------------
class ROW(Kind):
    NAME = 'ROW'
    FLAGS = ('park_row', 'park_log')
    GOALS = {'recorded', 'logged_drop', 'saved_now'}

    def inits(self):                                             # n: 1 the candidate is a RELOAD of the committed file
        return [S(r=(R(ph='loading', gen=1, due=3, tdue=3, n=same),), x=('', )) for same in (0, 1)]

    def remote(self, s, add):
        r = s.r[0]
        if r.ph == 'loading' and not r.rem:
            add('READY', put(s, 0, replace(r, rem='ready')))
            add('EFAIL', put(s, 0, replace(r, rem='failed')))
        if s.x[0] == '' and r.ph == 'loading':
            add('ROWPOST', replace(s, x=('post',)))             # the hook's Set_Attr post (the row's seconds)

    def drop_parked(self, s, goals, v):
        if s.x[0] == 'parked':
            if self.f('park_log'):
                goals.append('logged_drop')
                return replace(s, x=('logged',))
            return replace(s, x=('silent',))
        return s

    def ctl(self, s, add):
        r = s.r[0]
        v, g = [], []
        if s.x[0] == 'post' and live(s, r.gen) and not s.cd:     # hook_drain -> attr_apply -> the fact at acceptance
            if self.p.get('refuse_all'):
                add('HD', replace(s, x=('gone',)))
            elif r.n:
                add('HD', replace(s, x=('recorded',)), [], ['saved_now'])   # path == committed_path: saved now
            elif self.f('park_row'):
                add('HD', replace(s, x=('parked',)))            # parked on the candidate: lives and dies with it
            else:
                add('HD', replace(s, x=('silent',)))            # :1184 STALE, not saved, no log line
            return
        if r.ph == 'loading' and r.rem and live(s, r.gen):
            ns = put(s, 0, replace(r, ph='done'))
            if r.rem == 'ready' and s.x[0] == 'parked':
                add('TCK', replace(ns, x=('recorded',)), [], ['recorded'])
            else:
                add('TCK', self.drop_parked(ns, g, v), v, g)

    def k5(self, s, g, v, goals):
        r = s.r[0]
        if r.gen == g and r.ph == 'loading':
            s = self.drop_parked(put(s, 0, replace(r, ph='done')), goals, v)
            if s.x[0] == 'post':
                s = replace(s, x=('gone',))                      # a post of an ended playback: dropped (hook_drain :2948)
        return s

    def final(self, s):
        return ['SILENT'] if s.x[0] == 'silent' else []


KINDS = [LINE, ENC, START, A1, A6, NATURAL, LOOKUP, COMMIT, ROW]

# Written before its first run. Two TODAY runs: log writes as fast code (the class instances:
# blocking calls, second life reads, terminal paths) and log writes as gaps (adds the log-discipline instances only).
# r1's EXPECTED_TODAY (log writes always gaps) is kept in explore_model_r1.py.
EXPECTED_TODAY = {
    'LINE': {'K5'},                          # no-answer and identity branches settle STALE without a check
    'ENC': {'K5', 'FORCED'},                 # GONE after E1 settled STALE; forced set before completion
    'START': {'END', 'DL', 'K5', 'DUP'},     # SELECT's probe after the b5 flock (END, DL); a publish after the due (DL);
                                             # C4's receipt after own_stop (K5); :1855 a second ABORTED path (DUP)
    'A1': {'K5'},                            # A1's second life read, ENDED settled PREEMPTED
    'A6': set(),                             # only a log write before the post: discipline, not class
    'NATURAL': {'END', 'DL', 'STUCK'},       # the first probe after open_inputs' play_dat I/O; claim, child
    'LOOKUP': {'END', 'STUCK', 'DL'},        # GET after E1 (no check); child due 0. log only.
                                             # DL too: "BEGIN TICK ANS ANS": with a failed child read (due 0) the value
                                             # is used after the child's true due: again, a second invariant
    'COMMIT': {'LOST', 'OVERWRITE'},         # the rollover drops the waiting COMMIT's unit; A1: the in-time COMMIT sent over a newer SEL in prev
    'ROW': {'SILENT'},                       # decision: a row edit while the chosen file loads is lost silently
}
EXPECTED_TODAY_LOGS = {                      # log writes as gaps: the discipline rows (7 rows L1-L5)
    'LINE': {'K5'}, 'ENC': {'K5', 'FORCED'}, 'START': {'END', 'DL', 'K5', 'DUP'}, 'A1': {'K5', 'DL', 'END'},
    'A6': {'END', 'DL'}, 'NATURAL': {'END', 'DL', 'STUCK'}, 'LOOKUP': {'END', 'DL', 'STUCK'}, 'COMMIT': {'LOST', 'OVERWRITE'},
    'ROW': {'SILENT'},
}

MUTANTS = [   # (name, kind, flag removed from PROPOSED, the invariants that must catch it); run with log writes as gaps
    ('line-settle-unchecked', 'LINE', 'decide_first', {'K5'}),
    ('line-late-before-ended', 'LINE', 'ended_before_late', {'K5'}),
    ('enc-gone-unchecked', 'ENC', 'decide_first', {'K5'}),
    ('enc-forced-early', 'ENC', 'forced_on_applied', {'FORCED'}),
    ('start-post-unchecked', 'START', 'post_checked', {'END', 'DL'}),
    ('start-publish-unchecked', 'START', 'publish_checked', {'DL', 'DUP'}),
    ('start-log-before-receipt', 'START', 'settle_before_log', {'DL', 'K5'}),
    ('a1-second-read', 'A1', 'a1_on_admission', {'K5'}),
    ('a1-log-before-receipt', 'A1', 'settle_before_log', {'DL', 'K5'}),
    ('a6-post-after-log', 'A6', 'post_checked', {'END', 'DL'}),
    ('natural-post-unchecked', 'NATURAL', 'post_checked', {'END', 'DL'}),
    ('natural-claim-fail-open', 'NATURAL', 'claim_fail_closed', {'DL'}),
    ('natural-child-fail-open', 'NATURAL', 'child_fail_late', {'STUCK'}),
    ('lookup-send-unchecked', 'LOOKUP', 'send_checked', {'END'}),
    ('lookup-use-parent-only', 'LOOKUP', 'use_child_checked', {'DL'}),
    ('lookup-child-fail-open', 'LOOKUP', 'child_fail_late', {'STUCK'}),
    ('commit-restage-via-slot', 'COMMIT', 'own_unit', {'LOST'}),
    ('late-superseded-missing', 'COMMIT', 'late_superseded', {'OVERWRITE'}),
    ('superseded-at-send', 'COMMIT', 'sup_at_record', {'LOST'}),
    ('second-save-replaces-late', 'COMMIT', 'second_save_staged', {'LOST'}),
    ('commit-ignores-superseded', 'COMMIT', 'submit_sup', {'OVERWRITE'}),   # A1: an earlier prod_submit_commit
    ('remembered-supersedes', 'COMMIT', 'sup_chosen_only', {'LOST'}),       # A1b: an earlier fact_select
    ('row-not-parked', 'ROW', 'park_row', {'SILENT'}),
    ('row-drop-unlogged', 'ROW', 'park_log', {'SILENT'}),
]


def policy(kind, which, removed=None, logs_slow=True):
    p = {f: which != 'today' for f in kind.FLAGS}
    if removed:
        p[removed] = False
    if which == 'refuse':
        p['refuse_all'] = True
    p['logs_slow'] = logs_slow
    return p

class Cut(Exception):
    pass


def explore(kind):
    seen, parent, viol, reach, at = set(), {}, {}, set(), {}
    q = deque()
    for s0 in kind.inits():
        if s0 not in seen:
            seen.add(s0); parent[s0] = None; q.append(s0)
    envlabels = ('TICK', 'E1', 'E3', 'OPEN', 'ABANDON')

    def trace(s, last):
        path = [last]
        while parent.get(s):
            s, lab = parent[s]
            path.append(lab)
        return ' '.join(reversed(path))

    while q:
        s = q.popleft()
        moves = []

        def add(lab, ns, v=None, g=None):
            if ns == s and not v:
                return
            moves.append((lab, ns, list(v or []), list(g or [])))
        kind.env(s, add)
        kind.remote(s, add)
        if not kind.busy(s):
            kind.life(s, add)
        kind.ctl(s, add)
        progress = [m for m in moves if m[0] not in envlabels]
        if not moves or (s.t >= T and not progress):
            for inv in kind.final(s):
                viol.setdefault(inv, trace(s, 'END-STATE'))
        for lab, ns, v, g in moves:
            reach.update(g)
            if v:
                for inv in v:
                    viol.setdefault(inv, trace(s, lab))
                continue
            if ns not in seen:
                if len(seen) >= MAX_STATES:
                    raise Cut(kind.NAME)
                seen.add(ns); parent[ns] = (s, lab); q.append(ns)
    return len(seen), viol, reach


def main():
    ok, total = True, 0
    byname = {K.NAME: K for K in KINDS}
    try:
        for K in KINDS:
            n, viol, reach = explore(K(policy(K, 'proposed'))); total += n
            miss = K.GOALS - reach
            if viol or miss:
                ok = False
                print(f'proposed {K.NAME}: violations {sorted(viol)} goals missing {sorted(miss)}')
                for inv, tr in sorted(viol.items()):
                    print(f'  {inv}: {tr}')
        for logs, table in ((False, EXPECTED_TODAY), (True, EXPECTED_TODAY_LOGS)):
            for K in KINDS:
                n, viol, reach = explore(K(policy(K, 'today', logs_slow=logs))); total += n
                if set(viol) != table[K.NAME]:
                    ok = False
                    print(f'before the fixes {K.NAME} (log writes {"as gaps" if logs else "fast"}): {sorted(viol)} != {sorted(table[K.NAME])}')
        for name, kn, flag, want in MUTANTS:
            K = byname[kn]
            n, viol, reach = explore(K(policy(K, 'proposed', flag))); total += n
            if not want & set(viol):
                ok = False
                print(f'mutant {name} ({kn}) SURVIVED: {sorted(viol)}')
        for K in KINDS:
            n, viol, reach = explore(K(policy(K, 'refuse'))); total += n
            if not K.GOALS - reach:
                ok = False
                print(f'refuse-all {K.NAME} reaches every goal')
    except Cut as c:
        print(f'admission_model_test FAILED: run {c} cut at {MAX_STATES} states (incomplete is never a pass)')
        return 1
    if not ok:
        print('admission_model_test FAILED')
        return 1
    print(f'admission_model_test passed: {len(KINDS)} kinds clean with every goal, the code before the fixes shows exactly its '
          f'gaps (both log readings), {len(MUTANTS)} of {len(MUTANTS)} mutants caught, refuse-all misses goals ({total} states)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
