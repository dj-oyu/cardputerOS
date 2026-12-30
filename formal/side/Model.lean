/-
ワーカーコアのグループ: 設計のモデル 

コア 1..3 を nc 個のワーカー、仕事を nt 個のタスクとして番号で表す。
タスクは 1 つのグループに属する。グループ 0 はカーネル (HDMI、カメラなど)。
1 つの Action は、ロックを持って行う 1 回の状態変更にあたる。
どの順に起きてもよい (非決定的)。メモリ順序と実際の時間は扱わない。
-/
namespace Groups

/-- p を満たす i < n の個数 -/
def cnt : Nat → (Nat → Bool) → Nat
  | 0, _ => 0
  | n+1, p => cnt n p + (if p n then 1 else 0)

def upd {α : Type} (f : Nat → α) (i : Nat) (v : α) : Nat → α :=
  fun j => if j = i then v else f j

inductive TS
  | new | ready | running
  | waitReply      -- コア 0 に依頼し、返事を待つ (コア 0 がこちらのメモリを読んでいる)
  | waitEvent      -- 出来事 (タイマー、クリック、読み込み) を待つ
  | done
  deriving DecidableEq, Repr

structure Cfg where
  nc : Nat
  nt : Nat
  grp : Nat → Nat
  quota : Nat → Nat          -- グループが同時に使えるコア
  slots : Nat → Nat          -- グループの作業メモリの数
  yieldable : Nat → Bool     -- JS: true、構文解析と短い項目: false
  -- 以下は「まずい設計」を試すためのスイッチ。正しい設計ではすべて false
  slotByCore : Bool := false -- 作業メモリを物理コア番号で選ぶ
  ignoreDue : Bool := false  -- 眠る直前に来た出来事を見ない
  dropServing : Bool := false-- 返事を待つタスクも中止で即座に捨てる

structure Good (k : Cfg) : Prop where
  a : k.slotByCore = false
  b : k.ignoreDue = false
  c : k.dropServing = false

structure State where
  core : Nat → Option Nat
  st : Nat → TS
  slot : Nat → Option Nat    -- 始まってから終わるまで持つ作業メモリ
  due : Nat → Bool           -- まだ見ていない出来事がある
  serving : Nat → Bool       -- コア 0 がこのタスクのメモリを使っている
  cancel : Nat → Bool
  freed : Nat → Bool         -- グループのメモリを返した
  limit : Nat                -- 電源管理が許すワーカーの数
  hold : Nat                 -- カーネルが空けておいてほしい数

def init (limit : Nat) : State :=
  { core := fun _ => none, st := fun _ => .new, slot := fun _ => none, due := fun _ => false,
    serving := fun _ => false, cancel := fun _ => false, freed := fun _ => false, limit, hold := 0 }

def busy (k : Cfg) (s : State) : Nat := cnt k.nc fun c => (s.core c).isSome
def used (k : Cfg) (s : State) (g : Nat) : Nat :=
  cnt k.nt fun t => decide (k.grp t = g) && decide (s.st t = .running)
def TS.live : TS → Bool
  | .new | .done => false
  | _ => true
def live (k : Cfg) (s : State) (g : Nat) : Nat :=
  cnt k.nt fun t => decide (k.grp t = g) && (s.st t).live
def slotUsers (k : Cfg) (s : State) (g j : Nat) : Nat :=
  cnt k.nt fun t => decide (k.grp t = g) && decide (s.slot t = some j)

inductive Action
  | submit (t : Nat)
  | dispatch (c t j : Nat)    -- コア c でタスク t を始める/再開する。初回は作業メモリ j を取る
  | yield (c : Nat)
  | request (c : Nat)
  | reply (t : Nat)
  | park (c : Nat)
  | event (t : Nat)
  | finish (c : Nat)
  | cancel (g : Nat)
  | drop (t : Nat)
  | free (g : Nat)
  | setLimit (n : Nat)
  | setHold (n : Nat)
  deriving Repr

