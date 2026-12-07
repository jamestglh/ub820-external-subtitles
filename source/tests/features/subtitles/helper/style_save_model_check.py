#!/usr/bin/env python3
"""style_save_model_check: an exhaustive state-space check of a subtitle look save, with
Helper's modules: engage's style owner (features/subtitles/helper/style_owner.h), the store's flush of each document,
the room's bus client and the room (features/subtitles/ui/room.c), bdplay's GREEN. Pure Python, no build, no device.
Run by tests/run_tests.py (job style_save_model_check).

What it covers, honestly: it executes a model of the code (shape S), not the
code. Every action names the function it mirrors; the C code's agreement with each rule is the business of
style_owner_test (S11), green_two_hop_test (G1o-G1q) and room_ui_test (the shape-S cases), each with a C mutant. This
file holds the small configurations only (each explored completely within the caps; a cut run fails): rules S pass,
today's code before shape S (CUR) fails, and each rule's mutant (S with that one rule as before) fails on the
configuration that shows it.

Invariants:
  I1s  a target write that keeps no .before copy over present stick bytes T that differ from the frozen document needs
       T among the bytes the document's client read;
  I3   that write puts no value away that it may not: equal, an ancestor of the new value, or two Helper edits made
       without seeing each other (a value Helper did not write may only be replaced by an edit that saw it);
  I2   at quiescence no key of the stick holds a value an edit replaced knowingly, and a document with edits exists
       (I2' after a stick swap: the edits made since the current stick was attached); GREEN edits that only a dead
       engage held, and no room still holds, are the restart residual, counted apart;
  P    from every state the fair schedule reaches quiescence, and a readable look is never left locked;
  O1-join  a GREEN commit's publication never moves the generation its join records.

    python style_save_model_check.py               the test (rules S, CUR, every mutant on its configuration)
    python style_save_model_check.py CONFIG RULES  one run (RULES: S, CUR or a mutant name)
"""
import sys, time, hashlib
from collections import deque


# ---- the guard: a time cap, a state limit and (where psutil tells) a memory cap; a cut run is never PASS ----------
class Cut(BaseException):
    pass


class Guard:
    def __init__(self, mem_cap_gb=2.0, time_cap_s=120.0):
        self.cap = int(mem_cap_gb * (1 << 30)); self.time_cap = time_cap_s; self.t0 = time.monotonic(); self.peak = 0
        try:
            import psutil
            self._rss = psutil.Process().memory_info
        except ImportError:                            # without psutil the time and state caps still hold
            self._rss = None

    def check(self, states=0):
        if self._rss is not None:
            cur = self._rss().rss; self.peak = max(self.peak, cur)
            if cur > self.cap:
                raise Cut('memory cap at %d states' % states)
        if time.monotonic() - self.t0 > self.time_cap:
            raise Cut('time cap at %d states' % states)
        return self.peak


GUARD = Guard()
GIB = 1 << 30


def _enc(x, out):
    """Canonical bytes of a state: sets sorted, types tagged (1, True, '1' and (1,) differ)."""
    t = type(x)
    if x is None:
        out.append(b'N')
    elif t is bool:
        out.append(b'T' if x else b'F')
    elif t is int:
        out.append(b'i%d;' % x)
    elif t is str:
        b = x.encode('utf-8'); out.append(b's%d:' % len(b)); out.append(b)
    elif t is tuple or t is list:
        out.append(b'(' if t is tuple else b'[')
        for v in x:
            _enc(v, out)
        out.append(b')')
    elif t is frozenset or t is set:
        out.append(b'{'); out.extend(sorted(_bytes(v) for v in x)); out.append(b'}')
    else:
        raise TypeError('no canonical encoding for %s' % t.__qualname__)


def _bytes(x):
    out = []; _enc(x, out); return b''.join(out)


def digest(state, size=16):
    return int.from_bytes(hashlib.blake2b(_bytes(state), digest_size=size).digest(), 'little')


L, Y = 0, 1                                   # the look, Your style
UNK, ABS, HSH = 'U', 'A', 'H'                 # BASE_UNKNOWN, BASE_ABSENT, BASE_HASH
EMPTY = (0, 0, 0)                             # rm_doc_new: the room's new document (no key set)
KL, KH, KS = 0, 1, 2                          # look keys: preset/look key, HDR brightness, SDR (base) brightness
W_L, W_Y, W_C = 1, 2, 4                       # UB_STYLE_W_LOOK/YOURS/CLASSIC
DONE, REFUSED, BUSY, LOST, ABANDONED, UNKNOWN = 'DONE', 'REFUSED', 'BUSY', 'LOST', 'ABANDONED', 'UNKNOWN'
STALE, R_BLOB = 'STALE', 'R_BLOB'

# ---- rule sets --------------------------------------------------------------------------------------------
S_RULES = dict(
    admit='pub',            # S: base from the one publication record; CUR: 'cut' (view_generation/pub_gen, SO:297)
    promote='clean',        # S: promotion only with nothing pending; CUR: 'always' (SO:158)
    lag_busy=True,          # BUSY while a named document's blob is due (SO:275), kept in S
    green_move=True,        # recovery moves GREEN's generation (SO:546-551), kept in S
    green_recover_put=True, # S: GREEN's own successful put that ends a lag moves GREEN too; CUR: only the step
    green_scoped=True,      # one GREEN record per scope; CUR: one record (SO:67)
    yours_unknown=True,     # Your style's committed base is always unknown (rule D); CUR: as the look (SO:297)
    known_bump=True,        # a change of what readers see always has a new generation (T9); CUR: none (SO:172)
    base_on_done=False,     # CUR: DONE moves the room's base (RO:609) and generation (RO:607)
    yours_guard=False,      # CUR: the rebase keeps the base while Your style waits (RO:1535)
    unchanged_moves=True,   # S: the rebase's unchanged-bytes branch moves the base too; CUR: not (RO:1528)
    unknown_terminal=False, # CUR: the room takes UNKNOWN as final and drops its blobs (RO:567, :576)
    epoch_pair=True,        # S: the request's base is paired with the epoch it was read in; CUR: topic epoch (RO:548)
    pair_keys=True,         # S: change detection on (epoch, generation) (F6); CUR: generation alone (RO:1518,1521,1552)
    r1b=True,               # S: after DONE{g} the next request waits for a read snapshot >= g (R1b)
    unlock=True,            # S: a locked look unlocks on the first readable snapshot while Classic is dirty (R4)
    c1=True,                # S r2 (C1): a rebase whose draft and the new look changed the same key keeps the base
    r5=True,                # S r2 (C2, R5): parts engage admitted but the topic never showed SAVED are sent again
                            # to a new engage, merged from the look they were made from
    r5_keys=False,          # the rejected alternative (mutant m-r5-stick-wins): R5's merge leaves every key the new
                            # look changed since `pre` to the stick; S: the room's value goes out, a conflict holds the
                            # base (R1c), so the stick's bytes are kept as .before
    r5_all=True,            # X1: R5's re-send keeps the room's whole document; any difference from the new engage's
                            # look holds the base (mutant m-r5-own-changes: only the room's own changes since `pre`)
)
CUR_RULES = dict(admit='cut', promote='always', lag_busy=True, green_move=True, green_recover_put=False,
                 green_scoped=False,
                 yours_unknown=False, known_bump=False, base_on_done=True, yours_guard=True, unchanged_moves=False,
                 unknown_terminal=True, epoch_pair=False, pair_keys=False, r1b=False, unlock=False, c1=False,
                 r5=False, r5_keys=False, r5_all=False)
MUTANTS = {
    'm-admit-cut': dict(admit='cut'),
    'm-promote-always': dict(promote='always'),
    'm-no-lag-busy': dict(lag_busy=False),
    'm-no-green-move': dict(green_move=False),
    'm-green-put-no-move': dict(green_recover_put=False),
    'm-green-single': dict(green_scoped=False),
    'm-yours-like-look': dict(yours_unknown=False),
    'm-no-known-bump': dict(known_bump=False),
    'm-base-on-done': dict(base_on_done=True),
    'm-yours-guard': dict(yours_guard=True),
    'm-unchanged-keeps': dict(unchanged_moves=False),
    'm-unknown-terminal': dict(unknown_terminal=True),
    'm-epoch-unpaired': dict(epoch_pair=False),
    'm-gen-only-keys': dict(pair_keys=False),
    'm-no-r1b': dict(r1b=False),
    'm-no-unlock': dict(unlock=False),
    'm-no-c1': dict(c1=False),
    'm-no-r5': dict(r5=False),
    'm-r5-stick-wins': dict(r5_keys=True, r5_all=False),
    'm-r5-own-changes': dict(r5_all=False),
    # pairs: a rule whose single mutant another rule masks (section 6.4)
    'm-base-on-done+no-r1b': dict(base_on_done=True, r1b=False),
    'm-no-unlock+no-r5': dict(unlock=False, r5=False),
}

