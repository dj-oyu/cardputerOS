/-
眠りと起床 

送る側: wr を進める → 呼び鈴 (メールボックス) を鳴らす。
眠る側: 呼び鈴を消す → wr を読む → 空なら WFI。呼び鈴が鳴っていれば WFI はすぐ終わる。
wr の読み込みは古い値を返しうる。「呼び鈴を見たなら、その前の wr が見える」のは、両側にバリアがあるときだけ。
-/
namespace Bell
structure Cfg where
  barrier : Bool := true     -- 鳴らす前と、消した後の DSB
  clearLate : Bool := false  -- wr を読んでから呼び鈴を消す

inductive Pc | run | cleared | checked | asleep deriving DecidableEq

structure State where
  wr : Nat := 0
  rung : Nat := 0            -- 最後に鳴らしたときの wr
  bell : Bool := false
  floor : Nat := 0           -- 眠る側が必ず見える wr
  seen : Nat := 0            -- 眠る側が読んで処理した wr
  pc : Pc := .run

inductive Act | send | ring | clear | load (n : Nat) | sleep | wake

def step (k : Cfg) (s : State) : Act → Option State
  | .send => some { s with wr := s.wr + 1 }
  | .ring => some { s with rung := s.wr, bell := true }
  | .clear =>
    if s.pc = (if k.clearLate then .cleared else .run) then
      some { s with bell := false, pc := (if k.clearLate then .checked else .cleared), floor := if k.barrier ∧ s.bell then max s.floor s.rung else s.floor }
    else none
  | .load n =>
    if s.pc = (if k.clearLate then .run else .cleared) ∧ s.seen ≤ n ∧ s.floor ≤ n ∧ n ≤ s.wr then
      some { s with pc := if n = s.seen then (if k.clearLate then .cleared else .checked) else .run, seen := n } else none
  | .sleep => if s.pc = .checked then some { s with pc := .asleep } else none
  | .wake => if s.pc = .asleep ∧ s.bell then some { s with pc := .run } else none

inductive Reach (k : Cfg) : State → Prop
  | init : Reach k {}
  | step {s s' a} : Reach k s → step k s a = some s' → Reach k s'

structure Inv (s : State) : Prop where
  a : s.rung ≤ s.wr
  b : s.bell = false → s.rung ≤ s.floor
  c : s.pc = .checked ∨ s.pc = .asleep → s.floor ≤ s.seen
  d : s.seen ≤ s.wr
  e : s.floor ≤ s.wr

theorem inv_reach {k : Cfg} (h1 : k.barrier = true) (h2 : k.clearLate = false) {s : State} (r : Reach k s) : Inv s := by
  induction r with
  | init => constructor <;> simp
  | @step s s' a _ h ih =>
    obtain ⟨a1, b, c, d, e⟩ := ih
    cases a <;> simp only [step, h1, h2, Bool.false_eq_true, ite_false, true_and] at h
    case send => simp at h; subst h; constructor <;> grind
    case ring => simp at h; subst h; constructor <;> grind
    all_goals (split at h <;> simp at h; subst h; constructor <;> grind)

/-- 鳴らし終えた知らせを見ないまま、起こす呼び鈴もなしに眠り続けることはない -/
theorem no_lost_wakeup {k : Cfg} (h1 : k.barrier = true) (h2 : k.clearLate = false) {s : State} (r : Reach k s)
    (hs : s.pc = .asleep) (hb : s.bell = false) : s.rung ≤ s.seen := by
  have I := inv_reach h1 h2 r
  exact Nat.le_trans (I.b hb) (I.c (.inr hs))

def run (k : Cfg) (s : State) : List Act → Option State
  | [] => some s
  | a :: as => (step k s a).bind fun s' => run k s' as
def stuck (o : Option State) : Bool := match o with
  | some s => s.pc = .asleep && !s.bell && decide (s.seen < s.rung) | none => false
/-- バリアなし: 呼び鈴は消したのに wr は古く見え、そのまま眠る -/
theorem bad_no_barrier : stuck (run { barrier := false } {} [.send, .ring, .clear, .load 0, .sleep]) = true := by decide
/-- 確認してから消す: その間の知らせが消える -/
theorem bad_clear_late : stuck (run { clearLate := true } {} [.load 0, .send, .ring, .clear, .sleep]) = true := by decide
end Bell
#print axioms Bell.no_lost_wakeup
