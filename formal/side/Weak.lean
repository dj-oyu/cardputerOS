import Ring
/-
弱いメモリでの受け渡し 

C11 の happens-before を時計で表す。書く側 P と読む側 C は、それぞれ自分の時計を持つ。
・位置 wr / rd の読み込みは、すでに見た値以上なら「古い値」を返してよい。
・release で書いた値を acquire で読んだときだけ、相手の時計 (そこまでの出来事) が伝わる。
・中身 (slot) は普通の読み書き。相手の最後の出来事を知らずに触ったら race = true とする。
読む側は、位置を進めるまで中身を何度読んでもよい (文字列をその場で使う場合)。
-/
namespace Weak

structure Cfg where
  N : Nat
  syncWr : Bool := true     -- wr を release で書き、acquire で読む
  syncRd : Bool := true     -- rd を release で書き、acquire で読む

structure State where
  -- 書く側
  wr : Nat := 0
  rdSeen : Nat := 0
  filled : Bool := false    -- 中身を書いたが、wr はまだ
  pClk : Nat := 0           -- 自分の時計
  pKnows : Nat := 0         -- 読む側の時計のうち、知っているところ
  wrMsg : Nat → Nat := fun _ => 0   -- 値 n とともに伝わる P の時計
  -- 読む側
  rd : Nat := 0
  wrSeen : Nat := 0
  got : Option Nat := none
  cClk : Nat := 0
  cKnows : Nat := 0
  rdMsg : Nat → Nat := fun _ => 0
  -- 共有の中身
  mem : Nat → Nat := fun _ => 0
  lastW : Nat → Nat := fun _ => 0
  lastR : Nat → Nat := fun _ => 0
  race : Bool := false
  -- 証明のための記録
  val : Nat → Nat := fun _ => 0     -- j 番目に送った値
  tw : Nat → Nat := fun _ => 0      -- それを書いた時刻
  tr : Nat → Nat := fun _ => 0      -- それを最後に読んだ時刻
  out : List Nat := []

def upd (f : Nat → Nat) (i v : Nat) : Nat → Nat := fun j => if j = i then v else f j

inductive Act
  | write (x : Nat) | storeWr | loadRd (m : Nat)
  | loadWr (n : Nat) | read | storeRd

def step (k : Cfg) (s : State) : Act → Option State
  | .write x =>
    if s.filled = false ∧ s.wr < s.rdSeen + k.N then
      some { s with mem := upd s.mem (s.wr % k.N) x, pClk := s.pClk + 1, lastW := upd s.lastW (s.wr % k.N) (s.pClk + 1), filled := true, race := s.race || decide (s.pKnows < s.lastR (s.wr % k.N)), val := upd s.val s.wr x, tw := upd s.tw s.wr (s.pClk + 1) }
    else none
  | .storeWr =>
    if s.filled then some { s with wr := s.wr + 1, filled := false, wrMsg := upd s.wrMsg (s.wr + 1) (if k.syncWr then s.pClk else 0) }
    else none
  | .loadRd m =>
    if s.rdSeen ≤ m ∧ m ≤ s.rd then some { s with rdSeen := m, pKnows := max s.pKnows (s.rdMsg m) } else none
  | .loadWr n =>
    if s.wrSeen ≤ n ∧ n ≤ s.wr then some { s with wrSeen := n, cKnows := max s.cKnows (s.wrMsg n) } else none
  | .read =>
    if s.rd < s.wrSeen then
      some { s with got := some (s.mem (s.rd % k.N)), cClk := s.cClk + 1, lastR := upd s.lastR (s.rd % k.N) (s.cClk + 1), race := s.race || decide (s.cKnows < s.lastW (s.rd % k.N)), tr := upd s.tr s.rd (s.cClk + 1) }
    else none
  | .storeRd =>
    match s.got with
    | some v => some { s with rd := s.rd + 1, got := none, out := s.out ++ [v], rdMsg := upd s.rdMsg (s.rd + 1) (if k.syncRd then s.cClk else 0) }
    | none => none

