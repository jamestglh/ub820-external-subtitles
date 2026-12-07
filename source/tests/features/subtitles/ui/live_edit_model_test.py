#!/usr/bin/env python3
"""live_edit_model_test: an exhaustive state-space check of apl_dispsrv's live-edit owner (features/subtitles/ui/
live_edit.c) against bdplay's one live-edit slot (hosts/bdplay/controller.c) over the bus, with Helper's modules
. Pure Python, no build, no device. Run by tests/run_tests.py (job live_edit_model_test).

What it covers, honestly: it executes a model, not the C code. Every guard and answer it models names its seam id
(C* controller.c, B* platform/bus client.c/server.c, L* sub_link.c, G* picker.c's GREEN before the owner, T* timing.c);
the C code's agreement with these rules is the business of tests/hosts/dispsrv/live_edit_test.c (one test per row of
the evidence table and per counterexample below) and tests/integration/dispsrv_bdplay_e2e.c (E4d, E10-E12). This file
holds the small configurations only: the code before the owner (CUR, the Synchronization core in sub_link.c and
GREEN in picker.c, both of which retired an edit on STATUS), one mutant per rule of the owner (each reverts one rule
and must be caught by the invariant it targets), and each mutant's twin (the same faults with the owner's rules and
bdplay's new answers, which must hold). The large combined-fault configurations of the same model are not run here.
Every run is explored completely (BFS to the end); a cut run fails.

Invariants:
  I1 NO-ORPHAN       in every quiescent state bdplay holds no edit
  I2 NO-LOST-CANCEL  every admitted edit whose window was torn down was cancelled at bdplay or ended there by its own
                     evidence (COMMIT's end, a playback change, a detach, a restart)
  I3 PROGRESS        from every reachable state a quiescent state is reachable (weak fairness of system steps)
  I4 OWED-DEPTH      the client never owes more than one CANCEL
  I5 SAVE-REACHABLE  from every state with a window open on its owned edit, a state where that edit has ended and
                     bdplay holds no PREVIEW is reachable through system steps and OK presses only
  I6 NO-FOREIGN-CANCEL  a CANCEL is never sent for an edit whose window is still open (except the BEGIN-LOST close)
  I7 VALUE-EXACT     no COMMIT is refused for value lag unless a lag fault was injected
  I8 VALUE-INTENT    no PREVIEW or COMMIT carries a value nobody chose (a STATUS read before BEGIN) that bdplay did not
                     hold at the edit's admission

    python live_edit_model_test.py                 every configuration (seconds)
    python live_edit_model_test.py --only REGEX    the configurations whose name matches
    python live_edit_model_test.py --trace NAME    one configuration with its full counterexample trace
"""
from __future__ import annotations

import argparse
import re
from collections import deque
from dataclasses import dataclass, replace

NONE, PREV, COMM = 0, 1, 2
SAVED, UNKNOWN = 2, 7
SYNC, GREEN = 'S', 'G'
FINAL = ('DONE', 'REFUSED', 'TERM', 'ABANDONED', 'LOST')


@dataclass(frozen=True)
class S:
    # ---- bdplay's controller (bd.brightness, bd.state, bd.line_q)
    slot_id: int = 0
    slot_par: str = ''
    slot_ph: int = NONE
    cval: int = 0                     # the value in effect (D or the level), abstract 0..2
    raw: int = 0                      # GREEN: the base level no percent names (C16, picker.c)
    cfails: int = 0                   # brightness.cancel_failures (C15)
    line: int = 0                     # a LINE question out (bd.line_q.seq)
    line_tk: int = 0
    line_id: int = 0
    play: int = 1                     # bd.state.epoch
    ending: int = 0                   # the life is no longer current, ctl_settle not run yet (ctl_live() == 0, C18)
    noavail: int = 0                  # GREEN: brightness_available == 0 while live (C16)
    inc: int = 1                      # bdplay's incarnation
    saved: int = 0
    commit_pending: int = 0
    commit_tk: int = 0
    spur: int = 0                     # I7: a COMMIT refused for a lag the owner caused
    base: int = 0                     # the value in effect when the edit was admitted (sync_base / base level)
    wrongval: int = 0                 # I8: a PREVIEW or COMMIT of a value nobody chose and bdplay did not hold
    # ---- the link
    queued: tuple = ()                # requests not yet sent
    c2s: tuple = ()                   # sent, not yet taken by bdplay
    s2c: tuple = ()                   # answers and receipts (ordered mode: STATUS too)
    st: tuple = ()                    # unordered mode: STATUS
    down: int = 0                     # the connection is down, same bdplay (B9)
    refused: int = 0                  # LINK_REFUSED (B8)
    blocked: int = 0                  # sub_link_send refused locally (L5)
    cl_inc: int = 1                   # sl.server (L1): the client's incarnation number
    have: int = 1                     # sl.have_status
    view: tuple = (0, '', NONE, 1, 1, 0)   # the last decoded STATUS: (edit, par, phase, play, inc, cval)
    drift: int = 0                    # every STATUS from now does not decode (a reader/writer drift)
    # ---- the owner record (NEW: live_edit.c; CUR: sy / brightness)
    rid: int = 0
    rpar: str = ''
    rep: int = 0                      # the playback it was begun in
    rsrv: int = 0                     # the incarnation it was begun in
    adm: int = 0                      # BEGIN answered DONE (CUR: active)
    out: tuple = ()                   # (op, tk, value) without its final outcome
    ores: tuple = ()
    val: int = 0
    conf: int = 0                     # bdplay is known to hold val
    vsrc: str = ''                    # where val came from: 'b' BEGIN's answer, 's' STATUS before BEGIN, 'u' user, 'l' LINE
    wp: int = 0                       # want PREVIEW(val)
    wl: int = 0                       # want LINE
    wc: int = 0                       # want COMMIT (CUR: want 'C')
    wx: int = 0                       # CUR: want CANCEL
    cir: int = 0                      # CUR: cancel_if_refused
    closing: str = ''                 # NEW: '' open, 'e' ub_edit_end, 'l' BEGIN LOST
    crefs: int = 0                    # NEW: unexpected CANCEL refusals of this edit
    extra: tuple = ()                 # mutant begin-while-owed: older records still owed a CANCEL
    wres: tuple = ()                  # the window's answer: ('A'|'L', id)
    logged: int = 0
    # ---- the window
    win: int = 0
    wid: int = 0
    wpar: str = ''
    next_id: int = 1
    next_tk: int = 1
    # ---- bookkeeping
    admitted: frozenset = frozenset()
    torn: frozenset = frozenset()
    cancelled: frozenset = frozenset()
    ctl_ended: frozenset = frozenset()
    false_lost: int = 0
    foreign: int = 0
    # ---- budgets
    b_open: int = 2
    b_keys: int = 0
    b_line: int = 0
    b_corrupt: int = 0
    b_drift: int = 0
    b_abandon: int = 0
    b_lost: int = 0
    b_lag: int = 0
    b_raw: int = 0
    b_noavail: int = 0
    b_cfail: int = 0
    b_play: int = 0
    b_detach: int = 0
    b_resume: int = 0
    b_restart: int = 0
    b_refuse: int = 0
    b_block: int = 0
    b_stray: int = 0
    b_abortdef: int = 0
    b_src: int = 0
    b_refsame: int = 0