# ---- configurations (budgets of each perturbation and user action) --------------------------------------------
CONFIGS = {
    # the quick configuration, ported as a test under source/tests/
    'quick':   dict(room=2, green=1, stash=0, classic=0, putfail=1, wfail=0, swap=0, restart=0, unknown=0),
    'green2':  dict(room=1, green=2, stash=0, classic=0, putfail=1, wfail=0, swap=0, restart=0, unknown=0),
    'yours':   dict(room=1, green=1, stash=1, classic=0, putfail=0, wfail=0, swap=0, restart=0, unknown=0),
    'yoursf':  dict(room=1, green=0, stash=1, classic=0, putfail=1, wfail=0, swap=1, restart=0, unknown=0),
    'swap':    dict(room=1, green=1, stash=0, classic=0, putfail=1, wfail=0, swap=2, restart=0, unknown=0),
    'restart': dict(room=1, green=1, stash=0, classic=1, putfail=0, wfail=0, swap=0, restart=1, unknown=0),
    'busy':    dict(room=2, green=0, stash=0, classic=0, putfail=1, wfail=1, swap=0, restart=0, unknown=1),
    'lock':    dict(room=1, green=0, stash=0, classic=1, putfail=1, wfail=0, swap=0, restart=1, unknown=0),
    'stashf':  dict(room=1, green=1, stash=1, classic=0, putfail=1, wfail=0, swap=0, restart=0, unknown=0),
    'swap1':   dict(room=1, green=1, stash=0, classic=0, putfail=1, wfail=0, swap=1, restart=0, unknown=0),
    'absent0': dict(room=1, green=0, stash=0, classic=1, putfail=1, wfail=0, swap=0, restart=0, unknown=0, absent=1),
    'absent1': dict(room=1, green=0, stash=1, classic=1, putfail=1, wfail=0, swap=0, restart=0, unknown=0, absent=1),
    'absent2': dict(room=1, green=0, stash=1, classic=1, putfail=1, wfail=0, swap=1, restart=0, unknown=0, absent=1),
    'absent':  dict(room=1, green=1, stash=1, classic=1, putfail=1, wfail=0, swap=1, restart=0, unknown=0, absent=1),
    # Bounds: two swaps and an absent look with a swap, in configurations that finish
    'swap2r':  dict(room=1, green=0, stash=0, classic=0, putfail=0, wfail=0, swap=2, restart=0, unknown=0),
    'swap2p':  dict(room=1, green=0, stash=0, classic=0, putfail=1, wfail=0, swap=2, restart=0, unknown=0),
    'abswap':  dict(room=1, green=0, stash=0, classic=1, putfail=0, wfail=0, swap=1, restart=0, unknown=0, absent=1),
    'abswaps': dict(room=1, green=0, stash=1, classic=0, putfail=0, wfail=0, swap=1, restart=0, unknown=0, absent=1),
    'swap2g':  dict(room=1, green=1, stash=0, classic=0, putfail=0, wfail=0, swap=2, restart=0, unknown=0),
    # r2: C1 with GREEN (a held base and GREEN's re-application), R5 without a stick write and with Your style
    'c1g':     dict(room=2, green=1, stash=0, classic=0, putfail=0, wfail=0, swap=1, restart=0, unknown=0),
    'r5y':     dict(room=1, green=0, stash=1, classic=0, putfail=0, wfail=0, swap=0, restart=1, unknown=0),
    'r5g':     dict(room=1, green=1, stash=0, classic=0, putfail=0, wfail=0, swap=0, restart=1, unknown=0),
    'c1gs':    dict(room=1, green=1, stash=0, classic=0, putfail=0, wfail=0, swap=1, restart=0, unknown=0),
    'r5w':     dict(room=2, green=0, stash=0, classic=0, putfail=0, wfail=1, swap=0, restart=1, unknown=0),
    # (X4)
    'g1p':     dict(room=1, green=1, stash=0, classic=0, putfail=1, wfail=0, swap=0, restart=0, unknown=0),
    'g2':      dict(room=1, green=2, stash=0, classic=0, putfail=0, wfail=0, swap=0, restart=0, unknown=0),
    'ab1s':    dict(room=1, green=0, stash=1, classic=0, putfail=0, wfail=0, swap=0, restart=0, unknown=0, absent=1),
    'ys0':     dict(room=0, green=0, stash=1, classic=0, putfail=0, wfail=0, swap=1, restart=0, unknown=0),
}
STICKS0 = (((1, 0, 0), None, None, None), ((5, 0, 0), None, (5,), None))   # (look, look.before, yours, yours.before)
STICKS_ABSENT = ((None, None, None, None), ((5, 0, 0), None, (5,), None))   # 'absent': no look on the first stick


class Viol(Exception):
    def __init__(self, kind, msg):
        Exception.__init__(self, kind + ': ' + msg); self.kind = kind; self.msg = msg


# ---- the state ----------------------------------------------------------------------------------------------
GK = ['stick', 'sticks', 'bud', 'epoch', 'gen', 'pubgen', 'green', 'reqq', 'busyq', 'answers', 'alive', 'anc',
      'taint', 'swapped', 'restarted', 'n_room', 'n_green', 'n_stash', 'bef_over', 'eseq', 'attach']
DK = ['act', 'seen', 'present', 'known', 'base', 'frz', 'ref', 'refc', 'pubn', 'due', 'due_gen', 'view_gen',
      'pub_gen', 'pub', 'pend', 'fly', 'version', 'need_read', 'job', 'saved_ver']
RK = ['open', 'topic', 'loaded', 'doc', 'locked', 'base_text', 'base_ok', 'look_hash', 'base', 'base_ep', 'known',
      'generation', 'dirty', 'dirty_yours', 'retry', 'wait', 'what', 'ticket', 'sent_text', 'sent_seen',
      'sent_unknown', 'stale_epoch', 'sent_epoch', 'saved_gen', 'yours_valid', 'yours', 'seen', 'need', 'answer',
      'tk', 'fp', 'saved_fp', 'sent_fp', 'hold', 'cand_pre', 'pre', 'unsaved', 'ugen', 'r5m']


class St:
    __slots__ = ('g', 'd', 'r', '_k')

    def clone(self):
        n = St.__new__(St); n.g = dict(self.g); n.d = [dict(self.d[0]), dict(self.d[1])]; n.r = dict(self.r)
        n._k = None
        return n

    def key(self):
        """The state's identity, computed once (a state never changes after its transition returned). Fields
        no later step reads are normalized: statistics, change numbers (only their presence matters here),
        what a finished request carried, the admission fields of the rule set not in use, and ticket numbers
        (renumbered in order: only their equality matters)."""
        if self._k is None:
            g = self.g; r = self.r; ds = []
            tks = set(g['alive'])
            for q in (g['reqq'], g['busyq'], g['answers']):
                for x in q:
                    tks.add(x[0])
            if r['wait']:
                tks.add(r['ticket'])
            ren = {t: n + 1 for n, t in enumerate(sorted(tks))}
            for d in self.d:
                d = dict(d); d['version'] = 0
                if not d['due']:
                    d['due_gen'] = 0
                if NORM['admit'] == 'pub':
                    d['view_gen'] = d['pub_gen'] = 0
                else:
                    d['pub'] = None
                d['seen'] = tuple(sorted(d['seen']))
                ds.append(tuple(d[k] for k in DK))
            gg = dict(g)
            gg['alive'] = tuple(sorted(ren[t] for t in g['alive']))
            gg['anc'] = tuple(sorted((v, w, tuple(sorted(pp)), q) for v, w, pp, q in g['anc']))
            gg['taint'] = tuple(sorted(g['taint']))
            gg['reqq'] = tuple((ren[x[0]],) + x[1:5] + (tuple(sorted(x[5])),) + x[6:] for x in g['reqq'])
            gg['busyq'] = tuple((ren[x[0]],) + x[1:5] + (tuple(sorted(x[5])),) + x[6:] for x in g['busyq'])
            gg['answers'] = tuple((ren[x[0]],) + x[1:] for x in g['answers'])
            r = dict(r); r['sent_seen'] = None; r['saved_gen'] = 0; r['tk'] = 0; r['seen'] = tuple(sorted(r['seen']))
            if not r['unsaved']:
                r['pre'] = None; r['ugen'] = None
            r['ticket'] = ren[r['ticket']] if r['wait'] else 0
            if not r['wait']:
                r['what'] = 0; r['sent_fp'] = 0; r['sent_epoch'] = 0
                if not r['sent_unknown']:
                    r['sent_text'] = None
            full = (tuple(gg[k] for k in GK if k != 'bef_over'), ds[0], ds[1], tuple(r[k] for k in RK))
            self._k = digest(full, 16)                 # a 128-bit digest of the canonical encoding
        return self._k


