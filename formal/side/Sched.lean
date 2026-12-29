/-!
コア 0 のスケジューラ (kernel/core/runq.h と sched.c) の仕様: 実行待ちの列、待ち行列、眠り、次に走るスレッド。
ミューテックスとその優先度の継承も含む。1 つの Action は割り込みを止めて行う 1 回の変更。その結果 (`ready`、`prio`) は
続く Action として届き、仕様の求めるものと順番まで同じでなければならない。ミューテックスは自分の待ち行列の番号で表す。
-/
namespace Sched

inductive Pl
  | none | run | ready
  | blocked (q : Nat)
  | sleeping
  | owe                       -- 起こすと決まり、まだ実行待ちの列に入っていない
  | dead
  deriving DecidableEq, Repr

structure State where
  pl : Nat → Pl
  prio : Nat → Nat            -- 今の優先度 (借りたものを含む)
  base : Nat → Nat            -- 本来の優先度
  hog : Nat → Bool            -- CPU を離さず、一番下に落とされた
  since : Nat → Nat           -- 実行待ちになった時刻
  wake : Nat → Option Nat     -- 眠りか待ちの期限
  tmo : Nat → Bool            -- 待ちは時間切れか中止で終わった
  run : Option Nat
  ready : Nat → List Nat      -- 優先度ごと
  wait : Nat → List Nat
  slp : List Nat              -- 期限の順
  owe : List Nat
  armed : Option Nat          -- タイマーに設定した時刻
  looked : Bool               -- 走るのをやめてから期限切れを見た
  owner : Nat → Option Nat    -- ミューテックスの持ち主
  depth : Nat → Nat
  held : Nat → List Nat       -- スレッドが持つミューテックス
  lock : Nat → Bool           -- ミューテックスを待っている
  pend : List Nat             -- 起こした者が列に入ったら、優先度を計算し直す者
  said : List (Nat × Nat)     -- 変わったと知らされるはずの優先度
  deep : Bool                 -- 継承をたどるのを途中で打ち切ったことがある

def upd {α : Type} (f : Nat → α) (i : Nat) (v : α) : Nat → α := fun j => if j = i then v else f j

/-- スレッド 0 が走っている -/
def init (prio : Nat) : State :=
  { pl := fun t => if t = 0 then .run else .none, prio := fun _ => prio, base := fun _ => prio, hog := fun _ => false, since := fun _ => 0,
    wake := fun _ => none, tmo := fun _ => false, run := some 0, ready := fun _ => [], wait := fun _ => [], slp := [],
    owe := [], armed := none, looked := false, owner := fun _ => none, depth := fun _ => 0, held := fun _ => [],
    lock := fun _ => false, pend := [], said := [], deep := false }

def aged : Nat := 16000       -- READY_AGE_US
def realtime : Nat := 3
def levels : Nat := 4
def never : Nat := 2^64 - 1

def front (s : State) (p : Nat) : Option Nat := (s.ready p).find? fun t => !s.hog t

/-- p より下の列の先頭のうち、since より前から待つ最も古いもの -/
def oldest (s : State) : Nat → Nat → Option Nat → Option Nat
  | 0, _, b => b
  | p+1, since, b =>
    match front s p with
    | some t => if s.since t < since then oldest s p (s.since t) (some t) else oldest s p since b
    | none => oldest s p since b

def overdue (s : State) (top since now : Nat) : Option Nat :=
  if top = realtime then none else (oldest s top since none).filter fun t => decide (aged ≤ now - s.since t)

/-- n より下で、空でない一番上の列の先頭 -/
def highest (s : State) : Nat → Option (Nat × Nat)
  | 0 => none
  | p+1 => match s.ready p with
    | t :: _ => some (p, t)
    | [] => highest s p

def choose (s : State) (now : Nat) : Option Nat :=
  match highest s levels with
  | none => none
  | some (p, t) => some ((overdue s p (s.since t) now).getD t)

/-- 走っているスレッド t は譲るべきか -/
def others (s : State) (t now : Nat) (equal : Bool) : Bool :=
  (overdue s (s.prio t) never now).isSome ||
  (List.range levels).any fun p => (decide (s.prio t < p) || (equal && decide (s.prio t = p))) && !(s.ready p).isEmpty

