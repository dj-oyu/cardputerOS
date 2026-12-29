import Model
/-!
# 並列計算の仕事とワーカーコア (`kernel/core/smp.c`)

`cz_parallel_for` の仕事は呼び出し元のスタックにあり、行列につながれる。ワーカーは起こされると行列を見て、
空きがあれば加わり、終わるともう一度見る。貸し出し中 (`lent`、`resident.c`) のコアは加わらない。
どの Action も、同じ 1 つのロックを持って行う 1 回の処理にあたる。項目は十分に多いとする。

確かめること: 仕事の記憶がなくなった後に触るコアはない。使えるコアが眠ったまま残ることはない。
-/
namespace Jobs
open Groups (cnt upd)

inductive JS | new | opened | closed | gone
  deriving DecidableEq, Repr

structure Cfg where
  nc : Nat
  nj : Nat
  -- 以下は「まずい設計」のスイッチ
  twice : Bool := false       -- 貸し出し中で、まだ項目を計算しているコアを 2 つと数える
  quiet : Bool := false       -- 上限を上げても、眠っているコアを起こさない
  early : Bool := false       -- 加わったコアを待たずに戻る

structure State where
  gang : Nat → Option Nat     -- コアが加わっている仕事
  lent : Nat → Bool
  rung : Nat → Bool           -- 起こされたか、これからもう一度行列を見る
  job : Nat → JS
  limit : Nat

def init (limit : Nat) : State := { gang := fun _ => none, lent := fun _ => false, rung := fun _ => false, job := fun _ => .new, limit }

def busy (s : State) (c : Nat) : Bool := s.lent c || (s.gang c).isSome
def used (k : Cfg) (s : State) : Nat :=
  if k.twice then cnt k.nc s.lent + cnt k.nc (fun c => (s.gang c).isSome) else cnt k.nc (busy s)
def idle (s : State) (c : Nat) : Bool := !busy s c
/-- 仕事のないコアで、起こされてもいないもの -/
def asleep (s : State) (c : Nat) : Bool := idle s c && !s.rung c
def room (k : Cfg) (s : State) : Nat := s.limit - used k s
/-- 番号の小さい方から n 個の空きコアを起こす -/
def ring (s : State) (n : Nat) (c : Nat) : Bool := s.rung c || (idle s c && decide (cnt c (idle s) < n))

inductive Action
  | submit (j : Nat)
  | look (c j : Nat)          -- 起こされたコアが行列を見て、仕事 j に加わる
  | sleep (c : Nat)           -- 見たが、加われるものがない
  | done (c : Nat)
  | close (j : Nat)           -- 呼び出し元が、項目がなくなったので行列から外す
  | ret (j : Nat)             -- 呼び出し元が戻る
  | lend (c : Nat)
  | unlend (c : Nat)
  | setLimit (n : Nat)
  deriving Repr

instance (n : Nat) (p : Nat → Prop) [DecidablePred p] : Decidable (∀ c, c < n → p c) :=
  decidable_of_iff (∀ c ∈ List.range n, p c) (by simp)

def step (k : Cfg) (s : State) : Action → Option State
  | .submit j => if j < k.nj ∧ s.job j = .new then some { s with job := upd s.job j .opened, rung := ring s (room k s) } else none
  | .look c j =>
    if c < k.nc ∧ s.rung c = true ∧ busy s c = false ∧ 0 < room k s ∧ s.job j = .opened then
      some { s with gang := upd s.gang c (some j) } else none
  | .sleep c =>
    if c < k.nc ∧ s.rung c = true ∧ s.gang c = none ∧ (s.lent c = true ∨ room k s = 0 ∨ ∀ j, j < k.nj → s.job j ≠ .opened) then
      some { s with rung := upd s.rung c false } else none
  | .done c => if c < k.nc ∧ (s.gang c).isSome then some { s with gang := upd s.gang c none, rung := upd s.rung c true } else none
  | .close j => if s.job j = .opened then some { s with job := upd s.job j .closed } else none
  | .ret j =>
    if s.job j = .closed ∧ (k.early = true ∨ ∀ c, c < k.nc → s.gang c ≠ some j) then some { s with job := upd s.job j .gone } else none
  | .lend c => if c < k.nc ∧ s.lent c = false then some { s with lent := upd s.lent c true } else none
  | .unlend c => if c < k.nc ∧ s.lent c = true then some { s with lent := upd s.lent c false, rung := upd s.rung c true } else none
  | .setLimit n =>
    if n ≤ k.nc then
      let s' := { s with limit := n }
      some (if k.quiet then s' else { s' with rung := ring s' (room k s') })
    else none