NORM = {'admit': 'pub'}


def initial(cfg):
    s = St.__new__(St); s._k = None
    cfg = dict(cfg); sticks = STICKS_ABSENT if cfg.pop('absent', 0) else STICKS0
    cfg['restart_write'] = 9                           # a composed write landing after a restart: no budget
    # engage just started (style_start SO:520-534): generation 1 is the first one any topic shows
    s.g = dict(stick=0, sticks=sticks, bud=tuple(sorted(cfg.items())), epoch=1, gen=1, pubgen=1, green=(),
               reqq=(), busyq=(), answers=(), alive=frozenset(), anc=frozenset(), taint=frozenset(), swapped=0,
               restarted=0, n_room=0, n_green=0, n_stash=0, bef_over=0, eseq=0, attach=0)
    s.d = [doc_reset(), doc_reset()]
    s.r = dict(open=0, topic=None, loaded=0, doc=EMPTY, locked=0, base_text=EMPTY, base_ok=0, look_hash=None,
               base=0, base_ep=0, known=(0, 0), generation=(0, 0), dirty=0, dirty_yours=0, retry=0, wait=0, what=0,
               ticket=0, sent_text=None, sent_seen=frozenset(), sent_unknown=0, stale_epoch=0, sent_epoch=0,
               saved_gen=0, yours_valid=0, yours=None, seen=frozenset(), need=None, answer=None, tk=0, fp=0,
               saved_fp=0, sent_fp=0, hold=0, cand_pre=EMPTY, pre=EMPTY, unsaved=0, ugen=(0, 0), r5m=0)
    return s


def doc_reset():
    return dict(act=None, seen=frozenset(), present=0, known=0, base=(UNK, None), frz=None, ref=0, refc=None,
                pubn=0, due=0, due_gen=0, view_gen=0, pub_gen=0, pub=(0, UNK, None), pend=0, fly=0, version=0,
                need_read=1, job=None, saved_ver=0)


def bud(s, name):
    return dict(s.g['bud'])[name]


def spend(s, name):
    b = dict(s.g['bud']); b[name] -= 1; s.g['bud'] = tuple(sorted(b.items()))


class Chooser:
    """A binary choice per perturbation point; run_branches enumerates every sequence."""
    def __init__(self, prefix, enabled=True):
        self.prefix = prefix; self.trace = []; self.points = []; self.enabled = enabled

    def pick(self, s, name):
        if not self.enabled or bud(s, name) <= 0:
            return False
        i = len(self.trace)
        if i < len(self.prefix):
            v = self.prefix[i]
        else:
            v = False; self.points.append(i)
        self.trace.append(v)
        if v:
            spend(s, name)
        return v


def run_branches(fn, s, R, perturb=True, prefix=None):
    """Every sequence of the perturbation choices fn asks for: [(state, choices)]. With prefix: that one run."""
    out = []; stack = [list(prefix)] if prefix is not None else [[]]
    while stack:
        pre = stack.pop()
        ch = Chooser(pre, perturb); t = s.clone()
        try:
            fn(t, R, ch)
        except Viol as v:
            v.choices = ch.trace
            raise
        out.append((t, ch.trace))
        if prefix is None:
            for j in ch.points:
                stack.append(ch.trace[:j] + [True])
    return out


def label_of(label, choices):
    """An action and its perturbation choices, e.g. green_H[1] (the put failed); replayable by replay_trace()."""
    return label + ('[' + ''.join('1' if c else '0' for c in choices) + ']' if any(choices) else '')


# ---- ghost: edit ancestry -------------------------------------------------------------------------------------
def anc_add(s, v, where, parents):
    """Edit value v of key `where` = (document, key) replaced `parents` knowingly; numbered in creation order."""
    s.g['eseq'] += 1
    s.g['anc'] = s.g['anc'] | {(v, where, frozenset(p for p in parents if p is not None), s.g['eseq'])}


def anc_star(s, v):
    a = {x: p for x, _, p, _ in s.g['anc']}; seen = set(); st = [v]
    while st:
        x = st.pop()
        for p in a.get(x, ()):
            if p not in seen:
                seen.add(p); st.append(p)
    return seen


def is_edit(v):
    return v is not None and v >= 100


# ---- engage: the style owner (SO) -------------------------------------------------------------------------------
def advance(s):                                        # style_advance SO:77
    s.g['gen'] += 1


def visible(d):
    """What a reader of the topic can read of the document (SO:216-217, :234-235)."""
    if d['ref']:
        return (HSH, d['refc'])
    if d['known'] and not d['present']:
        return (ABS, None)
    return (UNK, None)


def publish(s, R):                                     # style_publish SO:76, shape S: the publication record
    if R['admit'] == 'pub':
        for d in s.d:
            v = visible(d)
            if (d['pub'][1], d['pub'][2]) != v:
                if R['known_bump'] and s.g['gen'] == s.g['pubgen']:
                    advance(s)                         # a visible change never reuses a published generation (T9)
                d['pub'] = (s.g['gen'], v[0], v[1])
    s.g['pubgen'] = s.g['gen']


def doc_blob(s, R, ch, i):                             # style_doc_blob SO:121-137
    d = s.d[i]
    if d['present'] and ch.pick(s, 'putfail'):
        if not d['due']:
            d['due_gen'] = s.g['gen']
        d['due'] = 1
        return -1
    if d['present']:
        d['pubn'] += 1; d['ref'] = (s.g['epoch'], i, d['pubn']); d['refc'] = d['act']
    else:
        d['ref'] = 0; d['refc'] = None
    d['due'] = 0
    return 0


def dirty(d):                                          # ub_ledger_dirty LG:54
    return d['pend'] or d['fly']


def on_view(s, R, ch, i, content):                     # style_dom_event VIEWED SO:163-183
    d = s.d[i]
    d['known'] = 1                                     # SO:164
    if dirty(d):                                       # SO:166
        publish(s, R); return
    d['base'] = (ABS, None) if content is None else (HSH, content)   # SO:167-168
    present = 1 if content is not None else 0
    if present == d['present'] and (not present or content == d['act']):   # SO:172 identical
        if present:
            d['seen'] = d['seen'] | {content}
        publish(s, R); return
    advance(s); d['view_gen'] = s.g['gen']             # SO:179
    d['act'] = content; d['present'] = present        # style_doc_set SO:138-142
    d['seen'] = frozenset([content]) if present else frozenset()
    doc_blob(s, R, ch, i)
    if not d['due']:
        d['pub_gen'] = s.g['gen']                      # SO:181
    publish(s, R)


def stage(s, i):                                       # style_stage_doc SO:199-203, ub_ledger_stage LG:55
    d = s.d[i]; d['version'] = s.g['gen']; d['pend'] = s.g['gen']


def on_settled(s, R, i, saved):                        # style_dom_event SETTLED SO:146-161 (mark != 0)
    d = s.d[i]
    if d['fly']:                                       # ub_ledger_settled LG:84-95
        if saved:
            d['saved_ver'] = d['fly']                  # the component's SAVED version (u->last_chg, SO:220)
        if not saved and not d['pend']:
            d['pend'] = d['fly']
        d['fly'] = 0
    if saved and (R['promote'] == 'always' or not d['pend']):   # SO:158; S: only a clean unit
        d['base'] = (HSH, d['frz'][0])
    d['frz'] = None                                    # SO:159
    publish(s, R)


def green_records(s):
    return dict(s.g['green'])


