/-!
# コア 0 のスレッドの計算が、ほかのコアへ行って帰る (`kernel/core/away.c`)

ELF アプリの EL0 の部分も、`cz_away` の計算も同じ形をしている。スレッドはコア 0 に残り、計算が帰るまで待つ。
どの Action も途中で割り込まれない: コア 0 の側はスレッドが眠るまで、ワーカーの側はロックか 1 つの確認にあたる。
最初に使うときはワーカーを起こすのでスレッドが眠る (`leaving`)。その間に終わりを告げられることがある。

確かめること: 計算が同時に 2 か所で動くことはない。帰る前に記憶を返すことはない。終わりの知らせを見落とさず、必ず終わる。
-/
namespace Trip

inductive Thr | home | leaving | waiting | over
  deriving DecidableEq, Repr
inductive Res | none | placed | running | exited
  deriving DecidableEq, Repr

structure Cfg where
  -- まずい設計のスイッチ
  forget : Bool := false      -- ワーカーを起こす間に来た知らせを、置いた後に見直さない
  hasty : Bool := false       -- スレッドが終わるのを待たずに記憶を返す

structure State where
  thr : Thr := .home
  res : Res := .none
  away : Bool := false        -- `kill` がワーカーにも知らせるべきか
  cancel : Bool := false      -- スレッドの側の印
  told : Bool := false        -- ワーカーの側の印 (`r->cancel`)
  freed : Bool := false
  deriving DecidableEq, Repr

inductive Action | go | place | start | look | call | back | kill | finish | free
  deriving DecidableEq, Repr

def step (k : Cfg) (s : State) : Action → Option State
  | .go => if s.thr = .home ∧ s.cancel = false ∧ s.freed = false then some { s with thr := .leaving, away := true } else none
  | .place =>                 -- 置くときに印は消える
    if s.thr = .leaving then some { s with thr := .waiting, res := .placed, told := s.cancel && !k.forget } else none
  | .start => if s.res = .placed then some { s with res := if s.told then .exited else .running } else none
  | .look => if s.res = .running ∧ s.told = true then some { s with res := .exited } else none
  | .call => if s.res = .running then some { s with res := .exited } else none
  | .back => if s.thr = .waiting ∧ s.res = .exited then some { s with thr := .home, res := .none, away := false } else none
  | .kill => some { s with cancel := true, told := s.told || (s.away && (s.res = .placed || s.res = .running)) }
  | .finish => if s.thr = .home ∧ s.cancel = true then some { s with thr := .over } else none
  | .free => if (s.thr = .over ∨ (k.hasty = true ∧ s.cancel = true)) ∧ s.freed = false then some { s with freed := true } else none

inductive Reach (k : Cfg) : State → Prop
  | init : Reach k {}
  | step {s s' a} : Reach k s → step k s a = some s' → Reach k s'

def Inv (s : State) : Prop :=
  (s.res ≠ .none ↔ s.thr = .waiting) ∧ (s.freed = true → s.thr = .over) ∧ (s.thr = .waiting ∨ s.thr = .leaving → s.away = true) ∧
  (s.cancel = true → s.res = .placed ∨ s.res = .running → s.told = true)

theorem reach_inv {k : Cfg} (hf : k.forget = false) (hh : k.hasty = false) {s : State} (r : Reach k s) : Inv s := by
  induction r with
  | init => simp [Inv]
  | @step s s' a _ h ih =>
    obtain ⟨thr, res, away, cancel, told, freed⟩ := s
    cases a <;> simp only [step, hf, hh] at h <;> (try split at h) <;> simp at h <;> subst h <;>
      cases thr <;> cases res <;> cases away <;> cases cancel <;> cases told <;> cases freed <;> simp_all [Inv]

/-- T1. 計算がワーカーで動いている間、スレッドは待っている: 2 か所で同時に動くことはない -/
theorem one_place {k : Cfg} (hf : k.forget = false) (hh : k.hasty = false) {s : State} (r : Reach k s) (h : s.res = .running) :
    s.thr = .waiting := (reach_inv hf hh r).1.1 (by simp [h])

/-- T2. 記憶を返した後に、ワーカーが触ることはない -/
theorem no_use_after_free {k : Cfg} (hf : k.forget = false) (hh : k.hasty = false) {s : State} (r : Reach k s)
    (h : s.freed = true) : s.res = .none := by
  have I := reach_inv hf hh r
  have := I.2.1 h
  cases e : s.res with
  | none => rfl
  | _ => have := I.1.1 (by simp [e]); simp_all

/-- 終わりを告げた後の次の一歩 -/
def next (s : State) : Action := match s.thr, s.res with
  | .leaving, _ => .place | .waiting, .placed => .start | .waiting, .running => .look | .waiting, _ => .back
  | .home, _ => .finish | .over, _ => .free

/-- 終わるまでに残っている手数 -/
def left (s : State) : Nat :=
  (match s.thr, s.res with
  | .leaving, _ => 6 | .waiting, .placed => 5 | .waiting, .running => 4 | .waiting, _ => 3 | .home, _ => 2 | .over, _ => 1) +
  if s.freed then 0 else 1

/-- T3. 終わりを告げた後は、どの一歩も終わりへ近づき、終わるまで次の一歩が必ずある。
    ワーカーで動いているときの一歩は「見る」で、割り込みがすぐに見させる -/
theorem ends {k : Cfg} (hf : k.forget = false) (hh : k.hasty = false) {s : State} (r : Reach k s) (hc : s.cancel = true) :
    (∀ a s', a ≠ .kill → step k s a = some s' → left s' < left s) ∧
    (s.freed = true ∨ (step k s (next s)).isSome = true) := by
  have I := reach_inv hf hh r
  obtain ⟨thr, res, away, cancel, told, freed⟩ := s
  constructor
  · intro a s' _ h
    cases a <;> simp only [step, hf, hh] at h <;> (try split at h) <;> simp at h <;> try subst h
    all_goals cases thr <;> cases res <;> cases told <;> cases freed <;> simp_all [Inv, left]
  · cases thr <;> cases res <;> cases told <;> cases freed <;> simp_all [Inv, next, step]

def run (k : Cfg) (s : State) : List Action → Option State
  | [] => some s
  | a :: as => (step k s a).bind fun s => run k s as

/-- まずい設計 1: 起こす間の知らせを見直さない。計算は自分から帰らない限り、帰る理由がない -/
theorem bad_forget : (match run { forget := true } {} [.go, .kill, .place, .start] with
    | some s => s.cancel && decide (s.res = .running) && (step { forget := true } s .look).isNone | none => false) = true := by decide
/-- まずい設計 2: 待たずに記憶を返す -/
theorem bad_hasty : (match run { hasty := true } {} [.go, .place, .start, .kill, .free] with
    | some s => s.freed && decide (s.res = .running) | none => false) = true := by decide
/-- 行って、呼び出しで帰り、また行けること -/
theorem good_run : (run {} {} [.go, .place, .start, .call, .back, .go, .place, .start, .kill, .look, .back, .finish, .free]).isSome = true := by decide

end Trip
#print axioms Trip.one_place
#print axioms Trip.no_use_after_free
#print axioms Trip.ends
