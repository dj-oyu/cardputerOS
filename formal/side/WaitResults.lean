import Wait
/-! # 待ち行列と締め切り: 証明 (モデルは `Wait`) -/
namespace Wait
open Groups (cnt upd cnt_one cnt_congr cnt_lt cnt_pos)

/-- 仕事 u が自分の組の枠の内で待つとき、締め切りか、枠が空いた時刻の遅い方 -/
def since (k : Cfg) (s : State) (u : Nat) : Nat := max (s.due u) (s.opened (k.g u))

structure Inv (k : Cfg) (s : State) : Prop where
  occ : ∀ c t, s.core c = some t → c < k.nc ∧ t < k.nt ∧ s.st t = .running
  uniq : ∀ c d t, s.core c = some t → s.core d = some t → c = d
  quota : ∀ g, used k s g ≤ k.quota g
  lim : s.limit ≤ k.nc
  waits : ∀ t, s.st t = .waiting → (k.kind t).opp = false
  stamp : ∀ c t, s.core c = some t → s.stamp c ≤ s.now
  fresh : ∀ c t, s.core c = some t → (k.kind t).opp = true → ∀ u, u < k.nt → s.st u = .waiting → hasRoom k s u →
    s.stamp c ≤ since k s u
  slow : ∀ c t, s.core c = some t → (k.kind t).opp = true → s.now ≤ s.stamp c + k.bound t

/-- 始められる仕事が待っていない -/
def Tight (k : Cfg) (s : State) : Prop := ∀ t, t < k.nt → ready k s t = false

theorem lim_le {k : Cfg} {s : State} (h : s.limit ≤ k.nc) (t : Nat) : lim k s t ≤ k.nc := by unfold lim; split <;> omega
theorem lim_ge {k : Cfg} {s : State} (h : s.limit ≤ k.nc) (t : Nat) : s.limit ≤ lim k s t := by unfold lim; split <;> omega
theorem ready_iff {k : Cfg} {s : State} {t : Nat} : ready k s t = true ↔ s.st t = .waiting ∧ fits k s t := by simp [ready]

theorem put_inv {k : Cfg} {s : State} {c t : Nat} (I : Inv k s) (hc : c < k.nc) (h0 : s.core c = none) (ht : t < k.nt)
    (hr : s.st t ≠ .running) (hq : hasRoom k s t)
    (ho : (k.kind t).opp = true → ∀ u, u < k.nt → s.st u = .waiting → ¬ hasRoom k s u) : Inv k (put s c t) := by
  have room : ∀ u, hasRoom k (put s c t) u → hasRoom k s u := by
    intro u h; unfold hasRoom at *; rw [used_put k hc h0] at h; omega
  obtain ⟨occ, uniq, quota, lim, waits, stamp, fresh, slow⟩ := I
  constructor
  case quota =>
    intro g; rw [used_put k hc h0]; have := quota g; unfold hasRoom at hq
    split
    · rename_i e; subst e; omega
    · omega
  case lim => exact lim
  case fresh =>
    intro d v h hv u hu hw hh
    have b := room u hh
    simp only [put, upd, since] at *; grind
  all_goals simp only [put, upd]; grind

theorem next_ready {k : Cfg} {s : State} {t : Nat} (h : next k s = some t) : t < k.nt ∧ s.st t = .waiting ∧ fits k s t := by
  have := best_some h
  exact ⟨this.1, ready_iff.1 this.2.1⟩

theorem fill_inv {k : Cfg} : ∀ (n : Nat) {s : State}, Inv k s → Inv k (fill k n s) := by
  intro n
  induction n with
  | zero => intro s I; exact I
  | succ n ih =>
    intro s I
    simp only [fill]
    split
    · rename_i t c h1 h2
      have a := next_ready h1; have b := top_some h2
      refine ih (put_inv I b.1 b.2 a.1 (by rw [a.2.1]; simp) a.2.2.1 ?_)
      intro h; rw [I.waits t a.2.1] at h; cases h
    · exact I

theorem full_tight {k : Cfg} {s : State} (hl : s.limit ≤ k.nc) (h : k.nc ≤ busy k s) : Tight k s := by
  intro t _
  cases e : ready k s t with
  | false => rfl
  | true => have := (ready_iff.1 e).2.2; have := lim_le hl t; omega