def reserve (s : State) (g : Nat) : Nat := if g = 0 then 0 else s.hold

def slotOk (k : Cfg) (s : State) (t j : Nat) : Prop :=
  k.slotByCore = true ∨ s.slot t ≠ none ∨ (j < k.slots (k.grp t) ∧ slotUsers k s (k.grp t) j = 0)
instance (k : Cfg) (s : State) (t j : Nat) : Decidable (slotOk k s t j) := by
  unfold slotOk; infer_instance

def newSlot (k : Cfg) (s : State) (c t j : Nat) : Option Nat :=
  if k.slotByCore then some c else if s.slot t = none then some j else s.slot t

def canDispatch (k : Cfg) (s : State) (c t j : Nat) : Prop :=
  c < k.nc ∧ s.core c = none ∧ t < k.nt ∧ s.st t = .ready ∧ s.cancel (k.grp t) = false ∧
  used k s (k.grp t) < k.quota (k.grp t) ∧ busy k s + reserve s (k.grp t) < s.limit ∧ slotOk k s t j
instance (k : Cfg) (s : State) (c t j : Nat) : Decidable (canDispatch k s c t j) := by
  unfold canDispatch; infer_instance

def canDrop (k : Cfg) (s : State) (t : Nat) : Prop :=
  s.cancel (k.grp t) = true ∧
  (s.st t = .ready ∨ s.st t = .waitEvent ∨ (k.dropServing = true ∧ s.st t = .waitReply))
instance (k : Cfg) (s : State) (t : Nat) : Decidable (canDrop k s t) := by
  unfold canDrop; infer_instance

/-- none: その状態では起きない -/
def step (k : Cfg) (s : State) : Action → Option State
  | .submit t =>
    if t < k.nt ∧ s.st t = .new ∧ s.cancel (k.grp t) = false then
      some { s with st := upd s.st t .ready } else none
  | .dispatch c t j =>
    if canDispatch k s c t j then
      some { s with core := upd s.core c (some t), st := upd s.st t .running,
                    slot := upd s.slot t (newSlot k s c t j) } else none
  | .yield c =>
    match s.core c with
    | some t => if k.yieldable t then
        some { s with core := upd s.core c none, st := upd s.st t .ready } else none
    | none => none
  | .request c =>
    match s.core c with
    | some t => if k.yieldable t then
        some { s with core := upd s.core c none, st := upd s.st t .waitReply,
                      serving := upd s.serving t true } else none
    | none => none
  | .reply t =>
    if s.serving t then
      some { s with serving := upd s.serving t false,
                    st := if s.st t = .waitReply then upd s.st t .ready else s.st } else none
  | .park c =>
    match s.core c with
    | some t => if k.yieldable t then
        if s.due t = true ∧ k.ignoreDue = false then some { s with due := upd s.due t false }
        else some { s with core := upd s.core c none, st := upd s.st t .waitEvent } else none
    | none => none
  | .event t =>
    if (s.st t).live then
      if s.st t = .waitEvent then some { s with st := upd s.st t .ready }
      else some { s with due := upd s.due t true } else none
  | .finish c =>
    match s.core c with
    | some t => some { s with core := upd s.core c none, st := upd s.st t .done, slot := upd s.slot t none }
    | none => none
  | .cancel g => some { s with cancel := upd s.cancel g true }
  | .drop t =>
    if canDrop k s t then some { s with st := upd s.st t .done, slot := upd s.slot t none } else none
  | .free g =>
    if s.cancel g = true ∧ live k s g = 0 then some { s with freed := upd s.freed g true } else none
  | .setLimit n => if n ≤ k.nc then some { s with limit := n } else none
  | .setHold n => some { s with hold := n }

inductive Reach (k : Cfg) (n : Nat) : State → Prop
  | init : Reach k n (init n)
  | step {s s' a} : Reach k n s → step k s a = some s' → Reach k n s'

def run (k : Cfg) (s : State) : List Action → Option State
  | [] => some s
  | a :: as => (step k s a).bind fun s' => run k s' as

end Groups