inductive Reach (k : Cfg) (n : Nat) : State → Prop
  | init : Reach k n (init n)
  | step {s s' a} : Reach k n s → step k s a = some s' → Reach k n s'

/-! ## 数える補題 -/
theorem cnt_split {p q : Nat → Bool} : ∀ (n : Nat), (∀ i, i < n → p i = true → q i = false) → cnt n p + cnt n q ≤ n := by
  intro n
  induction n with
  | zero => intro _; simp [cnt]
  | succ n ih =>
    intro h
    have := ih fun i hi => h i (by omega)
    have := h n (by omega)
    simp only [cnt]
    cases hp : p n <;> cases hq : q n <;> simp_all <;> omega

theorem cnt_mono {p q : Nat → Bool} : ∀ (n : Nat), (∀ i, i < n → p i = true → q i = true) → cnt n p ≤ cnt n q := by
  intro n
  induction n with
  | zero => intro _; simp [cnt]
  | succ n ih =>
    intro h
    have := ih fun i hi => h i (by omega)
    have := h n (by omega)
    simp only [cnt]
    cases hp : p n <;> cases hq : q n <;> simp_all <;> omega

/-- n 個起こすと、空いたまま眠っているのは多くて「空き - n」 -/
theorem ring_leaves (p : Nat → Bool) (m : Nat) : ∀ (n : Nat), cnt n (fun c => p c && !decide (cnt c p < m)) ≤ cnt n p - m := by
  intro n
  induction n with
  | zero => simp [cnt]
  | succ n ih =>
    by_cases hp : p n = true <;> by_cases h : cnt n p < m <;> simp [cnt, hp, h] <;> omega

/-! ## 証明 -/
structure Inv (k : Cfg) (s : State) : Prop where
  lim : s.limit ≤ k.nc
  live : ∀ c j, s.gang c = some j → c < k.nc ∧ (s.job j = .opened ∨ s.job j = .closed)
  known : ∀ j, s.job j ≠ .new → j < k.nj
  /-- 行列に仕事がある間、空いたまま眠っているコアは、上限で使えない数まで -/
  awake : ∀ j, s.job j = .opened → cnt k.nc (asleep s) + s.limit ≤ k.nc

theorem idle_used (k : Cfg) (ht : k.twice = false) (s : State) : cnt k.nc (idle s) + used k s ≤ k.nc := by
  simp only [used, ht]
  exact cnt_split k.nc fun i _ h => by simpa [idle] using h

theorem asleep_le (s : State) (n : Nat) : cnt n (asleep s) ≤ cnt n (idle s) :=
  cnt_mono n fun i _ h => by simp only [asleep, Bool.and_eq_true] at h; exact h.1

/-- 空きの数だけ起こせば、`awake` が成り立つ -/
theorem rung_awake {k : Cfg} (ht : k.twice = false) (s t : State) (hg : t.gang = s.gang) (hl : t.lent = s.lent) (hm : t.limit = s.limit)
    (hr : t.rung = ring s (room k s)) (h : s.limit ≤ k.nc) : cnt k.nc (asleep t) + t.limit ≤ k.nc := by
  have a := ring_leaves (idle s) (room k s) k.nc
  have b := idle_used k ht s
  have c : cnt k.nc (asleep t) ≤ cnt k.nc (fun c => idle s c && !decide (cnt c (idle s) < room k s)) := by
    refine cnt_mono _ fun i _ hi => ?_
    simp only [asleep, idle, busy, hg, hl, hr, ring] at hi ⊢
    revert hi; cases s.rung i <;> cases s.lent i <;> cases s.gang i <;> simp
  rw [hm]; unfold room at *; omega

theorem inv_step {k : Cfg} (ht : k.twice = false) (hq : k.quiet = false) (he : k.early = false) {s s' : State} {a : Action}
    (I : Inv k s) (h : step k s a = some s') : Inv k s' := by
  obtain ⟨lim, live, known, awake⟩ := I
  cases a with
  | submit j =>
    simp only [step] at h; split at h <;> cases h
    rename_i hj
    refine ⟨lim, fun c i hc => ?_, fun i hi => ?_, fun _ _ => rung_awake ht s _ rfl rfl rfl rfl lim⟩
    · have := live c i hc; simp only [upd]; grind
    · have := known i; simp only [upd] at hi; grind
  | look c j =>
    simp only [step] at h; split at h <;> cases h
    rename_i hc
    refine ⟨lim, fun d i hd => ?_, known, fun i hi => ?_⟩
    · have := live d i; simp only [upd] at hd; grind
    · refine Nat.le_trans (Nat.add_le_add_right (cnt_mono k.nc fun d _ hd => ?_) _) (awake i hi)
      simp only [asleep, idle, busy, upd] at hd ⊢; split at hd <;> simp_all
  | sleep c =>
    simp only [step] at h; split at h <;> cases h
    rename_i hc
    obtain ⟨_, _, hg, hw⟩ := hc
    refine ⟨lim, live, known, fun i hi => ?_⟩
    rcases hw with hw | hw | hw
    · refine Nat.le_trans (Nat.add_le_add_right (cnt_mono k.nc fun d _ hd => ?_) _) (awake i hi)
      simp only [asleep, idle, busy, upd] at hd ⊢; split at hd <;> simp_all
    · have a := asleep_le { s with rung := upd s.rung c false } k.nc
      have b := idle_used k ht s
      have : idle { s with rung := upd s.rung c false } = idle s := rfl
      rw [this] at a
      show _ + s.limit ≤ _
      unfold room at hw; omega
    · exact absurd hi (hw i (known i (by intro e; have hi : s.job i = .opened := hi; rw [e] at hi; cases hi)))
  | done c =>
    simp only [step] at h; split at h <;> cases h
    refine ⟨lim, fun d i hd => ?_, known, fun i hi => ?_⟩
    · have := live d i; simp only [upd] at hd; grind
    · refine Nat.le_trans (Nat.add_le_add_right (cnt_mono k.nc fun d _ hd => ?_) _) (awake i hi)
      simp only [asleep, idle, busy, upd] at hd ⊢; split at hd <;> simp_all
  | close j =>
    simp only [step] at h; split at h <;> cases h
    refine ⟨lim, fun c i hc => ?_, fun i hi => known i (by simp only [upd] at hi; grind), fun i hi => awake i ?_⟩
    · have := live c i hc; simp only [upd]; grind
    · simp only [upd] at hi; grind
  | ret j =>
    simp only [step] at h; split at h <;> cases h
    rename_i hj
    refine ⟨lim, fun c i hc => ?_, fun i hi => known i (by simp only [upd] at hi; grind), fun i hi => awake i ?_⟩
    · have a := live c i hc
      have b : s.gang c ≠ some j := by have := hj.2; simp only [he, Bool.false_eq_true, false_or] at this; exact this c a.1
      simp only [upd]; grind
    · simp only [upd] at hi; grind
  | lend c =>
    simp only [step] at h; split at h <;> cases h
    refine ⟨lim, live, known, fun i hi => ?_⟩
    refine Nat.le_trans (Nat.add_le_add_right (cnt_mono k.nc fun d _ hd => ?_) _) (awake i hi)
    simp only [asleep, idle, busy, upd] at hd ⊢; split at hd <;> simp_all
  | unlend c =>
    simp only [step] at h; split at h <;> cases h
    refine ⟨lim, live, known, fun i hi => ?_⟩
    refine Nat.le_trans (Nat.add_le_add_right (cnt_mono k.nc fun d _ hd => ?_) _) (awake i hi)
    simp only [asleep, idle, busy, upd] at hd ⊢; split at hd <;> simp_all
  | setLimit n =>
    simp only [step, hq] at h; split at h <;> cases h
    rename_i hn
    exact ⟨hn, live, known, fun _ _ => rung_awake ht { s with limit := n } _ rfl rfl rfl rfl hn⟩

theorem reach_inv {k : Cfg} (ht : k.twice = false) (hq : k.quiet = false) (he : k.early = false) {n : Nat} (hn : n ≤ k.nc)
    {s : State} (r : Reach k n s) : Inv k s := by
  induction r with
  | init => exact ⟨hn, fun c j h => by simp [init] at h, fun j h => by simp [init] at h, fun j h => by simp [init] at h⟩
  | step _ h ih => exact inv_step ht hq he ih h

/-- J1. コアが加わっている仕事の記憶は、まだある -/
theorem job_alive {k : Cfg} (ht : k.twice = false) (hq : k.quiet = false) (he : k.early = false) {n : Nat} (hn : n ≤ k.nc)
    {s : State} (r : Reach k n s) {c j : Nat} (h : s.gang c = some j) : s.job j ≠ .gone := by
  rcases ((reach_inv ht hq he hn r).live c j h).2 with e | e <;> simp [e]

/-- J2. 行列に仕事があり、これから行列を見るコアがもうないなら、使ってよいコアはすべて使われている -/
theorem all_used {k : Cfg} (ht : k.twice = false) (hq : k.quiet = false) (he : k.early = false) {n : Nat} (hn : n ≤ k.nc)
    {s : State} (r : Reach k n s) {j : Nat} (h : s.job j = .opened) (hr : ∀ c, c < k.nc → busy s c = false → s.rung c = false) :
    s.limit ≤ used k s := by
  have a := (reach_inv ht hq he hn r).awake j h
  have b : cnt k.nc (asleep s) + used k s ≥ k.nc := by
    simp only [used, ht]
    have : ∀ n, n ≤ k.nc → n ≤ cnt n (asleep s) + cnt n (busy s) := by
      intro n
      induction n with
      | zero => intro _; omega
      | succ n ih =>
        intro hn
        have := ih (by omega)
        have := hr n (by omega)
        simp only [cnt]
        cases hb : busy s n <;> simp_all [asleep, idle] <;> omega
    exact this k.nc (Nat.le_refl _)
  omega

/-- J3. 仕事に加わるコアが、上限を超えさせることはない -/
theorem within_limit {k : Cfg} {s s' : State} {c j : Nat} (h : step k s (.look c j) = some s') : used k s < s.limit := by
  simp only [step] at h; split at h
  · rename_i hc; have := hc.2.2.2.1; unfold room at this; omega
  · cases h

/-! ## まずい設計 -/
def go (k : Cfg) (s : State) : List Action → Option State
  | [] => some s
  | a :: as => (step k s a).bind fun s => go k s as
def lost (k : Cfg) (s : Option State) (j : Nat) : Bool := match s with
  | some s => decide (s.job j = .opened) && (List.range k.nc).all (fun c => busy s c || !s.rung c) && decide (cnt k.nc (busy s) < s.limit)
  | none => false

/-- 1. 貸し出し先が決まったが、まだ項目を計算しているコアを 2 つと数える: コア 1 が、使えるのに眠る -/
theorem bad_twice : lost { nc := 2, nj := 1, twice := true }
    (go { nc := 2, nj := 1, twice := true } (init 2) [.submit 0, .look 0 0, .lend 0, .sleep 1, .done 0, .sleep 0]) 0 = true := by decide
/-- 2. 上限を上げても起こさない -/
theorem bad_quiet : lost { nc := 2, nj := 1, quiet := true }
    (go { nc := 2, nj := 1, quiet := true } (init 0) [.submit 0, .setLimit 2]) 0 = true := by decide
/-- 3. 加わったコアを待たずに戻る: なくなった記憶を使うコアがいる -/
theorem bad_early : (match go { nc := 2, nj := 1, early := true } (init 2) [.submit 0, .look 0 0, .close 0, .ret 0] with
    | some s => s.gang 0 == some 0 && decide (s.job 0 = .gone) | none => false) = true := by decide
/-- 正しい設計で 2 コアが働くこと -/
theorem good_run : (match go { nc := 2, nj := 1 } (init 2) [.submit 0, .look 0 0, .look 1 0, .done 0, .done 1, .close 0, .ret 0] with
    | some s => decide (s.job 0 = .gone) | none => false) = true := by decide

end Jobs
#print axioms Jobs.job_alive
#print axioms Jobs.all_used
#print axioms Jobs.within_limit