@dataclass(frozen=True)
class Cfg:
    name: str
    policy: str
    kinds: str = 'S'
    ctl: str = ''                     # 'new' or 'old' controller answers (default: new for NEW, old for CUR)
    ordered: bool = True
    bad_unknown: bool = False         # a STATUS reader that refuses saved == UNKNOWN (L2: the device failure)
    cdefect: bool = False             # defect injection: every GREEN CANCEL refused, edit kept
    windows: int = 2
    keys: int = 0
    line: int = 0
    corrupt: int = 0
    drift: int = 0
    abandon: int = 0
    lost: int = 0
    lag: int = 0
    raw: int = 0
    noavail: int = 0
    cfail: int = 0
    play: int = 0
    detach: int = 0
    resume: int = 0
    restart: int = 0
    refuse: int = 0
    block: int = 0
    stray: int = 0
    abortdef: int = 0
    src: int = 0                      # a new subtitle source or engine start in the same playback (C20)
    refsame: int = 0                  # the same bdplay refuses the link (B8 E_ROLE): our connection ends, DETACHED
    mut: str = ''
    expect: str = ''                  # the verdicts this configuration must give, e.g. 'I1' (violated) or ''


MUT = ['']


def m(name):
    return MUT[0] == name


# ================================================================ bdplay
def status_msg(s):
    on = s.slot_ph != NONE
    return ('ST', s.slot_id if on else 0, s.slot_par if on else '', s.slot_ph, s.play, s.inc, s.saved, s.cval)


def emit(s, cfg, answer=None, status=True, receipts=()):
    """one controller turn's output in the bus's order (B11, server.c): receipts, the topics rendered now, then
    the pending answer (C21, controller.c)"""
    msg = status_msg(s) if status else None
    if cfg.ordered:
        q = s.s2c + tuple(receipts)
        if msg:
            q += (msg,)
        if answer is not None:
            q += (answer,)
        return replace(s, s2c=q)
    s = replace(s, s2c=s.s2c + tuple(receipts) + ((answer,) if answer is not None else ()))
    return replace(s, st=s.st + (msg,)) if msg else s


def line_receipt(s, outcome, value=0):
    """line_end (C12, controller.c): the LINE's receipt"""
    return replace(s, line=0, line_tk=0, line_id=0), ('R', 'L', s.line_id, s.line_tk, 'TERM', outcome, value)


def ctl_request(s, cfg, op, eid, par, ep, v, tk, src=0):
    """process() then brightness_request / sync_request (C1-C16), the new or the old answers. A list of (label, state)."""
    new = cfg.ctl == 'new'
    a = lambda *r: ('A', op, eid, tk) + r
    if ep != s.play:                                            # C1 controller.c
        return [('', emit(s, cfg, a('REFUSED', 'PLAYBACK'), status=False))]
    if op == 'B':
        if s.slot_ph != NONE:                                   # C3 BUSY, retried past the give-up (B2, B3)
            return [('', emit(s, cfg, a('ABANDONED'), status=False))]
        if s.ending or (par == GREEN and s.noavail):            # C4, C5
            return [('', emit(s, cfg, a('REFUSED', 'NO_ENGINE'), status=False))]
        x = replace(s, slot_id=eid, slot_par=par, slot_ph=PREV, cfails=0, raw=0, base=s.cval, admitted=s.admitted | {eid})
        # C4, C5; the DONE answer carries the admitted value
        out = [('', emit(x, cfg, a('DONE', s.cval)))]
        if par == GREEN and s.b_raw > 0:
            y = replace(x, raw=1, b_raw=s.b_raw - 1)
            out.append(('base level raw', emit(y, cfg, a('DONE', s.cval))))
        return out
    if not (s.slot_ph != NONE and s.slot_id == eid and s.slot_par == par):   # C6
        return [('', emit(s, cfg, a('REFUSED', 'STALE'), status=False))]
    if s.slot_ph == COMM:                                       # C7 BUSY past the give-up
        return [('', emit(s, cfg, a('ABANDONED'), status=False))]
    if src and op in ('P', 'C') and v != s.base:                # I8: the owner sends a value from a STATUS read before BEGIN
        s = replace(s, wrongval=1)
    rec = ()
    if op == 'P':
        if par == GREEN and s.ending:                           # C14 text_level_set
            return [('', emit(s, cfg, a('REFUSED', 'NO_ENGINE'), status=False))]
        if s.line:                                              # C8
            s, r = line_receipt(s, 'STALE')
            rec = (r,)
        x = replace(s, cval=v, raw=0)
        return [('', emit(x, cfg, a('DONE'), receipts=rec))]  # C8, C14
    if op == 'L':                                               # C11: one question, DEFERRED
        if s.line:
            s, r = line_receipt(s, 'STALE')
            rec = (r,)
        x = replace(s, line=1, line_tk=tk, line_id=eid)
        return [('', emit(x, cfg, a('DEFER'), receipts=rec, status=False))]
    if op == 'X':
        if s.line:                                              # C9
            s, r = line_receipt(s, 'STALE')
            rec = (r,)
        x = replace(s, slot_id=0, slot_par='', slot_ph=NONE, cancelled=s.cancelled | {eid})
        if par == GREEN and cfg.cdefect:                        # defect injection: refused, edit kept, forever
            return [('', emit(s, cfg, a('REFUSED', 'IO'), receipts=rec, status=False))]
        out = []
        if par == GREEN and s.b_cfail > 0 and s.cfails == 0:    # C15: a first failure keeps the edit
            out.append(('cancel fails once', emit(replace(s, cfails=1, b_cfail=s.b_cfail - 1), cfg, a('REFUSED', 'IO'),
                                                  receipts=rec, status=False)))
        if par == GREEN and s.cfails >= 1:                      # C15: the second failure ends it
            out.append(('cancel fails, ended', emit(replace(x, cancelled=s.cancelled, ctl_ended=s.ctl_ended | {eid}),
                                                    cfg, a('REFUSED', 'IO'), receipts=rec)))
        out.append(('', emit(x, cfg, a('DONE'), receipts=rec)))   # C9, C15
        return out
    if op == 'C':
        if s.line:                                              # C10 BUSY 50 ms: retried until the LINE ends
            return []
        lagging = s.cval != v or (par == GREEN and s.raw)
        if par == SYNC:
            if lagging:                                         # C10 (new: LAG)
                return [('', emit(replace(s, spur=1), cfg, a('REFUSED', 'LAG' if new else 'STALE'), status=False))]
            if s.ending:                                        # C10 (new: PLAYBACK)
                return [('', emit(s, cfg, a('REFUSED', 'PLAYBACK' if new else 'STALE'), status=False))]
        else:
            if s.ending:                                        # C16 !ctl_live (new: PLAYBACK)
                return [('', emit(s, cfg, a('REFUSED', 'PLAYBACK' if new else 'STALE'), status=False))]
            if s.noavail:                                       # C16 !available (new: NO_ENGINE)
                return [('', emit(s, cfg, a('REFUSED', 'NO_ENGINE' if new else 'STALE'), status=False))]
            if lagging:                                         # C16 (new: LAG)
                return [('', emit(replace(s, spur=1), cfg, a('REFUSED', 'LAG' if new else 'STALE'), status=False))]
        out = [('', emit(replace(s, slot_ph=COMM, commit_pending=eid, commit_tk=tk), cfg, a('DEFER')))]   #
        if s.b_lag > 0:                                         # a race this model does not name: the value moved
            why = ('LAG' if new else 'STALE') if par == SYNC else 'IO'           # GREEN: C16 IO_ERROR
            out.append(('commit lags', emit(replace(s, b_lag=s.b_lag - 1), cfg, a('REFUSED', why), status=False)))
        return out
    raise ValueError(op)


