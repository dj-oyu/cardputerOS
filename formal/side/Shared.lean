/-
js.c の共用の変数 

J.changed の形: JS が「変わった」の印 (ビットの集まり) を足し、アプリが読んで消す。
集まりは Nat → Bool で表す。got は、アプリが受け取った印の合計。
-/
namespace Shared
abbrev Bits := Nat → Bool
def none' : Bits := fun _ => false
def or (a b : Bits) : Bits := fun i => a i || b i

structure State where
  flag : Bits := none'
  got : Bits := none'
  sent : Bits := none'
  tmpJ : Bits := none'     -- JS が読んだ途中の値
  tmpA : Bits := none'     -- アプリが読んだ途中の値

inductive Act
  | fetchOr (b : Bits) | exchange                    -- 正しい設計: 1 命令で行う
  | loadJ | storeJ (b : Bits) | loadA | clearA       -- 今の C の形 (J.changed |= x; n = J.changed; J.changed = 0)

def step (s : State) : Act → State
  | .fetchOr b => { s with flag := or s.flag b, sent := or s.sent b }
  | .exchange => { s with got := or s.got s.flag, flag := none' }
  | .loadJ => { s with tmpJ := s.flag }
  | .storeJ b => { s with flag := or s.tmpJ b, sent := or s.sent b }
  | .loadA => { s with tmpA := s.flag }
  | .clearA => { s with got := or s.got s.tmpA, flag := none' }

def Act.atomic : Act → Bool | .fetchOr _ | .exchange => true | _ => false

/-- 1 命令で足し、1 命令で受け取れば、送った印は「残っている」か「受け取った」かのどちらか。失われない -/
theorem no_lost_news (as : List Act) (h : ∀ a ∈ as, a.atomic = true) (i : Nat) :
    (as.foldl step {}).sent i = ((as.foldl step {}).flag i || (as.foldl step {}).got i) := by
  suffices ∀ s : State, s.sent i = (s.flag i || s.got i) →
      (as.foldl step s).sent i = ((as.foldl step s).flag i || (as.foldl step s).got i) from this {} rfl
  induction as with
  | nil => intro s hs; exact hs
  | cons a as ih =>
    intro s hs
    refine ih (fun b hb => h b (by simp [hb])) _ ?_
    have := h a (by simp)
    cases a <;> simp [Act.atomic] at this <;> simp [step, or, none', hs]
    · cases s.flag i <;> cases s.got i <;> simp
    · cases s.flag i <;> cases s.got i <;> simp

def one (n : Nat) : Bits := fun i => i == n
/-- 今の形のまま別のコアに移すと: 読んでから消す間の知らせが消える -/
theorem bad_clear : let s := [Act.loadA, .fetchOr (one 0), .clearA].foldl step {}
    s.sent 0 = true ∧ s.flag 0 = false ∧ s.got 0 = false := by decide
/-- 足す側が割り込まれると: 受け取り済みの知らせがよみがえる -/
theorem bad_or : let s := [Act.fetchOr (one 0), .loadJ, .exchange, .storeJ (one 1)].foldl step {}
    s.got 0 = true ∧ s.flag 0 = true := by decide

/-! 途中で書き換わる文字列 (J.go, J.say): 2 語の文字列を、書く途中で読む -/
structure Str where
  a : Nat := 0
  b : Nat := 0
  deriving DecidableEq
/-- ロックなしの写しは、どの時点にも存在しなかった文字列を読む -/
theorem torn : let s0 : Str := ⟨1, 1⟩; let s1 := { s0 with a := 2 }; let s2 := { s1 with b := 2 }
    let read : Str := ⟨s1.a, s1.b⟩; read ≠ s0 ∧ read ≠ s2 := by decide

/-! 中止の印 (J.stop): 仕事ごとに別の印なら、前の仕事への中止が次に効くことも、消えることもない -/
inductive SA | stop (t : Nat) | begin (t : Nat)
def sstep (shared : Bool) (f : Nat → Bool) : SA → (Nat → Bool)
  | .stop t => fun i => if shared then true else if i = t then true else f i
  | .begin _ => if shared then fun _ => false else f            -- 共用の印は、始めるときに消す必要がある
theorem stop_stays (as : List SA) (t : Nat) (f : Nat → Bool) (h : f t = true) : (as.foldl (sstep false) f) t = true := by
  induction as generalizing f with
  | nil => exact h
  | cons a as ih => refine ih _ ?_; cases a <;> simp [sstep, h]
theorem bad_shared_stop : ([SA.stop 0, .begin 1].foldl (sstep true) fun _ => false) 0 = false := by decide
end Shared
#print axioms Shared.no_lost_news
#print axioms Shared.stop_stays