inductive Reach (k : Cfg) : State → Prop
  | init : Reach k {}
  | step {s s' a} : Reach k s → step k s a = some s' → Reach k s'

def run (k : Cfg) (s : State) : List Act → Option State
  | [] => some s
  | a :: as => (step k s a).bind fun s' => run k s' as

structure Inv (k : Cfg) (s : State) : Prop where
  o1 : s.rdSeen ≤ s.rd
  o2 : s.rd ≤ s.wrSeen
  o3 : s.wrSeen ≤ s.wr
  o4 : s.wr ≤ s.rdSeen + k.N
  o5 : s.filled = true → s.wr < s.rdSeen + k.N
  g : ∀ v, s.got = some v → s.rd < s.wrSeen ∧ v = s.val s.rd
  -- 時計
  w1 : ∀ j, j < s.wr ∨ (j = s.wr ∧ s.filled = true) → s.tw j ≤ s.pClk
  w2 : ∀ j n, j < n → n ≤ s.wr → s.tw j ≤ s.wrMsg n
  w3 : ∀ j, j < s.wrSeen → s.tw j ≤ s.cKnows
  r1 : ∀ j, s.tr j ≤ s.cClk
  r2 : ∀ j m, j < m → m ≤ s.rd → s.tr j ≤ s.rdMsg m
  r3 : ∀ j, j < s.rdSeen → s.tr j ≤ s.pKnows
  -- 中身
  c : ∀ j, s.rd ≤ j → (j < s.wr ∨ (j = s.wr ∧ s.filled = true)) → s.mem (j % k.N) = s.val j ∧ s.lastW (j % k.N) = s.tw j
  l : ∀ i, s.lastR i = 0 ∨ ∃ j, j < s.wrSeen ∧ j % k.N = i ∧ s.lastR i ≤ s.tr j
  nr : s.race = false
  olen : s.out.length = s.rd
  oval : ∀ j, (h : j < s.out.length) → s.out[j] = s.val j

theorem inv_init (k : Cfg) : Inv k {} := by constructor <;> simp

/-! 操作ごとに 1 つの補題にする: 並列に検査できる -/

theorem step_write {k : Cfg} {s s' : State} {x} (I : Inv k s)
    (h : step k s (.write x) = some s') : Inv k s' := by
  obtain ⟨o1, o2, o3, o4, o5, g, w1, w2, w3, r1, r2, r3, c, l, nr, olen, oval⟩ := I
  simp only [step] at h; split at h <;> simp at h
  rename_i hg; obtain ⟨hf, hb⟩ := hg
  -- 同じ場所を使う前の値は、もう読み終えたと知っている
  have safe : s.lastR (s.wr % k.N) ≤ s.pKnows := by
    rcases l (s.wr % k.N) with h0 | ⟨j, hj, he, hle⟩
    · omega
    · have : j < s.rdSeen := Classical.byContradiction fun hn => Ring.mod_ne (N := k.N) (a := j) (b := s.wr) (by omega) (by omega) he
      exact Nat.le_trans hle (r3 j this)
  have apart : ∀ j, s.rd ≤ j → j < s.wr → j % k.N ≠ s.wr % k.N := fun j h1 h2 => Ring.mod_ne h2 (by omega)
  subst h
  constructor <;> (try simp only [upd])
  case nr => simp [nr]; omega
  case c =>
    intro j h1 h2
    by_cases e : j = s.wr
    · subst e; simp
    · have := apart j h1 (by omega); simp [this, e]; exact c j h1 (by omega)
  case oval => intro j h; have := oval j h; rw [this, ite_eq_right (by omega)]
  case g => intro v hv; have := g v hv; refine ⟨this.1, ?_⟩; rw [ite_eq_right (by omega)]; exact this.2
  all_goals first | assumption | grind

theorem step_storeWr {k : Cfg} (hw : k.syncWr = true) {s s' : State} (I : Inv k s)
    (h : step k s (.storeWr) = some s') : Inv k s' := by
  obtain ⟨o1, o2, o3, o4, o5, g, w1, w2, w3, r1, r2, r3, c, l, nr, olen, oval⟩ := I
  simp only [step] at h; split at h <;> simp at h
  rename_i hf; subst h
  constructor <;> (try simp only [upd, hw])
  case oval => exact oval
  all_goals first | assumption | grind

theorem step_loadRd {k : Cfg} {s s' : State} {m} (I : Inv k s)
    (h : step k s (.loadRd m) = some s') : Inv k s' := by
  obtain ⟨o1, o2, o3, o4, o5, g, w1, w2, w3, r1, r2, r3, c, l, nr, olen, oval⟩ := I
  simp only [step] at h; split at h <;> simp at h
  subst h
  constructor <;> (try simp only [])
  case oval => exact oval
  all_goals first | assumption | grind

theorem step_loadWr {k : Cfg} {s s' : State} {n} (I : Inv k s)
    (h : step k s (.loadWr n) = some s') : Inv k s' := by
  obtain ⟨o1, o2, o3, o4, o5, g, w1, w2, w3, r1, r2, r3, c, l, nr, olen, oval⟩ := I
  simp only [step] at h; split at h <;> simp at h
  subst h
  constructor <;> (try simp only [])
  case oval => exact oval
  case l => intro i; rcases l i with h | ⟨j, h1, h2⟩; exact .inl h; exact .inr ⟨j, by omega, h2⟩
  all_goals first | assumption | grind

theorem step_read {k : Cfg} {s s' : State} (I : Inv k s)
    (h : step k s (.read) = some s') : Inv k s' := by
  obtain ⟨o1, o2, o3, o4, o5, g, w1, w2, w3, r1, r2, r3, c, l, nr, olen, oval⟩ := I
  simp only [step] at h; split at h <;> simp at h
  rename_i hg
  have hc := c s.rd (Nat.le_refl _) (by omega)
  have := w3 s.rd hg
  subst h
  constructor <;> (try simp only [upd])
  case nr => simp [nr, hc.2]; omega
  case l =>
    intro i
    by_cases e : i = s.rd % k.N
    · exact .inr ⟨s.rd, hg, e.symm, by simp [e]⟩
    · rcases l i with h | ⟨j, h1, h2, h3⟩
      · exact .inl (by simp [e, h])
      · refine .inr ⟨j, h1, h2, ?_⟩
        have : j ≠ s.rd := by intro x; subst x; exact e h2.symm
        simp [e, this, h3]
  case oval => exact oval
  all_goals first | assumption | grind

theorem step_storeRd {k : Cfg} (hr : k.syncRd = true) {s s' : State} (I : Inv k s)
    (h : step k s (.storeRd) = some s') : Inv k s' := by
  obtain ⟨o1, o2, o3, o4, o5, g, w1, w2, w3, r1, r2, r3, c, l, nr, olen, oval⟩ := I
  simp only [step] at h; split at h <;> simp at h
  rename_i v hv; have hg := g v hv
  subst h
  constructor <;> (try simp only [upd, hr])
  case oval =>
    intro j h; simp at h
    by_cases e : j < s.out.length
    · rw [List.getElem_append_left e]; exact oval j e
    · have : j = s.out.length := by omega
      subst this; simp [olen, hg.2]
  all_goals first | assumption | grind

theorem inv_step {k : Cfg} (hw : k.syncWr = true) (hr : k.syncRd = true) {s s' : State} {a : Act} (I : Inv k s)
    (h : step k s a = some s') : Inv k s' := by
  cases a with
  | write x => exact step_write I h
  | storeWr => exact step_storeWr hw I h
  | loadRd m => exact step_loadRd I h
  | loadWr n => exact step_loadWr I h
  | read => exact step_read I h
  | storeRd => exact step_storeRd hr I h

theorem inv_reach {k : Cfg} (hw : k.syncWr = true) (hr : k.syncRd = true) {s : State} (r : Reach k s) : Inv k s := by
  induction r with
  | init => exact inv_init k
  | step _ h ih => exact inv_step hw hr ih h

/-- 中身への読み書きは決して競合しない (両側の release / acquire があるとき) -/
theorem race_free {k : Cfg} (hw : k.syncWr = true) (hr : k.syncRd = true) {s : State} (r : Reach k s) : s.race = false :=
  (inv_reach hw hr r).nr

/-- 受け取った列は、送った列の先頭部分そのもの -/
theorem delivered {k : Cfg} (hw : k.syncWr = true) (hr : k.syncRd = true) {s : State} (r : Reach k s) :
    s.out.length = s.rd ∧ s.rd ≤ s.wr ∧ ∀ j, (h : j < s.out.length) → s.out[j] = s.val j := by
  have I := inv_reach hw hr r
  exact ⟨I.olen, by have := I.o2; have := I.o3; omega, I.oval⟩

def raced (o : Option State) : Bool := match o with | some s => s.race | none => false
/-- wr 側の順序付けがない: 中身が届く前に「届いた」と見える -/
theorem bad_relaxed_wr : raced (run { N := 2, syncWr := false } {} [.write 7, .storeWr, .loadWr 1, .read]) = true := by decide
/-- rd 側の順序付けがない: まだ読んでいるかもしれない場所へ次を書く -/
theorem bad_relaxed_rd : raced (run { N := 1, syncRd := false } {}
    [.write 7, .storeWr, .loadWr 1, .read, .storeRd, .loadRd 1, .write 8]) = true := by decide
end Weak
#print axioms Weak.race_free
#print axioms Weak.delivered
namespace Weak
/-- 空回りしていないこと: 大きさ 1 の輪で 2 つ続けて届く。1 つの値を 2 回読んでもよい -/
theorem good_run : (match run { N := 1 } {} [.write 7, .storeWr, .loadWr 1, .read, .read, .storeRd, .loadRd 1,
    .write 8, .storeWr, .loadWr 2, .read, .storeRd] with | some s => !s.race && s.out == [7, 8] | none => false) = true := by decide
/-- 読む側が rd を進めるまで、大きさ 1 の輪には次を書けない -/
theorem good_block : (run { N := 1 } {} [.write 7, .storeWr, .loadWr 1, .read, .write 8]).isNone = true := by decide
end Weak