def ctl_commit_end(s, cfg, code):
    """C17: sync_saved_end after the store's answer or P3; GREEN brightness_tick"""
    eid = s.commit_pending
    x = replace(s, slot_id=0, slot_par='', slot_ph=NONE, saved=code, commit_pending=0, commit_tk=0,
                ctl_ended=s.ctl_ended | {eid})
    return emit(x, cfg, receipts=(('R', 'C', eid, s.commit_tk, 'TERM', 'APPLIED', code),))


def ctl_revert(s, cfg):
    """C19 sv_session and C18 ctl_settle: the LINE ends ABORTED, a PREVIEW of either param is
    reverted; a COMMIT goes on"""
    rec = ()
    if s.line:
        s, r = line_receipt(s, 'ABORTED')
        rec = (r,)
    if s.slot_ph == PREV:
        s = replace(s, ctl_ended=s.ctl_ended | {s.slot_id}, slot_id=0, slot_par='', slot_ph=NONE)
    return s, rec


# ================================================================ the client's link (sub_link.c)
def decode(s, cfg, msg, bad=False):
    _, eid, par, ph, play, inc, saved, cval = msg
    if bad or s.drift or (cfg.bad_unknown and saved == UNKNOWN):
        return None
    return (eid, par, ph, play, inc, cval)


def client_status(s, cfg, msg, bad=False):
    """L2 on_topic STATUS (sub_link.c). The old link kept the last one on a decode failure; the new sets have_status = 0"""
    v = decode(s, cfg, msg, bad)
    if v is None:
        return s if cfg.policy == 'CUR' else replace(s, have=0)
    return replace(s, view=v, have=1)


def client_answer(s, msg, lost=False):
    """L3 tk_note (sub_link.c): the owner's ticket takes the answer or receipt"""
    if s.ores and s.ores[0] in FINAL:
        return s
    if s.out and s.out[1] == msg[3] and s.out[3] == msg[2] and (s.out[0] == msg[1] or (s.out[0], msg[1]) == ('XE', 'X')):
        return replace(s, ores=('LOST',) if lost else tuple(msg[4:]))
    return s


# ================================================================ the owner (live_edit.c)
def win_of_rec(s):
    return s.win and s.wid == s.rid


def end_rec(s, kind='L', log=False):
    """the record ends: IDLE; an open window of it is told ('A' applied, 'L' lost)"""
    x = replace(s, rid=0, rpar='', rep=0, rsrv=0, adm=0, out=(), ores=(), val=0, conf=0, wp=0, wl=0, wc=0,
                closing='', crefs=0, logged=s.logged or int(log))
    if win_of_rec(s) and not s.closing:
        x = replace(x, wres=(kind, s.rid))
    return x


def le_link_check(s):
    """the owner reads sub_link_incarnation() and sub_link_refused() at every pump (pull)"""
    if not s.rid and not s.extra:
        return s
    inc = s.cl_inc
    if m('server-zero-on-bad-status') and not s.have:   # sub_link_server() is 0 when have_status == 0 (L4)
        inc = 0
    if m('owner-reads-mirror') and s.down:               # sub_link_server() is 0 while the link is down (L4)
        inc = 0
    if s.refused and m('link-refused-keeps-owed'):
        return s
    if s.refused or (s.rid and inc != s.rsrv):
        x = end_rec(s) if s.rid else s
        return replace(x, extra=())
    return s