def ins (at' : Nat → Nat) (t : Nat) : List Nat → List Nat
  | [] => [t]
  | o :: l => if at' t < at' o then t :: o :: l else o :: ins at' t l

def wakeAt (s : State) (t : Nat) : Nat := (s.wake t).getD 0
def lateAt (s : State) (now t : Nat) : Bool := decide (wakeAt s t ≤ now)
def head (s : State) : Option Nat := s.slp.head?.bind s.wake

/-- l を起こすと決める: 待ちと眠りの列から外す -/
def free (s : State) (l : List Nat) (late : Bool) : State :=
  { s with
    pl := fun t => if t ∈ l then .owe else s.pl t
    wait := fun q => (s.wait q).filter (· ∉ l)
    slp := s.slp.filter (· ∉ l)
    wake := fun t => if t ∈ l then none else s.wake t
    tmo := fun t => if t ∈ l ∧ late = true ∧ s.pl t ≠ .sleeping then true else s.tmo t
    owe := l }

def setSleep (s : State) (t : Nat) (d : Option Nat) : State :=
  match d with
  | none => s
  | some w =>
    let wake := upd s.wake t (some w)
    { s with wake, slp := ins (fun u => (wake u).getD 0) t s.slp }

/-- t の優先度: 本来のものと、t の持つミューテックスを待つ者の一番高いもの。落とされた者は誰からも借りない -/
def due (s : State) (t : Nat) : Nat :=
  if s.hog t then 0
  else ((s.held t).flatMap s.wait).foldl (fun p u => max p (s.prio u)) (s.base t)

/-- 優先度を変える。実行待ちなら新しい列の最後へ移る -/
def setPrio (s : State) (t p : Nat) : State :=
  let ready := if s.pl t = .ready then
      let out := upd s.ready (s.prio t) ((s.ready (s.prio t)).filter (· ≠ t))
      upd out p (out p ++ [t])
    else s.ready
  { s with prio := upd s.prio t p, ready, said := s.said ++ [(t, p)] }

/-- t が待つミューテックスの持ち主 -/
def lends (s : State) (t : Nat) : Option Nat :=
  match s.pl t with
  | .blocked q => s.owner q
  | _ => none

/-- t の優先度を計算し直し、変わったら t の待つミューテックスの持ち主へ伝える。n 人まで -/
def chain : Nat → State → Nat → State
  | 0, s, _ => { s with deep := true }
  | n+1, s, t =>
    if due s t = s.prio t then s
    else
      let s' := setPrio s t (due s t)
      match lends s' t with
      | some u => chain n s' u
      | none => s'

def far : Nat := 8            -- PI_CHAIN_MAX

/-- 起こした者がみな列に入った後 -/
def settle (s : State) : State :=
  if s.owe = [] then s.pend.foldl (chain far) { s with pend := [] } else s

def stop (s : State) (t : Nat) (p : Pl) : State := { s with pl := upd s.pl t p, run := none, looked := false }

inductive Action
  | new (t p : Nat)
  | ready (t since : Nat) (tmo : Bool)
  | block (q : Nat) (d : Option Nat)
  | sleep (d : Nat)
  | exit
  | one (q : Nat)
  | all (q : Nat)
  | abort (t : Nat)
  | late (now : Nat)
  | give (now : Nat)          -- cz_yield: 譲る / 続ける
  | stay (now : Nat)
  | ask (now : Nat) (r : Bool)  -- cz_should_yield
  | kick                      -- EL0 から戻された。いつかは扱わない
  | prio (t p : Nat)          -- 優先度が変わった
  | base (t p : Nat)          -- cz_thread_set_prio
  | take (m : Nat)            -- 空いたミューテックスを取る
  | again (m : Nat)           -- 持っているものをもう一度
  | busy (m : Nat)            -- cz_mutex_trylock が断られた
  | wait (m : Nat)            -- 他の者が持っている: 並ぶ
  | unlock (m : Nat)
  | hog (on : Bool)
  | pick (now : Nat) (t : Option Nat)
  | arm (d : Option Nat)
  | fired                     -- タイマー割り込み: 設定は消える
  deriving Repr

def step (s : State) (a : Action) : Option State :=
  match a with
  | .ready t since tmo =>
    match s.owe with
    | u :: rest =>
      if t = u ∧ tmo = s.tmo t then
        let s' := { s with owe := rest, pl := upd s.pl t .ready, since := upd s.since t since,
                           ready := upd s.ready (s.prio t) (s.ready (s.prio t) ++ [t]) }
        some (settle s')
      else none
    | [] => none
  | .prio t p =>
    match s.said with
    | (u, q) :: rest => if t = u ∧ p = q then some { s with said := rest } else none
    | [] => none
  | .arm d => some { s with armed := d }          -- 合っているかは pick で見る
  | _ =>
    if s.owe ≠ [] ∨ s.said ≠ [] then none else
    match a, s.run with
    | .new t p, _ =>
      if (s.pl t = .none ∨ s.pl t = .dead) ∧ p < levels then
        some { s with pl := upd s.pl t .owe, owe := [t], prio := upd s.prio t p, base := upd s.base t p, hog := upd s.hog t false, tmo := upd s.tmo t false }
      else none
    | .block q d, some t =>
      let s' := stop s t (.blocked q)
      if s.owner q = none then
        some (setSleep { s' with wait := upd s.wait q (s.wait q ++ [t]), tmo := upd s.tmo t false } t d)
      else none
    | .sleep d, some t => some (setSleep (stop s t .sleeping) t (some d))
    | .exit, some t => if s.held t = [] then some (stop s t .dead) else none       -- 持ったまま終わらない
    | .one q, _ => if s.owner q = none then some (free s ((s.wait q).take 1) false) else none
    | .all q, _ => if s.owner q = none then some (free s (s.wait q) false) else none
    | .abort t, _ =>
      if s.lock t = true then none          -- ミューテックスを待つ者は起こさない: 取るまで戻れない
      else match s.pl t with
        | .blocked _ | .sleeping => some (free s [t] true)
        | _ => none
    | .late now, _ => some { free s (s.slp.takeWhile (lateAt s now)) true with looked := true }
    | .give now, some t => if others s t now true then some { stop s t .owe with owe := [t] } else none
    | .stay now, some t => if others s t now true then none else some s
    | .ask now r, some t => if others s t now false = r then some s else none
    | .kick, some t => some { stop s t .owe with owe := [t] }
    | .base t p, _ => if levels ≤ p then none else some (chain far { s with base := upd s.base t p } t)
    | .take m, some t =>
      if s.owner m = none ∧ s.wait m = [] then
        some { s with owner := upd s.owner m (some t), depth := upd s.depth m 1, held := upd s.held t (m :: s.held t) }
      else none
    | .again m, some t => if s.owner m = some t then some { s with depth := upd s.depth m (s.depth m + 1) } else none
    | .busy m, some t => if s.owner m = none ∨ s.owner m = some t then none else some s
    | .wait m, some t =>
      match s.owner m with
      | some u =>
        if u = t then none
        else
          let s' := stop s t (.blocked m)
          some (chain far { s' with wait := upd s.wait m (s.wait m ++ [t]), tmo := upd s.tmo t false, lock := upd s.lock t true } u)
      | none => none
    | .unlock m, some t =>
      if s.owner m ≠ some t then none
      else if 1 < s.depth m then some { s with depth := upd s.depth m (s.depth m - 1) }
      else
        let out := { s with held := upd s.held t ((s.held t).filter (· ≠ m)) }
        match s.wait m with
        | [] => some (settle { out with owner := upd s.owner m none, depth := upd s.depth m 0, pend := [t] })
        | u :: _ =>                         -- 先頭にそのまま渡す
          let f := free out [u] false
          some { f with owner := upd s.owner m (some u), depth := upd s.depth m 1, held := upd out.held u (m :: s.held u),
                        lock := upd s.lock u false, pend := [u, t] }
    | .hog on, some t => some (chain far { s with hog := upd s.hog t on } t)
    | .pick now r, none =>
      if (s.looked = true ∨ s.slp = []) ∧ (s.slp = [] ∨ s.armed = head s) ∧ choose s now = r then
        match r with
        | none => some { s with looked := false }
        | some t => some { s with run := some t, pl := upd s.pl t .run, ready := upd s.ready (s.prio t) ((s.ready (s.prio t)).filter (· ≠ t)) }
      else none
    | .fired, _ => some { s with armed := none }
    | _, _ => none

inductive Reach (p : Nat) : State → Prop
  | init : Reach p (init p)
  | step {s s' a} : Reach p s → step s a = some s' → Reach p s'

end Sched