def style_request(s, R, ch, req):                      # SO:261-309
    tk, bep, bgen, what, lookc, looks, yoursc, fp = req
    if bep != s.g['epoch']:                            # SO:271
        return (REFUSED, STALE)
    have = [bool(what & W_L), bool(what & W_Y)]
    if R['lag_busy']:
        for i in (L, Y):
            if have[i] and s.d[i]['due']:              # SO:275
                return (BUSY, None)
    stg = [None, None]
    for i in (L, Y):                                   # style_prepare SO:252-260
        if not have[i]:
            continue
        if tk not in s.g['alive']:
            return (REFUSED, R_BLOB)
        c = lookc if i == L else yoursc
        if i == L:
            c = list(c)
            for scope, (ggen, pct) in green_records(s).items():
                if bgen < ggen:                        # SO:256
                    c[scope] = pct
            c = tuple(c)
        stg[i] = c
    if (have[0] or have[1]) and ch.pick(s, 'putfail'):  # SO:279-281
        return (BUSY, None)
    prev = s.g['gen']
    gen = prev + 1                                     # SO:283
    s.g['gen'] = gen                                   # SO:287 (DONE sent before: ub_bus_done SO:285)
    for i in (L, Y):
        if not have[i]:
            continue
        d = s.d[i]
        d['act'] = stg[i]; d['present'] = 1          # SO:291
        d['seen'] = looks if i == L else frozenset()
        d['pubn'] += 1; d['ref'] = (s.g['epoch'], i, d['pubn']); d['refc'] = stg[i]; d['due'] = 0   # SO:292-293
        if R['admit'] == 'cut':                        # SO:297
            if bgen < d['view_gen'] or bgen < d['pub_gen']:
                d['base'] = (UNK, None)
            if i == Y and R['yours_unknown']:
                d['base'] = (UNK, None)
        else:
            pf, pk, pc = d['pub']
            if i == Y and R['yours_unknown']:
                d['base'] = (UNK, None)            # rule D
            elif pf and pk != UNK and pf <= bgen <= prev:
                d['base'] = (pk, pc)
            else:
                d['base'] = (UNK, None)
        stage(s, i)
    publish(s, R)
    return (DONE, gen)


def green_request(s, R, ch, scope, val):               # style_green_request SO:468-517 (gate open, stick verified)
    d = s.d[L]
    if not d['present']:
        return                                          # CONFIG only (SO:488), no look edit
    old = d['act']
    new = list(old); anc_add(s, val, (L, scope), [old[scope]]); new[scope] = val; new = tuple(new)
    advance(s)                                          # SO:504
    d['act'] = new; d['present'] = 1                   # SO:505
    d['seen'] = d['seen'] | {old}
    was_due, due = d['due'], d['due_gen']
    doc_blob(s, R, ch, L)                              # SO:506
    if was_due and not d['due'] and R['green_recover_put']:
        green_recovered(s, R, due)                     # S: GREEN's own put ends the lag too (O5)
    stage(s, L)                                        # SO:507
    g = green_records(s)
    if not R['green_scoped']:
        g = {}
    g[scope] = (s.g['gen'], val)                       # SO:508
    s.g['green'] = tuple(sorted(g.items()))
    look_version = s.g['gen']
    publish(s, R)
    if s.g['gen'] != look_version:                     # C5: the join's look_version (SO:513) must name this version
        raise Viol('O1-join', 'style_publish moved the generation GREEN\'s join records (SO:509 then :513)')


def blob_step(s, R, ch):                               # style_blob_step SO:539-553
    done = [0, 0]
    for i in (L, Y):
        d = s.d[i]
        if not d['due']:
            continue
        due = d['due_gen']
        if doc_blob(s, R, ch, i):
            continue
        done[i] = 1
    if not done[0] and not done[1]:
        return
    advance(s)
    for i in (L, Y):
        if done[i]:
            s.d[i]['pub_gen'] = s.g['gen']             # SO:550
    if done[0]:                                        # SO:546, :551
        green_recovered(s, R, s.d[L]['due_gen'])
    publish(s, R)


def green_recovered(s, R, due):
    """The look's lag ended at this generation: every GREEN edit made since it became due (never readable until
    now) is re-applied against this generation (SO:546-551, per scope in S)."""
    if not R['green_move']:
        return
    g = green_records(s)
    s.g['green'] = tuple(sorted((k, (s.g['gen'], p) if gg >= due else (gg, p)) for k, (gg, p) in g.items()))


def compose(d, T):                                     # style_dom_compose SO:100-114
    F, seen, fb = d['frz']
    if T is not None and T == F:
        return 1                                       # SO:107 (source TARGET)
    if T is None:
        return 0                                       # SO:108
    if fb == (HSH, T):
        return 0                                       # SO:112
    return 2                                           # SO:113


def topic(s):                                          # style_topic_build SO:211-237
    kb = 0
    for i in (L, Y):
        d = s.d[i]
        if d['known'] and not (d['present'] and not d['ref']):
            kb |= 1 << i
    return (s.g['epoch'], s.g['gen'], s.d[L]['ref'], s.d[Y]['ref'], kb, s.d[L]['saved_ver'], s.d[Y]['saved_ver'])


def blob_get(s, ref, i):
    """ub_bus_blob_get of engage's blob: only the currently published ref exists (SO:133, :292 drop the old)."""
    d = s.d[i]
    if ref and ref == d['ref'] and ref[0] == s.g['epoch']:
        return d['refc']
    return False


# ---- the store (ST) -------------------------------------------------------------------------------------------
def stick_doc(s, i):
    return s.g['sticks'][s.g['stick']][2 * i]


def set_stick(s, i, target, before):
    sticks = [list(x) for x in s.g['sticks']]
    k = s.g['stick']
    if before is not False:
        if sticks[k][2 * i + 1] is not None and sticks[k][2 * i + 1] != before:
            s.g['bef_over'] += 1                       # F10: a .before replaces another one
        sticks[k][2 * i + 1] = before
    sticks[k][2 * i] = target
    s.g['sticks'] = tuple(tuple(x) for x in sticks)


def check_overwrite(s, i, T, F, seen, rc, where):
    if rc != 0 or T is None or T == F:
        return
    if T not in seen:
        raise Viol('I1s', 'doc %d: %s overwrote %r with %r without .before; the client read only %r' %
                   (i, where, T, F, sorted(seen, key=repr)))
    for k in range(len(T)):
        old, new = T[k], F[k]
        if old == new or old in anc_star(s, new):
            continue
        if is_edit(old) and is_edit(new) and new not in anc_star(s, old):
            continue                                   # two concurrent Helper edits: the documented conflict rules
        raise Viol('I3', 'doc %d key %d: %s overwrote value %r with the stale value %r without .before' %
                   (i, k, where, old, new))


def write_target(s, i, F, seen, rc, T, where):
    check_overwrite(s, i, T, F, seen, rc, where)
    set_stick(s, i, F, T if rc == 2 else False)


def st_read(s, R, ch, i):                              # ST:971 K_READ, finish ST:742-751, dom_view ST:613
    s.d[i]['need_read'] = 0
    on_view(s, R, ch, i, stick_doc(s, i))


def st_freeze(s, R, ch, i):                            # freeze ST:838, style_dom_freeze SO:91-96, LG:62
    d = s.d[i]
    d['fly'] = d['pend']; d['pend'] = 0
    d['frz'] = (d['act'], d['seen'], d['base'])
    d['job'] = ('F', s.g['stick'])


def st_read1(s, R, ch, i):                             # flush_between ST:1023-1061
    d = s.d[i]; _, stick = d['job']
    if stick != s.g['stick']:
        d['job'] = None; on_settled(s, R, i, False); return    # pinned attachment gone: W_CONTINUITY
    T = stick_doc(s, i)
    on_view(s, R, ch, i, T)                            # dom_view ST:1035 (the owner is dirty: known only)
    rc = compose(d, T)
    if rc == 1:
        d['job'] = None; on_settled(s, R, i, True); return    # ST:1038 DURABLE without a write
    d['job'] = ('W', stick, rc, T)


def st_write(s, R, ch, i):                             # run 2: .before (STOP_ON_FAIL) then the target; finish ST:719-741
    d = s.d[i]; _, stick, rc, T = d['job']
    d['job'] = None
    if stick != s.g['stick']:
        on_settled(s, R, i, False); return
    F, seen, _ = d['frz']
    if ch.pick(s, 'wfail'):
        if rc == 2:
            set_stick(s, i, T, T)                      # the .before copy written, the target write failed
        on_settled(s, R, i, False); return
    write_target(s, i, F, seen, rc, T, 'flush')
    on_view(s, R, ch, i, F)                            # ST:728 the written bytes viewed (fly set: known only)
    on_settled(s, R, i, True)


# ---- the room (RO) --------------------------------------------------------------------------------------------
def keyeq(R, a, b):
    return a == b if R['pair_keys'] else a[1] == b[1]