def le_reduce(s):
    """the one evidence reducer, by (op, bus state, result) (live_edit.c le_reduce)"""
    op, tk, v, _ = s.out
    r = s.ores
    kind, why = r[0], (r[1] if len(r) > 1 else '')
    s = replace(s, out=(), ores=())
    if op == 'XE':                                              # mutant begin-while-owed: an older record's CANCEL
        if kind == 'DONE' or (kind == 'REFUSED' and why in ('STALE', 'PLAYBACK', 'NO_ENGINE')):
            return replace(s, extra=s.extra[1:])
        return s
    if op == 'B':
        if kind == 'DONE':
            if m('value0-from-status'):                         # keep value0 (read from STATUS), conf 0
                return replace(s, adm=1, conf=0)
            # the admitted value; bdplay holds it exactly for sync; GREEN's base level may be one no percent names
            return replace(s, adm=1, val=r[1], vsrc='b',
                           conf=int(s.rpar == SYNC or (m('green-trusts-base') and s.rpar == GREEN)))
        if kind == 'LOST':                                      # admitted or not: unknown, a CANCEL decides
            x = replace(s, adm=1, closing='l')
            return replace(x, wres=('L', s.rid)) if win_of_rec(s) and not s.closing else x
        return end_rec(s)                                       # REFUSED (any), ABANDONED: never admitted (C1-C5)
    if op == 'P':
        if kind == 'DONE':
            return replace(s, conf=int(v == s.val))
        if kind == 'REFUSED' and why in ('STALE', 'PLAYBACK'):
            return end_rec(s)
        x = replace(s, conf=0)                                  # NO_ENGINE, BAD_PATH, ABANDONED, LOST: not applied
        return replace(x, wc=0) if s.wc else x                  # the OK that wanted it is answered "not saved"
    if op == 'L':
        if kind == 'TERM':
            if why == 'APPLIED':
                return replace(s, val=r[2], vsrc='l', conf=1)
            if m('line-stale-ends') and why == 'STALE':
                return end_rec(s)
            if m('line-aborted-ends') and why == 'ABORTED':
                return end_rec(s)
            return replace(s, conf=0)                           # REFUSED, STALE (the 2 s timeout), ABORTED: owned
        if kind == 'REFUSED' and why in ('STALE', 'PLAYBACK'):
            return end_rec(s)
        return replace(s, conf=0)                               # LOST, REFUSED(NO_ENGINE, BAD_PATH), ABANDONED
    if op == 'C':
        if kind == 'TERM':
            return end_rec(s, 'A') if why == 'APPLIED' else s
        if kind == 'REFUSED' and why in ('STALE', 'PLAYBACK'):
            return end_rec(s)
        if m('commit-lag-ends') and kind == 'REFUSED':
            return end_rec(s)
        return replace(s, wc=0, conf=0)                         # LAG, NO_ENGINE, IO_ERROR, BAD_PATH, ABANDONED, LOST
    if op == 'X':
        ending = ('STALE', 'NO_ENGINE') if m('playback-refused-owed') else ('STALE', 'PLAYBACK', 'NO_ENGINE')
        if kind == 'DONE' or (kind == 'REFUSED' and why in ending):
            return end_rec(s)
        if m('playback-refused-owed') and kind == 'REFUSED' and why == 'PLAYBACK':
            return s                                            # a PLAYBACK refusal owed again, uncounted
        if kind == 'REFUSED' and why in ('BAD_PATH', 'NEG'):
            return end_rec(s, log=True)
        if kind == 'REFUSED':                                   # an unexpected refusal: at most two
            if m('uncapped-cancel'):                            # owed again, without a bound
                return replace(s, crefs=1)
            if s.crefs + 1 >= 2:
                return end_rec(s, log=True)
            return replace(s, crefs=s.crefs + 1)
        if m('abandon-forgets') and kind == 'ABANDONED':
            return end_rec(s)
        return s                                                # ABANDONED, LOST: owed again
    raise ValueError(op)


def le_send(s):
    """the next op of the record, one at a time; nothing while the link is not ready or refuses locally (L5)"""
    if s.out or s.down or s.refused or s.blocked:
        return s
    if m('send-blocked-by-bad-status') and not s.have:          # sub_link_send gated on sub_link_up (L4, L5)
        return s
    if s.extra:
        eid, par, ep = s.extra[0]
        return replace(s, queued=s.queued + (('Q', 'X', eid, par, ep, 0, s.next_tk, 0),), out=('XE', s.next_tk, 0, eid),
                       next_tk=s.next_tk % 6 + 1)
    if not s.rid or not s.adm:
        return s
    op, v = None, 0
    if s.closing:
        op = 'X'
        if win_of_rec(s) and s.closing == 'e':
            s = replace(s, foreign=1)
    elif s.wp:
        op, v, s = 'P', s.val, replace(s, wp=0)
    elif s.wl:
        op, v, s = 'L', 1, replace(s, wl=0)
    elif s.wc:
        if m('commit-value-from-status'):                      # sub_link.c: the COMMIT's value from STATUS
            if not s.have:
                return s
            op, v, s = 'C', s.view[5], replace(s, wc=0)
        elif not s.conf:
            op, v = 'P', s.val                                  # the value bdplay holds is not known: PREVIEW first
        else:
            op, v, s = 'C', s.val, replace(s, wc=0)
    if op is None:
        return s
    if op == 'X':
        v = 0
    src = int(op in ('P', 'C') and s.vsrc == 's')
    return replace(s, queued=s.queued + (('Q', op, s.rid, s.rpar, s.rep, v, s.next_tk, src),), out=(op, s.next_tk, v, s.rid),
                   next_tk=s.next_tk % 6 + 1)


def le_pump(s):
    s = le_link_check(s)
    if m('retire-on-status') and s.rid and s.adm and not s.out and s.have and not owned_by_view(s):
        s = end_rec(s)                                          # the old rule (sub_link.c's sy core, picker.c's GREEN)
    if s.out and s.ores and s.ores[0] in FINAL:
        s = le_reduce(s)
        s = le_link_check(s)
    return le_send(s)


def le_begin(s, kind):
    """ub_edit_begin: only with no record (BEGIN held, depth 1), a ready link and a decoded STATUS of this incarnation"""
    eid = s.next_id
    s = replace(s, rid=eid, rpar=kind, rep=s.view[3], rsrv=s.cl_inc, adm=0, val=s.view[5], vsrc='s', conf=0, wp=0, wl=0, wc=0,
                closing='', crefs=0, wres=(), next_id=eid + 1)
    return replace(s, queued=s.queued + (('Q', 'B', eid, kind, s.rep, 0, s.next_tk, 0),), out=('B', s.next_tk, 0, eid),
                   next_tk=s.next_tk % 6 + 1)


def le_end(s, par, eid):
    """ub_edit_end(param, id): only the record of that param and id; then the pump at once"""
    if s.rid and ((s.rpar == par and s.rid == eid) or m('end-unscoped')) and not s.closing:
        s = replace(s, closing='e', wp=0, wl=0, wc=0)
    return le_pump(s)


# ================================================================ the owner before (CUR: sub_link.c sy core, picker.c GREEN)
def owned_by_view(s):
    return s.rid and s.view[0] == s.rid and s.view[1] == s.rpar and s.view[2] != NONE


def cur_up(s):
    return s.have and not s.down and not s.refused                  # L4 sub_link_up (sub_link.c)


def settle_cur(s):
    """sub_link.c sy_end/sy_settle and picker.c brightness_settle/brightness_pump"""
    if s.out and s.ores and s.ores[0] in FINAL:
        op = s.out[0]
        r = s.ores
        applied = r[0] == 'DONE' or (r[0] == 'TERM' and r[1] == 'APPLIED')
        s = replace(s, out=(), ores=())
        owned = cur_up(s) and owned_by_view(s)
        if op == 'B':
            s = replace(s, adm=int(applied))
            if not applied:
                s = replace(s, rid=0, wres=('L', s.rid) if win_of_rec(s) else s.wres)
        elif op == 'C':
            if r[0] in ('REFUSED', 'ABANDONED') and owned:
                s = replace(s, wx=1 if s.cir else s.wx)
            elif applied:
                s = replace(s, adm=0, rid=0, wres=('A', s.rid) if win_of_rec(s) else s.wres)
            else:
                s = replace(s, adm=0, rid=0, wres=('L', s.rid) if win_of_rec(s) else s.wres)
            s = replace(s, cir=0)
        elif op == 'X':
            if r[0] == 'ABANDONED' and owned:
                s = replace(s, wx=1)
            elif r[0] == 'REFUSED' and owned and s.rpar == GREEN:
                s = replace(s, wx=1)                            # picker.c
            else:
                s = replace(s, adm=0, rid=0, wx=0)
    if not s.rid or s.out:
        return s
    gone = replace(s, adm=0, rid=0, wx=0, wc=0, cir=0, wres=('L', s.rid) if win_of_rec(s) else s.wres)
    if not cur_up(s) or s.cl_inc != s.rsrv or s.view[3] != s.rep:   # sub_link.c, picker.c
        return gone
    if s.adm and not owned_by_view(s):                              # sub_link.c, picker.c
        return gone
    return s