/-- 1 回のロックの間に、渡せる仕事はすべて渡し終わる (1 コアが空いて 2 つ始められることもある) -/
theorem fill_tight {k : Cfg} : ∀ (n : Nat) {s : State}, s.limit ≤ k.nc → k.nc ≤ busy k s + n → Tight k (fill k n s) := by
  intro n
  induction n with
  | zero => intro s hl h; exact full_tight (s := s) hl (by omega)
  | succ n ih =>
    intro s hl h
    simp only [fill]
    split
    · rename_i t c h1 h2
      have b := top_some h2
      exact ih hl (by rw [busy_put k b.1 b.2]; omega)
    · rename_i hn
      cases h1 : next k s with
      | none => exact best_none h1
      | some t =>
        cases h2 : top s k.nc with
        | some c => exact absurd h2 (hn t c h1)
        | none => exact full_tight hl (by have := cnt_full (top_none h2); unfold busy; omega)

theorem leave_inv {k : Cfg} {s : State} {c t : Nat} {v : TS} (I : Inv k s) (h : s.core c = some t)
    (hv : v ≠ .waiting) : Inv k (leave k s c t v) := by
  have l := fun g => used_leave k (v := v) (I.occ c t h).1 h g
  obtain ⟨occ, uniq, quota, lim, waits, stamp, fresh, slow⟩ := I
  constructor
  case quota => intro g; have := l g; have := quota g; omega
  case lim => exact lim
  case fresh =>
    intro d w h' hw u hu hwt hh
    have hl := l (k.g u)
    have ⟨hd, hw'⟩ : s.core d = some w ∧ s.st u = .waiting := by simp only [leave, upd] at h' hwt; grind
    have hs := stamp d w hd
    have f := fresh d w hd hw u hu hw'
    -- 自分の組の枠が空いたのが今なら opened = now、そうでなければ前から枠はあった
    show s.stamp d ≤ max (s.due u) ((if hasRoom k s t then s.opened else upd s.opened (k.g t) s.now) (k.g u))
    simp only [since] at f
    by_cases r : hasRoom k s t <;> simp only [r, ite_true, ite_false, upd] <;> unfold hasRoom at * <;> grind
  all_goals simp only [leave, upd]; grind

/-- 仕事 t が、動いてもおらず待ってもいない状態 v になるだけなら、何も壊れない -/
theorem aside {k : Cfg} {s : State} {t : Nat} {v : TS} (I : Inv k s) (T : Tight k s) (ht : s.st t ≠ .running)
    (hv : v ≠ .waiting) : Inv k { s with st := upd s.st t v } ∧ Tight k { s with st := upd s.st t v } := by
  have wait : ∀ u, upd s.st t v u = .waiting → s.st u = .waiting := by intro u h; simp only [upd] at h; grind
  refine ⟨{ I with occ := fun c u h => ?_, waits := fun u h => I.waits u (wait u h),
                   fresh := fun c w h1 h2 u hu hw hr => I.fresh c w h1 h2 u hu (wait u hw) hr }, fun u hu => ?_⟩
  · have := I.occ c u h; simp only [upd]; grind
  · have := T u hu
    simp only [ready, decide_eq_false_iff_not] at *
    exact fun e => this ⟨wait u e.1, e.2⟩

theorem inv_init (k : Cfg) {n : Nat} (h : n ≤ k.nc) : Inv k (init n) := by
  constructor <;> try (intros; simp_all [init])
  rename_i g
  have : used k (init n) g = 0 := by
    cases e : used k (init n) g with
    | zero => rfl
    | succ m => obtain ⟨i, _, hp⟩ := cnt_pos (n := k.nc) (p := inGrp k (init n) g) (by unfold used at e; omega); simp [inGrp, init] at hp
  simp only [init] at this; omega