def r_topic(s, R, ch):                                 # room_style_topic RO:425-431
    r = s.r; t = topic(s)
    if r['topic'] is not None and t[0] != r['topic'][0]:
        r['saved_gen'] = 0; r['known'] = (r['known'][0], 0)
        if R['epoch_pair']:
            r['base'] = 0; r['need'] = None
        r['hold'] = 0
        if R['r5'] and r['unsaved']:
            r5_resend(s, R, r['unsaved'])               # R5: what the dead engage admitted but never saved
            r['unsaved'] = 0
    elif R['r5'] and r['unsaved']:                     # R5: a part is saved once its component shows it SAVED
        for i, bit in ((L, W_L), (Y, W_Y)):
            if (r['unsaved'] & bit) and t[5 + i] >= r['ugen'][i]:
                r['unsaved'] &= ~bit
    r['topic'] = t


def r5_resend(s, R, parts):
    """R5: parts a dead engage admitted and never showed SAVED go out again: the look merged from the published look
    it was made from (its own changes replayed onto the new engage's look by the next rebase), Your style as kept."""
    r = s.r
    if parts & W_L:
        r['base_text'] = r['pre']; r['dirty'] = 1; r['retry'] |= W_L; r['r5m'] = 1
    if (parts & W_Y) and r['yours_valid']:
        r['dirty_yours'] = 1


def load_doc(s, R):                                    # ro_load_doc RO:456-469 (look)
    t = s.r['topic']
    if t is None:
        return 'UNREADABLE', EMPTY
    ref = t[2]
    if not ref and not (t[4] & 1):
        return 'UNREADABLE', EMPTY
    if not ref:
        return 0, None                                 # absent: a new document
    c = blob_get(s, ref, L)
    if c is False:
        return 'UNREADABLE', EMPTY
    return 0, c


def read_adopt(s, R, c, g):
    """The room adopted the published look of snapshot g as its merge base (load or rebase): the ghost `seen`."""
    r = s.r
    r['seen'] = frozenset([c]) if c is not None else frozenset()
    if R['r1b'] and r['need'] is not None and r['need'][0] == g[0] and g[1] >= r['need'][1]:
        r['need'] = None


def r_load(s, R):                                      # ro_load RO:1254-1272
    r = s.r; t = r['topic']
    if t is not None:
        r['generation'] = (t[0], t[1])
    if r['loaded'] and (r['wait'] or r['dirty'] or r['dirty_yours'] or r['retry'] or (R['r5'] and r['unsaved'])):
        return                                         # R5: admitted parts not yet SAVED are the room's own work
    r['loaded'] = 1; r['dirty'] = r['dirty_yours'] = 0; r['retry'] = 0; r['stale_epoch'] = 0
    r['base'] = r['generation'][1]; r['base_ep'] = r['generation'][0]
    r['fp'] = r['saved_fp']
    rc, c = load_doc(s, R)
    r['base_ok'] = 1 if rc == 0 else 0
    if rc == 0:
        r['base_text'] = c if c is not None else EMPTY
    r['locked'] = 1 if rc != 0 else 0
    r['doc'] = (c if c is not None else EMPTY) if rc == 0 else EMPTY
    r['look_hash'] = r['doc'] if rc == 0 else None
    r['known'] = r['generation']; r['sent_unknown'] = 0; r['yours_valid'] = 0; r['hold'] = 0
    if rc == 0:
        read_adopt(s, R, c, r['generation'])


def replay(pub, doc, base):                            # rm_replay: the draft's own changes onto the published look
    return tuple(doc[k] if doc[k] != base[k] else pub[k] for k in range(3))


def r_rebase(s, R, before_save):                       # ro_rebase RO:1515-1537
    r = s.r; t = r['topic']
    if r['wait'] or r['locked'] or not r['base_ok']:
        return 0
    if not before_save and (t is None or keyeq(R, (t[0], t[1]), r['known'])):
        return 0
    if t is None:
        return 0
    rc, c = load_doc(s, R)                             # ro_published RO:728-734
    if rc == 'UNREADABLE':
        return -1
    g = (t[0], t[1])
    if rc != 0 or keyeq(R, g, r['known']):
        return 0
    text = c if c is not None else EMPTY
    if r['sent_unknown'] and r['sent_text'] == text:
        r['base_text'] = r['sent_text']                # RO:1523
    r['sent_unknown'] = 0
    r['known'] = g; r['generation'] = g               # RO:1526
    old = r['base_text']; r['base_text'] = text       # RO:1527
    r5m = r['r5m']; r['r5m'] = 0
    if old == text:                                    # RO:1529 the look the draft started from, unchanged
        if R['unchanged_moves'] and not r['hold']:
            r['base'] = g[1]; r['base_ep'] = g[0]
        read_adopt(s, R, c, g)
        return 0
    if r5m and R['r5_all']:
        # X1: the room's whole document goes again; any difference from the new engage's look holds the base, so the
        # stick's bytes (older or newer: bytes cannot tell) are kept as .before
        if text != r['doc']:
            r['hold'] = 1
            r['dirty'] = 1
        r['look_hash'] = text
        read_adopt(s, R, c, g)
        return 1
    if r5m and R['r5_keys']:
        # R5's re-send: only keys the new engage's look still has as `pre` get the room's value; a key it already
        # changed (the admitted write, or a later one made from it, reached the stick) keeps the stick's value
        r['doc'] = tuple(r['doc'][k] if text[k] == old[k] else text[k] for k in range(3))
    elif R['c1'] and any(r['doc'][k] != old[k] and text[k] != old[k] and r['doc'][k] != text[k] for k in range(3)):
        r['hold'] = 1                                  # C1: the draft wins a key the new look changed too: the
                                                       # base stays older, so the stick's bytes are kept as .before
    r['doc'] = replay(text, r['doc'], old)             # RO:1530-1531
    r['look_hash'] = text
    if (not R['yours_guard'] or (not r['dirty_yours'] and not (r['retry'] & W_Y))) and not r['hold']:
        r['base'] = g[1]; r['base_ep'] = g[0]          # RO:1535
    read_adopt(s, R, c, g)
    if r['doc'] != text:
        r['dirty'] = 1
    return 1


def r_save(s, R):                                      # ro_save RO:523-562
    r = s.r
    if r['wait'] or (not r['dirty'] and not r['dirty_yours'] and not r['retry']):
        return
    t = r['topic']
    if r['stale_epoch'] and t is not None and t[0] == r['stale_epoch']:
        return
    if r_rebase(s, R, 1) < 0:
        return
    t = r['topic']
    if t is None:
        return
    if R['r1b'] and r['need'] is not None:
        if r['need'][0] == t[0]:
            return                                     # R1b: the published result first
        r['need'] = None
    what = 0; h = r['look_hash']
    if not r['locked']:
        h = r['doc']
        if h != r['look_hash'] or (r['retry'] & W_L):
            what |= W_L; r['sent_unknown'] = 0; r['sent_text'] = r['doc']; r['sent_seen'] = r['seen']
    if (r['dirty_yours'] or (r['retry'] & W_Y)) and r['yours_valid']:
        what |= W_Y
    if r['fp'] != r['saved_fp'] or (r['retry'] & W_C):
        what |= W_C
    r['dirty'] = 1 if (not r['locked'] and h != r['look_hash'] and not (what & W_L)) else 0
    if what & W_Y:
        r['dirty_yours'] = 0
    if not what:
        return
    bep = t[0]; bgen = r['base']
    if R['epoch_pair'] and r['base_ep'] != t[0]:
        bgen = 0                                       # a base read in another epoch is no base
    r['sent_epoch'] = bep; r['stale_epoch'] = 0
    r['tk'] += 1; tk = r['tk']
    req = (tk, bep, bgen, what, r['doc'] if what & W_L else None, r['seen'] if what & W_L else frozenset(),
           r['yours'] if what & W_Y else None, r['fp'])
    s.g['reqq'] = s.g['reqq'] + (req,); s.g['alive'] = s.g['alive'] | {tk}
    r['wait'] = 1; r['what'] = what; r['ticket'] = tk; r['sent_fp'] = r['fp']
    r['cand_pre'] = r['pre'] if (r['unsaved'] & W_L) else r['base_text']   # R5: the look this draft was made from


def r_answer(s, R, ch):                                # room_style_answer RO:564-569 (the client's event)
    (tk, state, gen), rest = s.g['answers'][0], s.g['answers'][1:]
    s.g['answers'] = rest
    r = s.r
    if not r['wait'] or tk != r['ticket']:
        return
    if state == UNKNOWN and not R['unknown_terminal']:
        return                                         # R3: UNKNOWN is not terminal
    r['answer'] = (state, gen)