def pump_cur(s):
    if s.out or s.queued or not cur_up(s) or s.blocked:            # L5: sub_link_send needs sub_link_up
        return s
    if s.wx:
        if not s.rid:
            return replace(s, wx=0)
        op, v = 'X', 0
        s = replace(s, wx=0)
    elif s.wc:
        if not s.adm:
            return replace(s, wc=0)
        op, v = 'C', s.view[5]                                      # sub_link.c: the COMMIT's value from STATUS
        s = replace(s, wc=0)
    else:
        return s
    return replace(s, queued=(('Q', op, s.rid, s.rpar, s.rep, v, s.next_tk, 0),), out=(op, s.next_tk, v, s.rid),
                   next_tk=s.next_tk % 6 + 1)


# ================================================================ the window (timing.c, picker.c GREEN)
def window_open(s, cfg, kind):
    s = replace(s, win=1, wid=s.next_id, wpar=kind, b_open=s.b_open - 1)
    if cfg.policy == 'CUR':
        eid = s.next_id
        s = replace(s, rid=eid, rpar=kind, rep=s.view[3], rsrv=s.cl_inc, adm=0, val=s.view[5], wres=(), next_id=eid + 1,
                    wx=0, wc=0, cir=0)
        return replace(s, queued=(('Q', 'B', eid, kind, s.rep, 0, s.next_tk, 0),), out=('B', s.next_tk, 0, eid),
                       next_tk=s.next_tk % 6 + 1)
    if m('begin-while-owed') and s.rid and s.closing:
        s = replace(s, extra=s.extra + ((s.rid, s.rpar, s.rep),), rid=0, out=(), ores=())
    return le_begin(s, kind)


def window_teardown(s, cfg, lost=False):
    eid = s.wid
    if lost and s.slot_ph == PREV and s.slot_id == eid and s.inc == s.cl_inc:
        s = replace(s, false_lost=s.false_lost + 1)
    par = s.wpar
    s = replace(s, win=0, wid=0, wpar='', torn=s.torn | {eid}, wres=())
    if cfg.policy == 'CUR':                                     # T2 timing.c, sy_cancel sub_link.c
        if s.rid != eid:
            return s
        if s.wc or (s.out and s.out[0] == 'C'):
            return replace(s, cir=1)
        return replace(s, wx=1)
    if m('cancel-only-if-shown') and s.rid == eid and not (cur_up(s) and owned_by_view(s)) and not (s.out and s.out[0] == 'B'):
        return replace(s, rid=0, adm=0, out=(), ores=())
    return le_end(s, par, eid)


def window_check(s, cfg):
    """the window's tick (T5): its edit ended (applied: closes keeping; else lost), or a decoded STATUS of a newer
    playback (positive evidence)"""
    if not s.win:
        return s
    if s.wres and s.wres[1] == s.wid:
        if s.wres[0] == 'A':
            return replace(s, win=0, wid=0, wpar='', torn=s.torn | {s.wid}, wres=())
        return window_teardown(s, cfg, lost=True)
    if cfg.policy == 'NEW' and s.have and not s.down and s.view[4] == s.cl_inc == s.rsrv and s.rid == s.wid \
            and s.view[3] != s.rep:
        return window_teardown(s, cfg, lost=True)
    return s


def can_act(s, cfg):
    """the window takes OK / a value key / a line key: its edit owned and nothing of it pending (timing_editable)"""
    if not s.win or s.rid != s.wid or not s.adm or s.out or s.wp or s.wl or s.wc or s.wx:
        return False
    return cfg.policy == 'CUR' or not s.closing


# ================================================================ steps
def tick(s, cfg):
    if cfg.policy == 'CUR':
        x = settle_cur(s)
        x = window_check(x, cfg)
        x = settle_cur(x)
        return pump_cur(x)
    x = le_pump(s)                       # hooks.c timer_tick: live_edit_pump() every 100 ms
    x = window_check(x, cfg)
    return le_pump(x)