theorem inv_step {k : Cfg} (G : Good k) {s s' : State} {a : Action} (I : Inv k s) (T : Tight k s) (h : step k s a = some s') :
    Inv k s' ∧ Tight k s' := by
  have both : ∀ {s}, Inv k s → Inv k (fill k k.nc s) ∧ Tight k (fill k k.nc s) :=
    fun J => ⟨fill_inv _ J, fill_tight _ J.lim (by omega)⟩
  have rel : ∀ s, released k s = fill k k.nc s := by intro s; simp [released, G.c]
  cases a with
  | submit t =>
    simp only [step] at h; split at h <;> try simp at h
    rename_i ht
    split at h <;> cases h
    · exact aside I T (by simp [ht.2]) (by simp)
    · rename_i ho
      refine both { I with occ := fun c u h' => ?_, waits := fun u hu => ?_, fresh := fun c v h1 h2 u hu hw hr => ?_ }
      · have := I.occ c u h'; simp only [upd]; grind
      · have := I.waits u; simp only [upd] at hu; grind
      · have hs := I.stamp c v h1
        have := I.fresh c v h1 h2 u hu
        simp only [since, upd] at *
        have hr : hasRoom k s u := hr
        grind
  | offer t =>
    simp only [step] at h; split at h <;> try simp at h
    rename_i ht; obtain ⟨h1, h2, h3, h4⟩ := ht
    obtain ⟨c, e, rfl⟩ := h
    have b := top_some e
    -- 締め切り順に待つ仕事を追い越していない
    have nobody : ∀ u, u < k.nt → s.st u = .waiting → ¬ hasRoom k s u := by
      intro u hu hw hr
      have l : lim k s t = s.limit := by
        have : k.kind t ≠ .compile := by intro x; simp [x, Kind.opp] at h2
        simp [lim, this]
      have := lim_ge I.lim u; have := h4.2
      simpa [T u hu] using ready_iff.2 ⟨hw, hr, by omega⟩
    refine ⟨put_inv I b.1 b.2 h1 (by simp [h3]) h4.1 (fun _ => nobody), fun u hu => ?_⟩
    have := nobody u hu
    simp only [ready, fits, hasRoom, used_put k b.1 b.2, decide_eq_false_iff_not] at *
    simp only [put, upd]; grind
  | check c =>
    simp only [step] at h; split at h <;> try simp at h
    rename_i t ht
    obtain ⟨hp, h⟩ := h; split at h <;> cases h
    · rw [rel]; exact both (leave_inv I ht (by simp))
    · rename_i ha
      refine ⟨{ I with stamp := fun d u h' => ?_, fresh := fun d v h1 h2 u hu hw hr => ?_, slow := fun d v h1 h2 => ?_ }, T⟩ <;>
        simp only [upd] <;> split
      · exact Nat.le_refl _
      · exact I.stamp d u h'
      · have : ¬ s.due u ≤ s.now := fun x => ha ⟨G.b, .inr ⟨u, hu, hw, .inr hr, x⟩⟩
        simp only [since]; omega
      · exact I.fresh d v h1 h2 u hu hw hr
      · exact Nat.le_add_right _ _
      · exact I.slow d v h1 h2
  | away c =>
    simp only [step] at h; split at h <;> try simp at h
    rename_i t ht
    rw [← h.2, rel]; exact both (leave_inv I ht (by simp))
  | finish c =>
    simp only [step] at h; split at h <;> cases h
    rename_i t ht
    rw [rel]; exact both (leave_inv I ht (by simp))
  | cancel t =>
    simp only [step] at h; split at h <;> cases h
    rename_i ht; exact aside I T (by rcases ht with h | h <;> simp [h]) (by simp)
  | setLimit n =>
    simp only [step] at h; split at h <;> cases h
    rename_i hn; exact both { I with lim := hn }
  | tick =>
    simp only [step] at h; split at h <;> cases h
    rename_i hn
    refine both { I with stamp := fun c t h => Nat.le_succ_of_le (I.stamp c t h), slow := fun c t h ho => ?_ }
    have h : s.core c = some t := h
    have := List.all_eq_true.1 hn c (List.mem_range.2 (I.occ c t h).1)
    simp [onTime, h, ho] at this
    show s.now + 1 ≤ s.stamp c + k.bound t; omega

theorem reach_inv {k : Cfg} (G : Good k) {n : Nat} (hn : n ≤ k.nc) {s : State} (r : Reach k n s) : Inv k s ∧ Tight k s := by
  induction r with
  | init =>
    refine ⟨inv_init k hn, fun t _ => ?_⟩
    simp [ready, init]
  | step _ h ih => exact inv_step G ih.1 ih.2 h

/-! ## 性質 -/

/-- D1. 1 つの仕事は 1 つのコアだけで動き、組の上限を超えない -/
theorem one_core {k : Cfg} (G : Good k) {n : Nat} (hn : n ≤ k.nc) {s : State} (r : Reach k n s) :
    (∀ c d t, s.core c = some t → s.core d = some t → c = d) ∧ ∀ g, used k s g ≤ k.quota g :=
  ⟨(reach_inv G hn r).1.uniq, (reach_inv G hn r).1.quota⟩

/-- D2. 組の枠がある仕事が待っているのは、その仕事が使えるコアがすべて埋まっているときだけ (空いたコアの見落としがない) -/
theorem no_lost_core {k : Cfg} (G : Good k) {n : Nat} (hn : n ≤ k.nc) {s : State} (r : Reach k n s) {u : Nat}
    (hu : u < k.nt) (hw : s.st u = .waiting) (hr : hasRoom k s u) : lim k s u ≤ busy k s := by
  have T := (reach_inv G hn r).2 u hu
  apply Nat.le_of_not_lt; intro h
  have : ready k s u = true := ready_iff.2 ⟨hw, hr, h⟩
  rw [T] at this; cases this

/-- D3. コアを渡す相手は、始められる仕事のうち締め切りが一番早い -/
theorem earliest_first {k : Cfg} (G : Good k) {s : State} {t : Nat} (h : next k s = some t) :
    ∀ u, u < k.nt → s.st u = .waiting → fits k s u → s.due t ≤ s.due u := by
  intro u hu hw hf
  have := (best_some h).2.2 u hu (ready_iff.2 ⟨hw, hf⟩)
  simpa [G.a] using this

/-- D3'. 締め切りを過ぎた仕事 u より後に頼まれた仕事は、u より早い締め切りを持てない: 追い越せるのは先に頼まれたものだけ -/
theorem no_overtaking {k : Cfg} {s : State} {u : Nat} (h : s.due u ≤ s.now) (t : Nat) : s.due u ≤ s.now + k.grace t := by omega

/-- D4. 始められる仕事が待っている間、「あれば使う」仕事は空きコアを取れない -/
theorem no_cutting_in {k : Cfg} (G : Good k) {n : Nat} (hn : n ≤ k.nc) {s s' : State} {t : Nat} (r : Reach k n s)
    (h : step k s (.offer t) = some s') : ∀ u, u < k.nt → s.st u = .waiting → ¬ hasRoom k s u := by
  intro u hu hw hr
  have I := (reach_inv G hn r).1
  have l := no_lost_core G hn r hu hw hr
  simp only [step] at h
  split at h
  · rename_i ht
    have := ht.2.2.2.2
    have q : k.kind t ≠ .compile := by intro x; have := ht.2.1; rw [x] at this; cases this
    have := lim_ge I.lim u
    simp only [lim, q, false_and, ite_false] at *; omega
  · cases h

/-- D5. 「あれば使う」仕事が、行列で止まることはない (コアがなければ `home`、つまりコア 0 で進む) -/
theorem opp_never_waits {k : Cfg} (G : Good k) {n : Nat} (hn : n ≤ k.nc) {s : State} (r : Reach k n s) {t : Nat}
    (h : (k.kind t).opp = true) : s.st t ≠ .waiting := by
  intro w; rw [(reach_inv G hn r).1.waits t w] at h; cases h

theorem cnt_three {p a b c : Nat → Bool} : ∀ (n : Nat), (∀ i, i < n → p i = true → a i = true ∨ b i = true ∨ c i = true) →
    cnt n p ≤ cnt n a + cnt n b + cnt n c := by
  intro n
  induction n with
  | zero => intro _; simp [cnt]
  | succ n ih =>
    intro h
    have := ih fun i hi => h i (by omega)
    have := h n (by omega)
    simp only [cnt]
    cases hp : p n <;> cases ha : a n <;> cases hb : b n <;> cases hc : c n <;> simp_all <;> omega

theorem grp_cases (x : Kind) : x.grp = 0 ∨ x.grp = 1 ∨ x.grp = 2 := by cases x <;> simp [Kind.grp]
theorem opp_of_grp {x : Kind} (h : x.grp = 0) : x.opp = true := by cases x <;> simp_all [Kind.grp, Kind.opp]

theorem inGrp_iff {k : Cfg} {s : State} {c t : Nat} (g : Nat) (h : s.core c = some t) : inGrp k s g c = true ↔ k.g t = g := by
  simp [inGrp, h]

/-- D6. 使えるコアの数がワーカーの数まであるとき、枠があるのに待っている仕事があれば、
    どこかのコアに「あれば使う」仕事がいて、それは約束の時間内に離れる -/
theorem held_by_opp {k : Cfg} (G : Good k) {n : Nat} (hn : n ≤ k.nc) (hq : k.quota 1 + k.quota 2 ≤ k.nc) {s : State}
    (r : Reach k n s) {u : Nat} (hu : u < k.nt) (hw : s.st u = .waiting) (hr : hasRoom k s u) (hl : lim k s u = k.nc) :
    ∃ c t, s.core c = some t ∧ (k.kind t).opp = true ∧ s.now ≤ since k s u + k.bound t := by
  have I := (reach_inv G hn r).1
  have hb := no_lost_core G hn r hu hw hr
  have h3 : busy k s ≤ used k s 0 + used k s 1 + used k s 2 := by
    refine cnt_three k.nc fun c _ h => ?_
    cases e : s.core c with
    | none => simp [e] at h
    | some t => simp only [inGrp_iff _ e]; exact grp_cases (k.kind t)
  have hg : k.g u = 1 ∨ k.g u = 2 := by
    have := I.waits u hw
    simp only [Cfg.g]; revert this; cases k.kind u <;> simp [Kind.grp, Kind.opp]
  have h0 : 0 < used k s 0 := by
    have q1 := I.quota 1; have q2 := I.quota 2
    unfold hasRoom at hr
    rcases hg with e | e <;> rw [e] at hr <;> omega
  obtain ⟨c, _, hp⟩ := cnt_pos h0
  cases e : s.core c with
  | none => simp [inGrp, e] at hp
  | some t =>
    have ho : (k.kind t).opp = true := by
      exact opp_of_grp ((inGrp_iff 0 e).1 hp)
    have a := I.fresh c t e ho u hu hw hr
    have b := I.slow c t e ho
    exact ⟨c, t, e, ho, by omega⟩

/-- D7. 前のコンパイルが終わっていれば、コンパイルは「締め切り (か、前のものが終わった時刻) + max P L」までに始まる。
    電源管理がワーカーを 0 個にしていても成り立つ -/
theorem compile_bound {k : Cfg} (G : Good k) {n : Nat} (hn : n ≤ k.nc) (hq : k.quota 1 + k.quota 2 ≤ k.nc) {s : State}
    (r : Reach k n s) {u : Nat} (hu : u < k.nt) (hk : k.kind u = .compile) (hw : s.st u = .waiting) (hr : hasRoom k s u) :
    s.now ≤ since k s u + max k.P k.L := by
  by_cases h : s.due u ≤ s.now
  · obtain ⟨c, t, _, ho, hb⟩ := held_by_opp G hn hq r hu hw hr (by simp [lim, hk, h, G.e])
    have : k.bound t ≤ max k.P k.L := by unfold Cfg.bound; split <;> omega
    omega
  · have : s.due u ≤ since k s u := by unfold since; omega
    omega

/-- D8. `Worker` も、組の枠があり、電源管理が絞っていなければ同じ -/
theorem worker_bound {k : Cfg} (G : Good k) {n : Nat} (hn : n ≤ k.nc) (hq : k.quota 1 + k.quota 2 ≤ k.nc) {s : State}
    (r : Reach k n s) {u : Nat} (hu : u < k.nt) (hw : s.st u = .waiting) (hr : hasRoom k s u) (hl : s.limit = k.nc) :
    s.now ≤ since k s u + max k.P k.L := by
  have I := (reach_inv G hn r).1
  obtain ⟨c, t, _, ho, hb⟩ := held_by_opp G hn hq r hu hw hr
    (by have := lim_ge I.lim u; have := lim_le I.lim u; omega)
  have : k.bound t ≤ max k.P k.L := by unfold Cfg.bound; split <;> omega
  omega

/-- D9. 上の 2 つは「時刻が止まるから」成り立つのではない: 時刻が進めないなら、終わるか確認点に来るべき仕事がある -/
theorem not_stuck {k : Cfg} {s : State} (h : step k s .tick = none) :
    ∃ c t, s.core c = some t ∧ (k.kind t).opp = true ∧ (step k s (.finish c)).isSome = true ∧
      (k.kind t = .page → (step k s (.check c)).isSome = true) := by
  simp only [step] at h
  split at h
  · cases h
  · rename_i hn
    have : ∃ c, c ∈ List.range k.nc ∧ onTime k s c = false := by simpa using hn
    obtain ⟨c, _, hc⟩ := this
    cases e : s.core c with
    | none => simp [onTime, e] at hc
    | some t =>
      refine ⟨c, t, e, ?_, by simp [step, e], fun hp => ?_⟩
      · cases ho : (k.kind t).opp <;> simp_all [onTime]
      · simp only [step, e, hp, ite_true]; split <;> rfl

theorem fill_keeps {k : Cfg} {t : Nat} {v : TS} (hv : v ≠ .waiting) : ∀ (n : Nat) {s : State}, s.st t = v → (fill k n s).st t = v := by
  intro n
  induction n with
  | zero => intro s h; exact h
  | succ n ih =>
    intro s h
    simp only [fill]
    split
    · rename_i u c h1 _
      have := (next_ready h1).2.1
      refine ih ?_
      simp only [put, upd]
      split
      · rename_i e; subst e; rw [h] at this; exact absurd this hv
      · exact h
    · exact h

/-- D10. 追い出しは無駄にならない: ページの JS がコアを返すと、待っていた仕事が必ず 1 つ始まる。
    例外は、電源管理の上限を超えて使っていたときだけ (そのときは上限へ近づく) -/
theorem evict_useful {k : Cfg} (G : Good k) {n : Nat} (hn : n ≤ k.nc) {s s' : State} (r : Reach k n s) {c p : Nat}
    (hc : s.core c = some p) (ha : asked k s) (h : step k s (.check c) = some s') :
    (∃ u, s.st u = .waiting ∧ s'.st u = .running) ∨ s.limit < busy k s := by
  have I := (reach_inv G hn r).1
  simp only [step, hc] at h
  split at h
  · rename_i hp
    cases h
    by_cases hb : s.limit < busy k s
    · exact Or.inr hb
    · refine Or.inl ?_
      obtain ⟨_, ⟨_, x⟩ | ⟨u, hu, hw, hr, hd⟩⟩ := ha
      · exact absurd x hb
      have hr : hasRoom k s u := by simpa [G.d] using hr
      have cn := (I.occ c p hc).1
      have b1 := busy_leave k (v := .home) cn hc
      have u1 := used_leave k (v := .home) cn hc (k.g u)
      have ne : u ≠ p := by intro e; subst e; rw [(I.occ c u hc).2.2] at hw; cases hw
      have rdy : ready k (leave k s c p .home) u = true := by
        refine ready_iff.2 ⟨by simp [leave, upd, ne, hw], ?_, ?_⟩
        · unfold hasRoom at *; omega
        · have := lim_ge (k := k) (s := leave k s c p .home) I.lim u
          have : (leave k s c p .home).limit = s.limit := rfl
          omega
      have free : (leave k s c p .home).core c = none := by simp [leave, upd]
      simp only [released, G.c]
      obtain ⟨m, hm⟩ : ∃ m, k.nc = m + 1 := ⟨k.nc - 1, by omega⟩
      cases h1 : next k (leave k s c p .home) with
      | none => have := best_none h1 u hu; rw [rdy] at this; cases this
      | some t =>
        cases h2 : top (leave k s c p .home) k.nc with
        | none => have := top_none h2 c cn; rw [free] at this; cases this
        | some d =>
          refine ⟨t, ?_, ?_⟩
          · have := (next_ready h1).2.1
            simp only [leave, upd] at this; split at this
            · cases this
            · exact this
          · have e : fill k k.nc (leave k s c p .home) = fill k m (put (leave k s c p .home) d t) := by
              conv => lhs; arg 2; rw [hm]
              simp only [fill, h1, h2]
            simp only [Bool.false_eq_true, ite_false, e]
            exact fill_keeps (by simp) m (by simp [put, upd])
  · cases h

/-- D11. 待っている仕事はいつでもやめられる -/
theorem can_cancel {k : Cfg} {s : State} {t : Nat} (h : s.st t = .waiting) :
    ∃ s', step k s (.cancel t) = some s' ∧ s'.st t = .done := ⟨_, by simp only [step, h]; rfl, by simp [upd]⟩

/-- D12. やめた仕事、終わった仕事が、後から動き出すことはない -/
theorem done_stays {k : Cfg} (G : Good k) {n : Nat} (hn : n ≤ k.nc) {s s' : State} {a : Action} (r : Reach k n s) {t : Nat}
    (ht : s.st t = .done) (h : step k s a = some s') : s'.st t = .done := by
  have I := (reach_inv G hn r).1
  have keep : ∀ {s : State}, s.st t = .done → (fill k k.nc s).st t = .done := fun h => fill_keeps (by simp) _ h
  have off : ∀ c u v, s.core c = some u → (released k (leave k s c u v)).st t = .done := by
    intro c u v hc
    have : t ≠ u := by intro e; subst e; rw [(I.occ c t hc).2.2] at ht; cases ht
    simp only [released, G.c]
    exact keep (by simp [leave, upd, this, ht])
  have aside : ∀ u v, s.st u ≠ .done → upd s.st u v t = .done := by
    intro u v hu; have : t ≠ u := fun e => hu (e ▸ ht); simp [upd, this, ht]
  cases a <;> simp only [step] at h <;> (repeat' split at h) <;> simp at h
  case cancel.isTrue => subst h; simp only [upd]; split <;> trivial
  case offer.isTrue hu => obtain ⟨c, _, rfl⟩ := h; exact aside _ _ (by simp [hu.2.2.1])
  all_goals first
    | (subst h; exact ht)
    | (subst h; exact keep ht)
    | (subst h; exact off _ _ _ (by assumption))
    | (obtain ⟨_, h⟩ := h; subst h; exact off _ _ _ (by assumption))
    | (obtain ⟨_, h⟩ := h; split at h <;> cases h <;> first | exact ht | exact off _ _ _ (by assumption))
    | (rename_i hu _; subst h; first | exact aside _ _ (by simp [hu.2]) | exact keep (aside _ _ (by simp [hu.2])))

/-! ### 電源管理が上限を下げたとき -/

/-- 上限を超えていなかった最後の時刻 `cut` を添えて動かす -/
inductive Timed (k : Cfg) (n : Nat) : State → Nat → Prop
  | init : Timed k n (init n) 0
  | step {s s' a cut} : Timed k n s cut → step k s a = some s' →
      Timed k n s' (if busy k s ≤ s.limit then s'.now else cut)

theorem Timed.reach {k : Cfg} {n cut : Nat} {s : State} (h : Timed k n s cut) : Reach k n s := by
  induction h with
  | init => exact .init
  | step _ h ih => exact .step ih h

/-- 仕事を渡しても、「あれば使う」仕事のいるコアとその時刻は変わらず、時刻も上限も変わらない -/
theorem fill_opp {k : Cfg} : ∀ (n : Nat) {s : State}, (∀ t, s.st t = .waiting → (k.kind t).opp = false) →
    (fill k n s).now = s.now ∧ ∀ c t, (fill k n s).core c = some t → (k.kind t).opp = true →
      s.core c = some t ∧ (fill k n s).stamp c = s.stamp c := by
  intro n
  induction n with
  | zero => intro s _; exact ⟨rfl, fun c t h _ => ⟨h, rfl⟩⟩
  | succ n ih =>
    intro s w
    simp only [fill]
    split
    · rename_i t d h1 _
      have ht := w t (next_ready h1).2.1
      have := ih (s := put s d t) (fun u hu => w u (by simp only [put, upd] at hu; split at hu <;> simp_all))
      refine ⟨this.1, fun c u h ho => ?_⟩
      have := this.2 c u h ho
      simp only [put, upd] at this ⊢
      by_cases e : c = d
      · subst e; simp at this; rw [← this.1] at ho; simp [ht] at ho
      · simpa [e] using this
    · exact ⟨rfl, fun c t h _ => ⟨h, rfl⟩⟩

theorem over_stamp {k : Cfg} (G : Good k) {n : Nat} (hn : n ≤ k.nc) {s : State} {cut : Nat} (r : Timed k n s cut) :
    ∀ c t, s.core c = some t → k.kind t = .page → s.limit < busy k s → s.stamp c ≤ cut := by
  induction r with
  | init => intro c t h; simp [init] at h
  | @step s s' a cut r h ih =>
    intro c t hc hp hb
    have I := (reach_inv G hn r.reach).1
    have I' := (reach_inv G hn (.step r.reach h)).1
    split
    · exact I'.stamp c t hc
    · rename_i over
      have over : s.limit < busy k s := by omega
      have ih := fun h => ih c t h hp over
      have ho : (k.kind t).opp = true := by rw [hp]; rfl
      -- 渡した後の状態から、渡す前へ
      have back : ∀ {q : State}, (∀ u, q.st u = .waiting → (k.kind u).opp = false) → s' = fill k k.nc q →
          (q.core c = some t → q.stamp c ≤ cut) → s'.stamp c ≤ cut := by
        intro q w e f
        subst e
        have := (fill_opp k.nc w).2 c t hc ho
        rw [this.2]; exact f this.1
      have rel : ∀ q, released k q = fill k k.nc q := by intro q; simp [released, G.c]
      have off : ∀ d u v, s.core d = some u → v ≠ .waiting → s' = released k (leave k s d u v) → s'.stamp c ≤ cut := by
        intro d u v hd hv e
        rw [rel] at e
        refine back (leave_inv I hd hv).waits e fun h => ?_
        simp only [leave, upd] at h ⊢; split at h
        · cases h
        · exact ih h
      cases a with
      | submit u =>
        simp only [step] at h; split at h <;> try simp at h
        split at h <;> cases h
        · exact ih hc
        · rename_i hq
          refine back (fun v hv => ?_) rfl ih
          simp only [upd] at hv; split at hv
          · rename_i e; subst e; simpa using hq
          · exact I.waits v hv
      | offer u =>
        simp only [step] at h; split at h <;> try simp at h
        rename_i hu
        have : k.kind u ≠ .compile := by intro x; have := hu.2.1; rw [x] at this; cases this
        have := hu.2.2.2.2
        simp only [lim, *, false_and, ite_false] at this; omega
      | check d =>
        simp only [step] at h; split at h <;> try simp at h
        rename_i u hd
        obtain ⟨_, h⟩ := h; split at h <;> cases h
        · exact off d u _ hd (by simp) rfl
        · rename_i na; exact absurd ⟨G.b, .inl ⟨G.f, over⟩⟩ na
      | away d =>
        simp only [step] at h; split at h <;> try simp at h
        rename_i u hd; exact off d u _ hd (by simp) h.2.symm
      | finish d =>
        simp only [step] at h; split at h <;> cases h
        rename_i u hd; exact off d u _ hd (by simp) rfl
      | cancel u => simp only [step] at h; split at h <;> cases h; exact ih hc
      | setLimit m =>
        simp only [step] at h; split at h <;> cases h
        exact back (q := { s with limit := m }) I.waits rfl ih
      | tick =>
        simp only [step] at h; split at h <;> cases h
        exact back (q := { s with now := s.now + 1 }) I.waits rfl ih

/-- D13. 上限より多くのコアが使われている間、途中で返せる仕事は長くは残らない: 上限を超えてから P 以内に離れる -/
theorem limit_bound {k : Cfg} (G : Good k) {n : Nat} (hn : n ≤ k.nc) {s : State} {cut : Nat} (r : Timed k n s cut)
    (hb : s.limit < busy k s) {c t : Nat} (hc : s.core c = some t) (hp : k.kind t = .page) : s.now ≤ cut + k.P := by
  have a := over_stamp G hn r c t hc hp hb
  have b := (reach_inv G hn r.reach).1.slow c t hc (by rw [hp]; rfl)
  simp only [Cfg.bound, hp] at b; omega

end Wait
#print axioms Wait.limit_bound
#print axioms Wait.one_core
#print axioms Wait.no_lost_core
#print axioms Wait.earliest_first
#print axioms Wait.no_cutting_in
#print axioms Wait.opp_never_waits
#print axioms Wait.compile_bound
#print axioms Wait.worker_bound
#print axioms Wait.not_stuck
#print axioms Wait.evict_useful
#print axioms Wait.done_stays