def r_save_poll(s, R):                                 # ro_save_poll RO:573-612
    r = s.r
    if not r['wait'] or r['answer'] is None:
        return 0
    state, gen = r['answer']; r['answer'] = None; r['wait'] = 0
    s.g['alive'] = s.g['alive'] - {r['ticket']}       # ro_drop_sent RO:576
    if state not in (DONE, REFUSED):
        r['retry'] |= r['what']
        if r['what'] & W_L:
            r['sent_unknown'] = 1
        return 1
    applied = r['what'] if state == DONE else 0
    r['retry'] &= ~applied
    if applied and R['r5'] and r['topic'] is not None and r['topic'][0] != r['sent_epoch']:
        # R5: admitted by an engage that is already gone: sent again as if never answered
        r['pre'] = r['cand_pre']
        r5_resend(s, R, applied & (W_L | W_Y))
        r['retry'] |= applied & W_C
        return 1
    if state == REFUSED:                               # only STALE is reachable here
        r['retry'] |= r['what']; r['stale_epoch'] = r['sent_epoch']
    if applied & W_L:
        r['look_hash'] = r['sent_text']; r['base_text'] = r['sent_text']   # RO:599
    if applied & W_C:
        r['saved_fp'] = r['sent_fp']
    if r['doc'] != r['look_hash'] or r['fp'] != r['saved_fp']:
        r['dirty'] = 1
    if applied & W_L:
        r['hold'] = 0                                  # C1: the draft that won the conflict went out (base older)
    if applied and R['r5']:
        if (applied & W_L) and not (r['unsaved'] & W_L):
            r['pre'] = r['cand_pre']
        u = list(r['ugen'])
        for i, bit in ((L, W_L), (Y, W_Y)):
            if applied & bit:
                r['unsaved'] |= bit; u[i] = gen
        r['ugen'] = tuple(u)
    if applied:
        r['saved_gen'] = gen
        if R['base_on_done']:
            r['generation'] = (r['generation'][0], gen)   # RO:607
            if (applied & (W_L | W_Y)) and not r['dirty_yours'] and not (r['retry'] & W_Y):
                r['base'] = gen                        # RO:609
        if R['r1b'] and (applied & W_L):
            r['need'] = (r['sent_epoch'], gen)         # R1b: only a look save makes the room wait for its result
    return 1


def r_tick(s, R, ch, quiet, poll):                     # room_tick RO:1541-1561
    r = s.r
    r_save_poll(s, R)
    if r['dirty'] and quiet:
        r_save(s, R)
    elif (r['dirty_yours'] or r['retry']) and not r['wait']:
        r_save(s, R)
    if not poll:
        return
    t = r['topic']
    if t is None:
        return
    g = (t[0], t[1])
    changed = not keyeq(R, g, r['generation'])
    if (changed and not r['wait'] and not r['dirty'] and not r['dirty_yours'] and not r['retry'] and
            not (R['r5'] and r['unsaved'])):
        r['loaded'] = 0; r_load(s, R)                  # RO:1553
    elif R['unlock'] and r['locked'] and changed and not r['wait']:
        rc, c = load_doc(s, R)                         # R4: the look unlocks, Classic's dirty values kept
        r['generation'] = g
        if rc == 0:
            text = c if c is not None else EMPTY
            r['doc'] = text; r['base_text'] = text; r['base_ok'] = 1; r['locked'] = 0; r['look_hash'] = text
            r['hold'] = 0
            r['base'] = g[1]; r['base_ep'] = g[0]; r['known'] = g
            read_adopt(s, R, c, g)
    else:
        r_rebase(s, R, 0)


def r_open(s, R, ch):                                  # room_opened RO:1285 -> ro_load
    s.r['open'] = 1; r_load(s, R)


def r_edit(s, R, ch, key, v=None):                     # an edit in the room (ro_changed RO:235)
    r = s.r
    if v is None:
        s.g['n_room'] += 1; v = 100 + s.g['n_room']
    anc_add(s, v, (L, key), [r['doc'][key]])
    d = list(r['doc']); d[key] = v; r['doc'] = tuple(d); r['dirty'] = 1


def r_stash(s, R, ch):                                 # ro_take_look RO:656 with ro_stash_yours RO:645-655
    r = s.r
    s.g['n_stash'] += 1; yv = 300 + s.g['n_stash']
    anc_add(s, yv, (Y, 0), [r['yours'][0]] if r['yours_valid'] else [])
    r['yours'] = (yv,); r['yours_valid'] = 1; r['dirty_yours'] = 1
    r_edit(s, R, ch, KL, 150 + s.g['n_stash'])        # the taken look's keys: an edit of the look


def r_classic(s, R, ch):
    s.r['fp'] += 1; s.r['dirty'] = 1


# ---- the bus client of the room (CL) and engage's restart ---------------------------------------------------------
def e_process(s, R, ch):                               # engage's bus pass: the head request
    req, rest = s.g['reqq'][0], s.g['reqq'][1:]
    s.g['reqq'] = rest
    state, x = style_request(s, R, ch, req)
    if state == BUSY:
        s.g['busyq'] = s.g['busyq'] + (req,)          # CL:428-432: kept queued at the head
    else:
        s.g['answers'] = s.g['answers'] + ((req[0], state, x if state == DONE else 0),)


def cl_requeue(s, R, ch):
    req, rest = s.g['busyq'][0], s.g['busyq'][1:]
    s.g['busyq'] = rest; s.g['reqq'] = (req,) + s.g['reqq']


def cl_abandon(s, R, ch):                              # CL:619-624 give-up: ABANDONED
    req, rest = s.g['busyq'][0], s.g['busyq'][1:]
    s.g['busyq'] = rest; s.g['answers'] = s.g['answers'] + ((req[0], ABANDONED, 0),)


def cl_unknown(s, R, ch):                              # CL:626-629 sent and no answer in time: UNKNOWN (keeps waiting)
    spend(s, 'unknown')
    s.g['answers'] = s.g['answers'] + ((s.g['reqq'][0][0], UNKNOWN, 0),)


def e_restart(s, R, ch):                               # engage replaced: a new epoch (SO:520-534), the store again
    spend(s, 'restart'); s.g['restarted'] = 1
    # the restart residual (I2 counts it apart): GREEN's edits on no stick (only engage had them; bdplay's join gets
    # LOST, SO:400-408). Room edits are never exempt: R5 (and the room's own retry) must bring them back.
    on_stick = set()
    for k in range(2):
        for x in s.g['sticks'][k]:
            if x is not None:
                on_stick |= set(x)
    # X2: a GREEN value in a look engage admitted for the room and never saved (R5 sends that look again, whole: X1) is
    # not lost with engage; one the room only shows, or carries in a draft as the value of its merge base (a rebase keeps
    # only the draft's own changes), is a known limit. The wider wording ("in doc, pre,
    # base_text or the sent text") fails S with exactly that limit (st_read0 > green_H > r_topic > r_open >
    # restart: a clean room; and ... > r_open > r_edit_L > restart: a draft whose own change is another key).
    r = s.r
    held = set(r['doc']) | set(r['pre']) if r['unsaved'] & W_L else set()
    s.g['taint'] = s.g['taint'] | frozenset(v for v, _, _, _ in s.g['anc'] if 200 <= v < 300 and v not in on_stick
                                            and v not in held)
    for i in (L, Y):                                   # a write already composed may still land (the store's child)
        d = s.d[i]
        if d['job'] and d['job'][0] == 'W' and ch.pick(s, 'restart_write'):
            _, stick, rc, T = d['job']
            if stick == s.g['stick']:
                write_target(s, i, d['frz'][0], d['frz'][1], rc, T, 'restart')
    s.g['answers'] = s.g['answers'] + tuple((q[0], LOST, 0) for q in s.g['reqq'])
    s.g['reqq'] = s.g['busyq']; s.g['busyq'] = ()    # queued, never admitted: sent to the new engage (STALE)
    s.g['epoch'] += 1; s.g['gen'] = 0; s.g['pubgen'] = 0; s.g['green'] = ()
    s.d = [doc_reset(), doc_reset()]
    advance(s); publish(s, R)                          # SO:532-533


def e_swap(s, R, ch):                                  # another attachment (ST:1227-1261 demotes the old view)
    spend(s, 'swap'); s.g['swapped'] = 1
    s.g['stick'] ^= 1; s.g['attach'] = s.g['eseq']    # I2': edits made from here on are for this stick
    for d in s.d:
        d['need_read'] = 1