def steps(s, cfg):
    """(label, kind, state): kind 'sys' a system step, 'ok' the user's OK, 'user' another user step, 'fault'"""
    out = []
    t = tick(s, cfg)
    if t != s:
        out.append(('tick', 'sys', t))
    # ---- the user
    if not s.win and s.b_open > 0 and not s.rid and not s.extra and not s.out and not s.queued and not s.down \
            and not s.refused and not s.blocked and s.have and s.view[4] == s.cl_inc and s.cl_inc == s.inc:
        for k in cfg.kinds:
            out.append(('open ' + k, 'user', window_open(s, cfg, k)))
    if m('begin-while-owed') and not s.win and s.b_open > 0 and s.rid and s.closing and not s.extra and s.have \
            and not s.down and not s.refused:
        for k in cfg.kinds:
            out.append(('open ' + k + ' (owed)', 'user', window_open(s, cfg, k)))
    if can_act(s, cfg):
        x = replace(s, wc=1)
        out.append(('OK', 'ok', pump_cur(x) if cfg.policy == 'CUR' else le_pump(x)))
        if cfg.policy == 'NEW' and s.b_keys > 0:
            x = replace(s, val=1 - s.val if s.val in (0, 1) else 0, vsrc='u', conf=0, wp=1, b_keys=s.b_keys - 1)
            out.append(('key', 'user', le_pump(x)))
        if cfg.policy == 'NEW' and s.b_line > 0 and s.rpar == SYNC:
            out.append(('line key', 'user', le_pump(replace(s, wl=1, b_line=s.b_line - 1))))
    if s.win:
        x = window_teardown(s, cfg)
        out.append(('RETURN', 'user', x if cfg.policy == 'NEW' else pump_cur(x)))
        if s.b_stray > 0 and cfg.policy == 'NEW':
            other = GREEN if s.wpar == SYNC else SYNC
            # a GREEN drop-down closing whose BEGIN the owner never took (held): it has no id (picker.c,
            # options_page.c)
            out.append(('stray end ' + other, 'fault', le_end(replace(s, b_stray=s.b_stray - 1), other, 0)))
    # ---- the link
    if s.queued and not s.c2s and not s.down and not s.refused and s.cl_inc == s.inc:
        out.append(('send', 'sys', replace(s, c2s=s.queued[:1], queued=s.queued[1:])))
    if s.queued and s.b_abandon > 0:                            # B2: given up before it was sent
        q = s.queued[0]
        x = replace(s, queued=s.queued[1:], b_abandon=s.b_abandon - 1)
        out.append(('abandon', 'fault', client_answer(x, ('A', q[1], q[2], q[6], 'ABANDONED'))))
    if s.c2s and not s.down:
        _, op, eid, par, ep, v, tk, src = s.c2s[0]
        x = replace(s, c2s=s.c2s[1:])
        for lab, y in ctl_request(x, cfg, op, eid, par, ep, v, tk, src):
            out.append(('bdplay ' + op + str(eid) + par + (' ' + lab if lab else ''), 'fault' if lab else 'sys', y))
    if s.s2c and not s.down:
        msg = s.s2c[0]
        x = replace(s, s2c=s.s2c[1:])
        if msg[0] == 'ST':
            out.append(('st ' + str(msg[1:]), 'sys', client_status(x, cfg, msg)))
            if s.b_corrupt > 0:
                out.append(('st undecodable', 'fault', client_status(replace(x, b_corrupt=x.b_corrupt - 1), cfg, msg, bad=True)))
            if s.b_drift > 0:
                out.append(('decoder drifts', 'fault', client_status(replace(x, b_drift=0, drift=1), cfg, msg)))
            if any(n[0] == 'ST' for n in x.s2c):
                out.append(('st coalesced', 'sys', x))
        else:
            out.append(('ans ' + str(msg[1:]), 'sys', client_answer(x, msg)))
            if s.b_lost > 0 and s.out and (s.out[0], s.out[1]) == (msg[1], msg[3]):
                out.append(('ans LOST', 'fault', client_answer(replace(x, b_lost=x.b_lost - 1), msg, lost=True)))
    if s.st:
        msg = s.st[0]
        x = replace(s, st=s.st[1:])
        out.append(('st ' + str(msg[1:]), 'sys', client_status(x, cfg, msg)))
        if s.b_corrupt > 0:
            out.append(('st undecodable', 'fault', client_status(replace(x, b_corrupt=x.b_corrupt - 1), cfg, msg, bad=True)))
        if s.b_drift > 0:
            out.append(('decoder drifts', 'fault', client_status(replace(x, b_drift=0, drift=1), cfg, msg)))
        if x.st:
            out.append(('st coalesced', 'sys', x))
    # ---- bdplay's own steps
    if s.commit_pending:
        out.append(('store SAVED', 'sys', ctl_commit_end(s, cfg, SAVED)))
        out.append(('P3 UNKNOWN', 'sys', ctl_commit_end(s, cfg, UNKNOWN)))
    if s.line:                                                  # C12 sync_line_poll
        ok = s.slot_ph == PREV and s.slot_id == s.line_id
        if ok:
            y, r = line_receipt(replace(s, cval=2), 'APPLIED', 2)
            out.append(('line applied', 'sys', emit(y, cfg, receipts=(r,))))
            y, r = line_receipt(s, 'REFUSED')
            out.append(('no line there', 'sys', emit(y, cfg, receipts=(r,), status=False)))
        y, r = line_receipt(s, 'STALE')
        out.append(('line timeout 2 s' if ok else 'line stale', 'sys', emit(y, cfg, receipts=(r,), status=False)))
        if s.b_abortdef > 0:                                    # C13 controller.c: ABORTED, the edit untouched
            y, r = line_receipt(replace(s, b_abortdef=0), 'ABORTED')
            out.append(('line ABORTED (pending without holder)', 'fault', emit(y, cfg, receipts=(r,), status=False)))
    if s.b_play > 0 and not s.ending:
        out.append(('life ends', 'fault', replace(s, ending=1, b_play=s.b_play - 1)))
    if s.ending:                                                # C18 ctl_settle, then the epoch moves
        y, rec = ctl_revert(s, cfg)
        out.append(('ctl_settle', 'sys', emit(replace(y, ending=0, play=s.play + 1), cfg, receipts=rec)))
    if s.b_noavail > 0 and not s.noavail:
        out.append(('brightness unavailable', 'fault', replace(s, noavail=1, b_noavail=s.b_noavail - 1)))
    if s.noavail:
        out.append(('brightness available', 'sys', emit(replace(s, noavail=0), cfg)))
    if s.b_block > 0 and not s.blocked:
        out.append(('send refused locally', 'fault', replace(s, blocked=1, b_block=s.b_block - 1)))
    if s.blocked:
        out.append(('queue drains', 'sys', replace(s, blocked=0)))
    if s.b_src > 0 and s.slot_ph != COMM and not s.ending:      # C20: a new source / engine start, same playback
        y = replace(s, b_src=s.b_src - 1, cval=1 - s.cval if s.cval in (0, 1) else 0, raw=0)
        if y.slot_ph == PREV:                                   # (sync), via (GREEN)
            y = replace(y, ctl_ended=y.ctl_ended | {y.slot_id}, slot_id=0, slot_par='', slot_ph=NONE)
        out.append(('new source or engine', 'fault', emit(y, cfg)))
    if s.b_refsame > 0 and not s.refused and not s.down:        # B8 E_ROLE from the same bdplay: our connection ends
        y, rec = ctl_revert(replace(s, b_refsame=0, refused=1, queued=(), c2s=(), s2c=(), st=()), cfg)   # C19
        y = replace(y, s2c=(), st=())
        if s.out:
            lost = 'ABANDONED' if any(q[6] == s.out[1] for q in s.queued) else 'LOST'
            y = replace(y, ores=(lost, 'NEG') if lost == 'ABANDONED' else ('LOST',))
        out.append(('link refused (same bdplay)', 'fault', y))
    if s.refused and (s.s2c or s.st or s.c2s):                  # nothing reaches a refused link
        out.append(('connection gone', 'sys', replace(s, s2c=(), st=(), c2s=())))
    if s.b_detach > 0 and not s.down and not s.refused:         # C19: DETACHED reverts; the link resumes, replays
        y, rec = ctl_revert(replace(s, b_detach=s.b_detach - 1), cfg)
        out.append(('detach+resume', 'fault', emit(y, cfg, receipts=rec)))
    if s.b_resume > 0 and not s.down and not s.refused:         # B9: a superseding HELLO, no DETACHED: the edit stays
        out.append(('link down (same bdplay)', 'fault', replace(s, down=1, b_resume=s.b_resume - 1)))
    if s.down:
        out.append(('link up (resumed)', 'sys', replace(s, down=0)))
    if s.b_restart > 0 and not s.refused:
        x = replace(s, b_restart=s.b_restart - 1, inc=s.inc + 1, play=1, ending=0, line=0, line_tk=0, line_id=0,
                    ctl_ended=s.ctl_ended | ({s.slot_id} if s.slot_ph else set()), slot_id=0, slot_par='',
                    slot_ph=NONE, commit_pending=0, commit_tk=0, saved=0, cval=0, raw=0, c2s=(), s2c=(), st=(), down=0)
        out.append(('bdplay restart', 'fault', x))
        if s.b_refuse > 0:                                       # B8: another build answers: refused for good
            y = replace(x, b_refuse=0, refused=1, queued=())
            if s.out:
                lost = 'ABANDONED' if any(q[6] == s.out[1] for q in s.queued) else 'LOST'
                y = replace(y, ores=(lost, 'NEG') if lost == 'ABANDONED' else ('LOST',))
            out.append(('bdplay restart, link refused', 'fault', y))
    if s.cl_inc != s.inc and not s.refused:                     # L1 on_link(READY, resumed 0), B7 incarnation_end
        x = replace(s, cl_inc=s.inc, have=0, view=(s.view[0], s.view[1], s.view[2], s.view[3], s.view[4], s.view[5]))
        if x.out:
            lost = 'ABANDONED' if any(q[6] == x.out[1] for q in x.queued) else 'LOST'
            x = replace(x, ores=(lost,))
        x = replace(x, queued=())                               # sub_link.c abandons the QUEUED
        out.append(('link up (new engine)', 'sys', emit(x, cfg)))
    return out