def e_green(s, R, ch, scope):
    s.g['n_green'] += 1
    green_request(s, R, ch, scope, 200 + s.g['n_green'])


# ---- successors ---------------------------------------------------------------------------------------------
def actions(s, R, perturb=True):
    """(label, function) for every enabled action. Progress actions come first (the fair schedule's priority)."""
    g = s.g; r = s.r; out = []
    for i in (L, Y):
        d = s.d[i]
        if d['job'] and d['job'][0] == 'W':
            out.append(('st_write%d' % i, lambda t, R, ch, i=i: st_write(t, R, ch, i)))
        if d['job'] and d['job'][0] == 'F':
            out.append(('st_run1_%d' % i, lambda t, R, ch, i=i: st_read1(t, R, ch, i)))
        if d['need_read'] and not d['job']:
            out.append(('st_read%d' % i, lambda t, R, ch, i=i: st_read(t, R, ch, i)))
        if d['pend'] and not d['job'] and not d['need_read']:
            out.append(('st_freeze%d' % i, lambda t, R, ch, i=i: st_freeze(t, R, ch, i)))
    if s.d[L]['due'] or s.d[Y]['due']:
        out.append(('blob_step', blob_step))
    if g['reqq']:
        out.append(('e_process', e_process))
    if g['busyq']:
        out.append(('cl_requeue', cl_requeue))
    if g['answers']:
        out.append(('r_answer', r_answer))
    if r['topic'] != topic(s):
        out.append(('r_topic', r_topic))
    if not r['open']:
        out.append(('r_open', r_open))
    if r['open']:
        for q in ((1, 0) if r['dirty'] else (1,)):        # quiet or not matters only for a dirty draft
            for p in (1, 0):
                out.append(('r_tick(q%d,p%d)' % (q, p), lambda t, R, ch, q=q, p=p: r_tick(t, R, ch, q, p)))
    if not perturb:
        return out
    if g['busyq']:
        out.append(('cl_abandon', cl_abandon))
    if g['reqq'] and bud(s, 'unknown') > 0 and r['wait'] and g['reqq'][0][0] == r['ticket']:
        out.append(('cl_unknown', cl_unknown))
    if r['open'] and r['loaded'] and not r['locked']:
        if g['n_room'] < bud(s, 'room'):
            out.append(('r_edit_L', lambda t, R, ch: r_edit(t, R, ch, KL)))
            out.append(('r_edit_H', lambda t, R, ch: r_edit(t, R, ch, KH)))
        if s.g['n_stash'] < bud(s, 'stash'):
            out.append(('r_stash', r_stash))
    if r['open'] and r['loaded'] and r['fp'] - 0 < bud(s, 'classic') and r['fp'] == r['saved_fp']:
        out.append(('r_classic', r_classic))
    if g['n_green'] < bud(s, 'green') and s.d[L]['present']:
        out.append(('green_H', lambda t, R, ch: e_green(t, R, ch, KH)))
        out.append(('green_S', lambda t, R, ch: e_green(t, R, ch, KS)))
    if bud(s, 'swap') > 0:
        out.append(('swap', e_swap))
    if bud(s, 'restart') > 0:
        out.append(('restart', e_restart))
    return out


# ---- quiescence, I2 and progress -------------------------------------------------------------------------------
def quiescent(s):
    g = s.g; r = s.r
    if g['reqq'] or g['busyq'] or g['answers']:
        return False
    for d in s.d:
        if d['due'] or d['pend'] or d['fly'] or d['job'] or d['need_read']:
            return False
    if not r['open'] or r['wait'] or r['dirty'] or r['dirty_yours'] or r['retry'] or r['answer'] is not None:
        return False
    if r['fp'] != r['saved_fp'] or r['topic'] != topic(s):
        return False
    return True


def check_quiescent(s):
    """I2 and the lock half of P, at quiescence."""
    r = s.r; t = topic(s)
    if r['locked'] and (t[2] or (t[4] & 1)):
        raise Viol('P-lock', 'the room keeps the look locked while engage publishes a readable look')
    taint = s.g['taint']
    # I2 without a swap; I2' after one: the edits made since the current stick was attached
    since = s.g['attach'] if s.g['swapped'] else 0
    edits = [(v, w) for v, w, _, q in s.g['anc'] if is_edit(v) and v not in taint and q > since]
    stick = s.g['sticks'][s.g['stick']]
    for i in (L, Y):
        target = stick[2 * i]
        nkeys = 3 if i == L else 1
        for k in range(nkeys):
            ek = [e for e, w in edits if w == (i, k)]
            if not ek:
                continue
            if target is None:
                raise Viol('I2' if not s.g['swapped'] else "I2'", 'doc %d absent at quiescence with edits %r' % (i, ek))
            f = target[k]
            for e in ek:
                if e != f and f in anc_star(s, e):
                    if (s.g['restarted'] and 200 <= e < 300 and stick[2 * i + 1] is not None and
                            stick[2 * i + 1][k] == e):
                        continue                       # restart residual 2b: a saved GREEN edit R5's re-send replaced,
                                                       # kept as .before (counted in explore())
                    raise Viol('I2' if not s.g['swapped'] else "I2'",
                               'doc %d key %d: the stick holds %r, which edit %r replaced knowingly' % (i, k, f, e))


def complete(s, R, cache):
    """P and I2 from s: the fair schedule (actions' priority order, no perturbation) until nothing moves.
    Returns (result, end digest, violation or None); every state on the path shares the cached result."""
    path = []
    cur = s
    for step in range(400):
        k = cur.key()
        if k in cache:
            res = cache[k]
            break
        path.append(k)
        moved = None
        try:
            for label, fn in actions(cur, R, perturb=False):
                t = run_branches(fn, cur, R, perturb=False)[0][0]
                if t.key() != k:
                    moved = t; break
        except Viol as v:                              # a write on the fair schedule broke I1s or I3
            res = ('ok', None, (v.kind, v.msg))
            break
        if moved is None:                              # nothing of the schedule changes anything any more
            viol = None
            if quiescent(cur):
                try:
                    check_quiescent(cur)
                except Viol as v:
                    viol = (v.kind, v.msg)
                res = ('ok', k, viol)
            else:
                res = ('stuck', k, None)
            break
        cur = moved
    else:
        res = ('livelock', cur.key(), None)
    for pk in path:
        cache[pk] = res
    return res


# ---- the search ---------------------------------------------------------------------------------------------
def explore(cfg_name, R, limit=3_000_000, first=False):
    """Breadth-first over every interleaving within the configuration's budgets. Each invariant's first
    counterexample is kept (its transition is not expanded); the search goes on for the other invariants.
    Visited states, parents and the completion cache are keyed by 128-bit digests (digest()); every 4096 states the
    Guard checks memory and time and cuts the run (Cut). A run past `limit` states is INCOMPLETE too. INCOMPLETE is
    never PASS."""
    cfg = CONFIGS[cfg_name]
    NORM['admit'] = R['admit']
    s0 = initial(cfg)
    k0 = s0.key()
    labels = []; label_ix = {}
    parent = {k0: None}                                # digest -> (parent digest, label index)
    q = deque([s0])
    cache = {}
    found = {}
    stats = dict(states=0, quiescent=0, before_overwrites=0, restart_residual=0, truncated=False,
                 peak_mem_gb=round(GUARD.check() / GIB, 3))

    def lab(x):
        if x not in label_ix:
            label_ix[x] = len(labels); labels.append(x)
        return label_ix[x]

    while q:
        if first and found:
            break                                      # a mutant: its first counterexample is enough
        if stats['states'] % 4096 == 0:                # MemoryCap (a BaseException) ends the process INCOMPLETE
            stats['peak_mem_gb'] = max(stats['peak_mem_gb'], round(GUARD.check(stats['states']) / GIB, 3))
        s = q.popleft()
        stats['states'] += 1
        if stats['states'] > limit:
            stats['truncated'] = True
            break
        sk = s.key()
        res, endk, viol = complete(s, R, cache)        # P and I2 along the fair completion from this state
        if res != 'ok':
            note(found, 'P-' + res, 'no quiescence on the fair schedule from this state', parent, labels, sk, None)
        elif viol:
            note(found, viol[0], viol[1] + ' (on the fair completion from here)', parent, labels, sk, None)
        elif endk == sk:
            stats['quiescent'] += 1
            stats['before_overwrites'] = max(stats['before_overwrites'], s.g['bef_over'])
            tgt = s.g['sticks'][s.g['stick']]
            held = set(tgt[0] or ()) | set(tgt[2] or ())
            bef = set(tgt[1] or ())
            if any(v not in held for v in s.g['taint']) or (s.g['restarted'] and any(
                    200 <= v < 300 and v not in held and v in bef for v, _, _, _ in s.g['anc'])):
                stats['restart_residual'] += 1          # GREEN lost with a dead engage's RAM, or kept only as .before (7.2)
        for label, fn in actions(s, R):
            try:
                outs = run_branches(fn, s, R)
            except Viol as v:
                note(found, v.kind, v.msg, parent, labels, sk, label_of(label, getattr(v, 'choices', [])))
                continue
            for t, chs in outs:
                tk = t.key()
                if tk in parent:
                    continue
                parent[tk] = (sk, lab(label_of(label, chs)))
                q.append(t)
    stats['peak_mem_gb'] = max(stats['peak_mem_gb'], round(GUARD.check(stats['states']) / GIB, 3))
    if found:
        verdict = 'FAIL'
    elif stats['truncated']:
        verdict = 'INCOMPLETE: state limit'
    else:
        verdict = 'PASS'
    cache.clear(); parent.clear(); q.clear()
    return dict(config=cfg_name, verdict=verdict, found=found, bounds=dict(cfg), limit=limit,
                mem_cap_gb=round(GUARD.cap / GIB, 2),
                **stats)


def note(found, kind, msg, parent, labels, sk, label):
    if kind in found:
        return
    trace = []
    k = sk
    while parent.get(k):
        pk, li = parent[k]; trace.append(labels[li]); k = pk
    trace.reverse()
    if label:
        trace.append(label)
    found[kind] = dict(msg=msg, trace=trace)


def replay_trace(cfg_name, rules, trace, show=print):
    """Replays a counterexample trace (labels with their choices), then the fair completion; prints each state."""
    R = rules_of(rules); NORM['admit'] = R['admit']
    s = initial(CONFIGS[cfg_name])

    def line(lab, s):
        d = s.d[0]; r = s.r
        show('%-16s gen=%d act=%s base=%s pub=%s pend=%d fly=%d due=%d stick=%s bef=%s | room doc=%s base=%s/%s '
             'text=%s gen=%s dirty=%d wait=%d need=%s topic=%s | reqq=%s ans=%s green=%s' % (
                 lab, s.g['gen'], d['act'], d['base'][1] if d['base'][0] == HSH else d['base'][0], d['pub'],
                 bool(d['pend']), bool(d['fly']), d['due'], s.g['sticks'][s.g['stick']][0],
                 s.g['sticks'][s.g['stick']][1], r['doc'], r['base_ep'], r['base'], r['base_text'],
                 r['generation'], r['dirty'], r['wait'], r['need'], r['topic'] and r['topic'][:2],
                 [q[:4] for q in s.g['reqq']], s.g['answers'], s.g['green']))
    for lab in trace:
        name, chs = lab, []
        if lab.endswith(']'):
            name, c = lab[:-1].split('[')
            chs = [x == '1' for x in c]
        fns = dict(actions(s, R))
        if name not in fns:
            show('%s: not enabled under these rules here (the trace cannot continue); fair completion from here' % lab)
            break
        s = run_branches(fns[name], s, R, prefix=chs)[0][0]
        line(lab, s)
    for _ in range(400):
        k = s.key(); mv = None
        try:
            for lab, fn in actions(s, R, perturb=False):
                t = run_branches(fn, s, R, perturb=False)[0][0]
                if t.key() != k:
                    mv = (lab, t); break
        except Viol as v:
            show('end: ' + str(v) + ' (at the next step of the fair schedule)')
            return s
        if not mv:
            break
        s = mv[1]; line('  .' + mv[0], s)
    try:
        check_quiescent(s); show('end: quiescent=%s, I2/P hold' % quiescent(s))
    except Viol as v:
        show('end: ' + str(v))
    return s


def rules_of(name):
    if name == 'S':
        return dict(S_RULES)
    if name == 'CUR':
        return dict(CUR_RULES)
    r = dict(S_RULES); r.update(MUTANTS[name]); return r


# The test: (configuration, rules, expected verdict, the invariant a FAIL must show). S on small configurations that
# finish in seconds; CUR and every rule's mutant on the configuration whose first counterexample shows it (the
# X1 mutant m-r5-own-changes on r5g). The larger S runs (r5g, r5w, r5y, lock, g1p, g2) are
# the explorer's evidence (python style_save_model_check.py CONFIG S, under the 120 s cap), not part of this test.
PLAN = [
    ('absent0', 'S', 'PASS', None), ('ab1s', 'S', 'PASS', None), ('ys0', 'S', 'PASS', None),
    ('absent0', 'CUR', 'FAIL', 'P-lock'), ('swap2r', 'CUR', 'FAIL', 'I3'),
    ('busy', 'm-admit-cut', 'FAIL', 'I1s'), ('yours', 'm-promote-always', 'FAIL', 'I1s'),
    ('green2', 'm-no-lag-busy', 'FAIL', 'I2'), ('green2', 'm-no-green-move', 'FAIL', 'I2'),
    ('green2', 'm-green-put-no-move', 'FAIL', 'I2'), ('green2', 'm-green-single', 'FAIL', 'I2'),
    ('ys0', 'm-yours-like-look', 'FAIL', 'I1s'), ('absent0', 'm-no-known-bump', 'FAIL', 'P-lock'),
    ('stashf', 'm-yours-guard', 'FAIL', 'I2'), ('lock', 'm-base-on-done', 'FAIL', 'P-lock'),
    ('absent1', 'm-base-on-done+no-r1b', 'FAIL', 'P-lock'), ('restart', 'm-gen-only-keys', 'FAIL', 'P-lock'),
    ('abswap', 'm-no-unlock', 'FAIL', 'P-stuck'), ('swap2r', 'm-no-c1', 'FAIL', 'I3'),
    ('r5w', 'm-no-r5', 'FAIL', 'I2'), ('r5g', 'm-r5-stick-wins', 'FAIL', 'I2'), ('r5g', 'm-r5-own-changes', 'FAIL', 'I2'),
    ('lock', 'm-no-unlock+no-r5', 'FAIL', 'I2'),
]


def run(cfg, rules, first, time_cap_s=120.0):
    global GUARD
    GUARD = Guard(time_cap_s=time_cap_s)
    try:
        return explore(cfg, rules_of(rules), first=first)
    except Cut as c:                                   # a cut run is never PASS
        return dict(verdict='INCOMPLETE: ' + str(c), found={}, states=0, peak_mem_gb=round(GUARD.peak / GIB, 3))


def main(argv):
    if len(argv) == 2:
        t0 = time.time(); res = run(argv[0], argv[1], argv[1] != 'S')
        print('%s %s %s states=%d quiescent=%d restart_residual=%d before_overwrites<=%d peak=%.2fGB %.0fs' % (
            argv[0], argv[1], res['verdict'], res['states'], res.get('quiescent', 0), res.get('restart_residual', 0),
            res.get('before_overwrites', 0), res['peak_mem_gb'], time.time() - t0))
        for k, f in sorted(res['found'].items()):
            print('  %s: %s\n    trace: %s' % (k, f['msg'], ' > '.join(f['trace'])))
        return 0
    bad = []; t_all = time.time()
    for cfg, rules, want, kind in PLAN:
        t0 = time.time(); res = run(cfg, rules, want == 'FAIL', 600.0)   # the state bound decides; time only a backstop
        got = res['verdict']; kinds = sorted(res['found'])
        ok = got == want and (kind is None or kind in kinds)
        print('%-8s %-24s %-5s %s states=%d %.1fs%s' % (cfg, rules, 'ok' if ok else 'WRONG', got, res['states'],
                                                      time.time() - t0, (' ' + ','.join(kinds)) if kinds else ''))
        if not ok:
            bad.append('%s %s: %s %s, want %s %s' % (cfg, rules, got, kinds, want, kind or ''))
    if bad:
        print('style_save_model_check FAILED: ' + '; '.join(bad))
        return 1
    print('style_save_model_check passed: %d runs (S on %d small configurations, CUR and %d mutants each caught by its '
          'invariant) in %.0f s' % (len(PLAN), sum(1 for p in PLAN if p[1] == 'S'),
                                    sum(1 for p in PLAN if p[1] not in ('S', 'CUR')), time.time() - t_all))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