def quiescent(s):
    return (not s.queued and not s.c2s and not s.s2c and not s.st and not s.out and not s.rid and not s.extra
            and not s.commit_pending and not s.line and not s.win and not s.ending and not s.down and not s.wx
            and not s.blocked)


def check(s):
    bad = []
    if s.slot_ph == PREV:
        bad.append(f'I1 NO-ORPHAN: bdplay holds edit {s.slot_id}{s.slot_par} in PREVIEW with no window')
    lost = (s.admitted & s.torn) - s.cancelled - s.ctl_ended
    if lost:
        bad.append(f'I2 NO-LOST-CANCEL: edit(s) {sorted(lost)} admitted, torn down, never cancelled at bdplay')
    return bad


def owes(s):
    return (1 if s.rid and (s.closing or s.wx or s.cir) else 0) + len(s.extra)


def explore(cfg, limit=2500000):
    MUT[0] = cfg.mut
    if not cfg.ctl:
        cfg = replace(cfg, ctl='new' if cfg.policy == 'NEW' else 'old')
    s0 = S(b_open=cfg.windows, b_keys=cfg.keys, b_line=cfg.line, b_corrupt=cfg.corrupt, b_drift=cfg.drift,
           b_abandon=cfg.abandon, b_lost=cfg.lost, b_lag=cfg.lag, b_raw=cfg.raw, b_noavail=cfg.noavail,
           b_cfail=cfg.cfail, b_play=cfg.play, b_detach=cfg.detach, b_resume=cfg.resume, b_restart=cfg.restart,
           b_refuse=cfg.refuse, b_block=cfg.block, b_stray=cfg.stray, b_abortdef=cfg.abortdef, b_src=cfg.src, b_refsame=cfg.refsame)
    index = {s0: 0}
    order = [s0]
    parent = [None]
    succ = []
    q = deque([0])
    cut = False
    while q:
        i = q.popleft()
        nx = []
        for label, kind, t in steps(order[i], cfg):
            j = index.get(t)
            if j is None:
                if len(order) >= limit:
                    cut = True
                    continue
                j = len(order)
                index[t] = j
                order.append(t)
                parent.append((i, label))
                q.append(j)
            nx.append((j, kind))
        succ.append(nx)
    n = len(order)
    while len(succ) < n:
        succ.append([])
    first = {}
    v12 = [i for i, s in enumerate(order) if quiescent(s) and check(s)]
    if v12:
        first['I1/I2'] = (v12[0], check(order[v12[0]]))

    def back(target, allowed):
        pred = [[] for _ in range(n)]
        for i, nxs in enumerate(succ):
            for j, k in nxs:
                if k in allowed:
                    pred[j].append(i)
        good = [False] * n
        dq = deque(i for i in range(n) if target(order[i]))
        for i in dq:
            good[i] = True
        while dq:
            j = dq.popleft()
            for i in pred[j]:
                if not good[i]:
                    good[i] = True
                    dq.append(i)
        return good
    good3 = back(quiescent, ('sys', 'ok', 'user', 'fault'))
    stuck = [i for i in range(n) if not good3[i]]
    dead = [i for i in range(n) if not succ[i] and not quiescent(order[i])]
    deep = [i for i, s in enumerate(order) if owes(s) > 1]
    if cfg.policy == 'NEW':
        # the window's record ended and bdplay holds no PREVIEW (user steps are not edges here, so no other edit opens)
        good5 = back(lambda s: not (s.win and s.rid == s.wid) and s.slot_ph != PREV, ('sys', 'ok'))
        unsav = [i for i, s in enumerate(order) if s.win and s.rid == s.wid and s.adm and not s.closing and not good5[i]]
    else:
        unsav = []
    foreign = [i for i, s in enumerate(order) if s.foreign]
    spur = [i for i, s in enumerate(order) if s.spur]
    wrong = [i for i, s in enumerate(order) if s.wrongval]
    if cut:
        stuck, dead, unsav = [], [], []
    if stuck:
        first['I3'] = (stuck[0], [f'I3 PROGRESS: {len(stuck)} state(s) can never become quiescent'
                                  + (f', {len(dead)} with no step at all' if dead else '')])
    if deep:
        first['I4'] = (deep[0], [f'I4 OWED-DEPTH: {len(deep)} state(s) owe more than one CANCEL'])
    if unsav:
        first['I5'] = (unsav[0], [f'I5 SAVE-REACHABLE: {len(unsav)} state(s) with a window open on its edit can never '
                                  f'end it by OK and system steps alone'])
    if foreign:
        first['I6'] = (foreign[0], [f'I6 NO-FOREIGN-CANCEL: {len(foreign)} state(s) after a CANCEL of an open window\'s edit'])
    if wrong:
        first['I8'] = (wrong[0], [f'I8 VALUE-INTENT: {len(wrong)} state(s) after a PREVIEW or COMMIT of a value nobody '
                                  f'chose and bdplay did not hold'])
    if spur:
        first['I7'] = (spur[0], [f'I7 VALUE-EXACT: {len(spur)} state(s) after a COMMIT refused for a lag the owner caused'])

    def trace(i):
        out = []
        while parent[i] is not None:
            p, label = parent[i]
            out.append(label)
            i = p
        return list(reversed(out))
    verdict = {k: ('VIOLATED' if k in first else 'holds') for k in ('I1/I2', 'I3', 'I4', 'I5', 'I6', 'I7', 'I8')}
    if cfg.policy == 'CUR':
        verdict['I5'] = verdict['I6'] = verdict['I7'] = verdict['I8'] = 'n/a'
    if cut:
        verdict['I3'] = verdict['I5'] = 'n/a(cut)'
    violated = sorted(k for k, v in verdict.items() if v == 'VIOLATED')
    want = sorted(x for x in cfg.expect.split(',') if x)
    res = {'name': cfg.name, 'policy': cfg.policy, 'ctl': cfg.ctl, 'kinds': cfg.kinds, 'mut': cfg.mut, 'states': n,
           'complete': not cut, **verdict, 'I1I2_states': len(v12), 'I3_states': len(stuck), 'deadlocks': len(dead),
           'max_owe': max(owes(s) for s in order), 'false_lost_states': sum(1 for s in order if s.false_lost),
           'logged_states': sum(1 for s in order if s.logged), 'expect': want, 'as_expected': violated == want and not cut,
           'first': [], 'trace': []}
    if first:
        k = sorted(first)[0]
        i, b = first[k]
        res['first'] = b
        res['trace'] = trace(i)
    return res


A = dict
CONFIGS = [
    # ---- the code before the owner (CUR: sub_link.c's sy core, picker.c's GREEN) and the old controller answers
    Cfg('cur-bad-unknown', 'CUR', bad_unknown=True, expect='I1/I2'),          # the device failure (STATUS reader drift)
    Cfg('cur-bad-unknown-green', 'CUR', kinds='SG', bad_unknown=True, expect='I1/I2'),
    Cfg('cur-corrupt1', 'CUR', kinds='SG', corrupt=1, expect='I1/I2'),          # any undecodable STATUS
    Cfg('cur-lost1', 'CUR', lost=1, expect='I1/I2'),                            # a BEGIN answer LOST
    Cfg('cur-resume-keep', 'CUR', kinds='SG', resume=1, expect='I1/I2'),        # B9 + L4: a reconnect to the same bdplay
    Cfg('cur-play-detach', 'CUR', kinds='SG', play=1, detach=1),
    Cfg('cur-restart', 'CUR', kinds='SG', restart=1),
    # ---- one mutant per rule of the owner: each reverts one rule (or injects the defect named)
    Cfg('mut-playback-refused-owed', 'NEW', kinds='S', play=1, detach=1, mut='playback-refused-owed', expect='I3'),
    Cfg('mut-commit-lag-ends', 'NEW', kinds='S', lag=1, mut='commit-lag-ends', expect='I1/I2,I5'),
    Cfg('mut-begin-while-owed', 'NEW', kinds='SG', windows=3, mut='begin-while-owed', expect='I4'),
    Cfg('mut-retire-on-status', 'NEW', kinds='G', ordered=False, mut='retire-on-status', expect='I1/I2'),
    Cfg('mut-cancel-only-if-shown', 'NEW', kinds='S', corrupt=1, mut='cancel-only-if-shown', expect='I1/I2'),
    Cfg('mut-abandon-forgets', 'NEW', kinds='S', abandon=1, mut='abandon-forgets', expect='I1/I2'),
    Cfg('mut-send-blocked-by-bad-status', 'NEW', kinds='S', corrupt=1, mut='send-blocked-by-bad-status',
        expect='I3,I5'),                                                        # sends gated on a decoded STATUS
    Cfg('mut-server-zero-on-bad-status', 'NEW', kinds='S', corrupt=1, mut='server-zero-on-bad-status',
        expect='I1/I2'),                                                        # the incarnation read as 0 without STATUS
    Cfg('mut-value0-from-status', 'NEW', kinds='SG', src=1, mut='value0-from-status', expect='I8'),
    Cfg('mut-line-stale-ends', 'NEW', kinds='S', line=1, mut='line-stale-ends', expect='I1/I2,I5'),
    Cfg('mut-line-aborted-ends', 'NEW', kinds='S', line=1, abortdef=1, play=1, mut='line-aborted-ends',
        expect='I1/I2,I5'),                                                     # a LINE ABORTED keeps the edit
    Cfg('mut-commit-value-from-status', 'NEW', kinds='S', drift=1, keys=1, mut='commit-value-from-status',
        expect='I5'),
    Cfg('mut-unsplit-controller', 'NEW', kinds='SG', ctl='old', noavail=1, play=1, expect='I1/I2,I5'),
    Cfg('mut-owner-reads-mirror', 'NEW', kinds='S', resume=1, mut='owner-reads-mirror', expect='I1/I2'),
    Cfg('mut-uncapped-cancel', 'NEW', kinds='G', cdefect=True, mut='uncapped-cancel', expect='I3'),
    Cfg('mut-link-refused-keeps-owed', 'NEW', kinds='S', restart=1, refuse=1, mut='link-refused-keeps-owed',
        expect='I3,I5'),
    Cfg('mut-end-unscoped', 'NEW', kinds='S', stray=1, mut='end-unscoped', expect='I6'),
    Cfg('mut-green-trusts-base', 'NEW', kinds='G', raw=1, mut='green-trusts-base', expect='I7'),
]
# each mutant's configuration again with the owner's rules and the new controller answers: it must hold everywhere
# (the twin of mut-uncapped-cancel runs under the defect injection "every GREEN CANCEL refused, the edit kept", which
# the controller cannot do (C15): the owner's cap ends the record after two refusals and logs it; I1 is the stated
# residual of the CANCEL exception)
CONFIGS += [replace(c, name='twin-' + c.name[4:], mut='', ctl='', expect='I1/I2' if c.cdefect else '') for c in CONFIGS
            if c.name.startswith('mut-')]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--trace')
    ap.add_argument('--only')
    a = ap.parse_args()
    todo = [c for c in CONFIGS if (not a.trace or c.name == a.trace) and (not a.only or re.search(a.only, c.name))]
    bad = []
    states = 0
    for c in todo:
        r = explore(c)
        states += r['states']
        if not r['as_expected']:
            bad.append(c.name)
            print(f"live_edit_model_test: {c.name}: violated {[k for k in ('I1/I2', 'I3', 'I4', 'I5', 'I6', 'I7', 'I8') if r[k] == 'VIOLATED']}"
                  f", expected {r['expect']}{'' if r['complete'] else ' (cut)'}")
        if r['first'] and (a.trace or not r['as_expected']):
            print('   ', '; '.join(r['first']))
            print('    trace:', ' -> '.join(r['trace'] if a.trace else r['trace'][-16:]))
    if bad:
        print(f"live_edit_model_test FAILED: {len(bad)} of {len(todo)} configurations not as declared: {', '.join(bad)}")
        return 1
    print(f"live_edit_model_test passed: {len(todo)} configurations as declared, every run complete ({states} states: "
          f"{sum(1 for c in todo if c.policy == 'CUR')} of the code before the owner, "
          f"{sum(1 for c in todo if c.name.startswith('mut-'))} mutants caught, {sum(1 for c in todo if c.name.startswith('twin-'))} twins hold)")
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
