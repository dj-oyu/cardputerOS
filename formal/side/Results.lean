import Safety
namespace Groups

/-! ## 安全性 (どの手順で到達した状態でも成り立つ) -/
section
variable {k : Cfg} {n : Nat} {s : State}

/-- A. 1 つの仕事が 2 つのコアで同時に動くことはない -/
theorem one_core (G : Good k) (r : Reach k n s) {c d t : Nat} (h : s.core c = some t) (h' : s.core d = some t) : c = d :=
  (inv_reach G r).inj c d t h h'

/-- B. グループは割り当てを超えてコアを使わない -/
theorem in_quota (G : Good k) (r : Reach k n s) (g : Nat) : used k s g ≤ k.quota g := (inv_reach G r).quota g

/-- C. 同じグループの、始まってまだ終わらない 2 つの仕事は、作業メモリを共有しない -/
theorem own_slot (G : Good k) (r : Reach k n s) {t u j : Nat} (g : k.grp t = k.grp u)
    (h : s.slot t = some j) (h' : s.slot u = some j) : t = u := (inv_reach G r).slotUniq t u j g h h'

/-- D. メモリを返したグループの仕事は、動いておらず、コア 0 もそのメモリを使っていない -/
theorem free_safe (G : Good k) (r : Reach k n s) {g t : Nat} (f : s.freed g = true) (e : k.grp t = g) :
    (∀ c, s.core c ≠ some t) ∧ s.serving t = false := by
  have I := inv_reach G r
  have hl := (I.dead g f).2 t e
  constructor
  · intro c h; have := (I.occ c t h).2.2; simp [this, TS.live] at hl
  · cases h : s.serving t
    · rfl
    · have := (I.serve t).1 h; simp [this, TS.live] at hl

/-- E. まだ見ていない出来事があるのに眠っている仕事はない -/
theorem no_lost_wakeup (G : Good k) (r : Reach k n s) {t : Nat} (h : s.st t = .waitEvent) : s.due t = false :=
  (inv_reach G r).token t h
end

/-! ## コアの数 -/

def held (k : Cfg) (s : State) (g : Nat) : Nat :=
  cnt k.nc fun c => match s.core c with | some t => decide (k.grp t = g) | none => false

/-- 片付けの残り: 実行中 3、返事待ち 2、そのほかの途中 1 -/
def TS.weight : TS → Nat
  | .running => 3 | .waitReply => 2 | .ready => 1 | .waitEvent => 1 | .new => 0 | .done => 0

/-- 1 手で起こること: 動くのは高々 1 つの仕事。何もない、コアの外で変わる、コアを離れる、コアに乗る、のどれか -/
inductive Moves (k : Cfg) (s s' : State) (a : Action) : Prop
  | same (st : s'.st = s.st) (core : s'.core = s.core)
  | rest (t : Nat) (v : TS) (ht : t < k.nt) (was : s.st t ≠ .running) (hv : v ≠ .running) (st : s'.st = upd s.st t v)
      (core : s'.core = s.core) (w : s.cancel (k.grp t) = true → v.weight ≤ (s.st t).weight)
  | off (c t : Nat) (v : TS) (at' : s.core c = some t) (hv : v ≠ .running) (st : s'.st = upd s.st t v)
      (core : s'.core = upd s.core c none)
  | on (c t j : Nat) (e : a = .dispatch c t j) (ok : canDispatch k s c t j) (st : s'.st = upd s.st t .running)
      (core : s'.core = upd s.core c (some t))

theorem moves {k : Cfg} (G : Good k) {s s' : State} {a : Action} (I : Inv k s) (h : step k s a = some s') : Moves k s s' a := by
  cases a <;> simp only [step] at h <;> (repeat' split at h) <;> simp at h <;> try subst h
  case submit.isTrue hg => exact .rest _ .ready hg.1 (by simp [hg.2.1]) (by simp) rfl rfl (by simp [hg.2.2])
  case dispatch.isTrue hg => exact .on _ _ _ rfl hg rfl rfl
  case reply.isTrue.isFalse hv hw => exact absurd ((I.serve _).1 hv) hw
  case reply.isTrue.isTrue hw =>
    exact .rest _ .ready (I.rng _ (by simp [hw])) (by simp [hw]) (by simp) rfl rfl (by simp [hw, TS.weight])
  case event.isTrue.isTrue hw =>
    exact .rest _ .ready (I.rng _ (by simp [hw])) (by simp [hw]) (by simp) rfl rfl (by simp [hw, TS.weight])
  case drop.isTrue hg =>
    simp [canDrop, G.c] at hg
    exact .rest _ .done (I.rng _ (by intro e; simp [e] at hg)) (by intro e; simp [e] at hg) (by simp) rfl rfl (by simp [TS.weight])
  all_goals first
    | exact .same rfl rfl
    | exact .off _ _ _ (by assumption) (by simp) rfl rfl
    | (obtain ⟨_, h⟩ := h; subst h; exact .off _ _ _ (by assumption) (by simp) rfl rfl)

theorem busy_step {k : Cfg} (G : Good k) {s s' : State} {a : Action} (I : Inv k s)
    (h : step k s a = some s') : busy k s' ≤ busy k s ∨ (∃ c t j, a = .dispatch c t j ∧ busy k s' = busy k s + 1) := by
  have one : ∀ (c : Nat) (x : Option Nat), c < k.nc → s'.core = upd s.core c x →
      busy k s' + (if (s.core c).isSome then 1 else 0) = busy k s + if x.isSome then 1 else 0 := by
    intro c x hc e
    simpa [busy, e, upd] using cnt_one (n := k.nc) (p := fun d => (s'.core d).isSome) (q := fun d => (s.core d).isSome) c hc
      (by intro j hj; simp [e, upd, hj])
  cases moves G I h with
  | same _ core | rest _ _ _ _ _ _ core _ => left; simp [busy, core]
  | off c t _ hc _ _ core => have := one c none (I.occ c t hc).1 core; simp [hc] at this; omega
  | on c t j e ok _ core => have := one c (some t) ok.1 core; simp [ok.2.1] at this; exact .inr ⟨c, t, j, e, this⟩

/-- F. 電源管理が上限を下げた後、使用数は増えない。上限より下なら上限を超えない -/
theorem limit_respected {k : Cfg} (G : Good k) {n : Nat} {s s' : State} {a : Action} (r : Reach k n s)
    (h : step k s a = some s') : busy k s' ≤ max (busy k s) s.limit := by
  rcases busy_step G (inv_reach G r) h with h1 | ⟨c, t, j, rfl, h1⟩
  · omega
  · simp only [step] at h; split at h <;> simp at h
    rename_i hg; have := hg.2.2.2.2.2.2.1; omega

/-- G. カーネルが hold 個を頼んでいる間、ほかのグループはその分を取らない -/
theorem hold_respected {k : Cfg} (G : Good k) {n : Nat} {s s' : State} {c t j : Nat} (r : Reach k n s)
    (hp : k.grp t ≠ 0) (h : step k s (.dispatch c t j) = some s') : busy k s' + s.hold ≤ s.limit := by
  have hb := busy_step G (inv_reach G r) h
  simp only [step] at h; split at h <;> simp at h
  rename_i hg; have := hg.2.2.2.2.2.2.1; simp [reserve, hp] at this
  rcases hb with h1 | ⟨_, _, _, _, h1⟩ <;> omega

theorem held_used {k : Cfg} (G : Good k) {n : Nat} {s : State} (r : Reach k n s) (g : Nat) : held k s g = used k s g := by
  induction r with
  | init =>
    have z : ∀ m, cnt m (fun _ => false) = 0 := by intro m; induction m <;> simp_all [cnt]
    simp [held, used, init, z]
  | @step s s' a r h ih =>
    have I := inv_reach G r
    have one : ∀ (c : Nat) (x : Option Nat), c < k.nc → s'.core = upd s.core c x →
        held k s' g + (if (match s.core c with | some t => decide (k.grp t = g) | none => false) then 1 else 0) =
          held k s g + if (match x with | some t => decide (k.grp t = g) | none => false) then 1 else 0 := by
      intro c x hc e
      simpa [held, e, upd] using cnt_one (n := k.nc) (p := fun d => match s'.core d with | some t => decide (k.grp t = g) | none => false)
        (q := fun d => match s.core d with | some t => decide (k.grp t = g) | none => false) c hc
        (by intro j hj; simp [e, upd, hj])
    cases moves G I h with
    | same st core => simpa [held, used, st, core] using ih
    | rest t v ht was hv st core _ =>
      have := used_upd k s s' t v ht st g
      simp [was, hv] at this; simp only [held, core] at *; omega
    | off c t v hc hv st core =>
      have ⟨h1, h2, h3⟩ := I.occ c t hc
      have := used_upd k s s' t v h2 st g; have := one c none h1 core
      simp [hc, hv, h3] at *; omega
    | on c t j _ ok st core =>
      have := used_upd k s s' t .running ok.2.2.1 st g; have := one c (some t) ok.1 core
      simp [ok.2.1, ok.2.2.2.1] at *; omega

/-- H. ページの割り当てを nc - 1 以下にすれば、ページが使っていないコアが必ず 1 つはある -/
theorem spare_core {k : Cfg} (G : Good k) {n : Nat} {s : State} (r : Reach k n s) {g : Nat} (hq : k.quota g < k.nc) :
    ∃ c, c < k.nc ∧ ∀ t, s.core c = some t → k.grp t ≠ g := by
  have h1 := held_used G r g
  have h2 := in_quota G r g
  obtain ⟨c, hc, hp⟩ := cnt_lt (n := k.nc) (p := fun c => match s.core c with | some t => decide (k.grp t = g) | none => false)
    (by simp only [held] at h1; omega)
  refine ⟨c, hc, fun t ht => ?_⟩
  simpa [ht] using hp

/-! ## 進行 -/

theorem limit_le {k : Cfg} {n : Nat} {s : State} (hn : n ≤ k.nc) (r : Reach k n s) : s.limit ≤ k.nc := by
  induction r with
  | init => exact hn
  | @step s s' a _ h ih =>
    cases a <;> simp only [step] at h <;> (repeat' (split at h)) <;> simp at h <;>
      first | (subst h; first | exact ih | assumption) | (obtain ⟨_, h⟩ := h; subst h; exact ih)

/-- I. 枠と上限に余りがあれば、中断した仕事は必ずどこかのコアで再開できる (作業メモリの空きは要らない) -/
theorem can_resume {k : Cfg} {n : Nat} {s : State} (hn : n ≤ k.nc) (r : Reach k n s) {t : Nat}
    (ht : t < k.nt) (h : s.st t = .ready) (hs : s.slot t ≠ none) (hc : s.cancel (k.grp t) = false)
    (hq : used k s (k.grp t) < k.quota (k.grp t)) (hb : busy k s + reserve s (k.grp t) < s.limit) :
    ∃ c, canDispatch k s c t 0 := by
  have := limit_le hn r
  obtain ⟨c, h1, h2⟩ := cnt_lt (n := k.nc) (p := fun c => (s.core c).isSome) (by simp only [busy] at hb; omega)
  exact ⟨c, h1, by simpa using h2, ht, h, hc, hq, hb, Or.inr (Or.inl hs)⟩

/-- J. 上限が 0 (ワーカー禁止) なら、どの仕事もワーカーでは始まらない: コア 0 で動かす道が要る -/
theorem limit_zero_stuck {k : Cfg} {s : State} (h : s.limit = 0) (c t j : Nat) : step k s (.dispatch c t j) = none := by
  simp only [step]; rw [ite_eq_right]; intro hg; have := hg.2.2.2.2.2.2.1; omega

/-! ## 中止したグループは必ず片付く -/

def sum : Nat → (Nat → Nat) → Nat
  | 0, _ => 0
  | n+1, f => sum n f + f n

theorem sum_congr {n : Nat} {p q : Nat → Nat} (h : ∀ i, i < n → p i = q i) : sum n p = sum n q := by
  induction n with
  | zero => rfl
  | succ n ih => simp only [sum]; rw [ih fun i hi => h i (by omega), h n (by omega)]

theorem sum_one {n : Nat} {p q : Nat → Nat} (i : Nat) (hi : i < n) (h : ∀ j, j ≠ i → p j = q j) :
    sum n p + q i = sum n q + p i := by
  induction n with
  | zero => omega
  | succ n ih =>
    simp only [sum]
    by_cases e : i = n
    · subst e; rw [sum_congr fun j hj => h j (by omega)]; omega
    · have := ih (by omega); rw [h n (by omega)]; omega

theorem sum_pos {n : Nat} {p : Nat → Nat} (h : 0 < sum n p) : ∃ i, i < n ∧ 0 < p i := by
  induction n with
  | zero => simp [sum] at h
  | succ n ih =>
    simp only [sum] at h
    by_cases e : 0 < p n
    · exact ⟨n, by omega, e⟩
    · obtain ⟨i, hi, hp⟩ := ih (by omega); exact ⟨i, by omega, hp⟩

def work (k : Cfg) (s : State) (g : Nat) : Nat := sum k.nt fun t => if k.grp t = g then (s.st t).weight else 0

theorem work_upd (k : Cfg) (s s' : State) (t : Nat) (v : TS) (ht : t < k.nt) (h : s'.st = upd s.st t v) (g : Nat) :
    work k s' g + (if k.grp t = g then (s.st t).weight else 0) = work k s g + (if k.grp t = g then v.weight else 0) := by
  have := sum_one (n := k.nt) (p := fun u => if k.grp u = g then (s'.st u).weight else 0)
    (q := fun u => if k.grp u = g then (s.st u).weight else 0) t ht (by intro j hj; simp [h, upd, hj])
  simpa [work, h, upd] using this

theorem work_le (k : Cfg) (s s' : State) (t : Nat) (v : TS) (ht : t < k.nt) (h : s'.st = upd s.st t v) (g : Nat)
    (hw : k.grp t = g → v.weight ≤ (s.st t).weight) : work k s' g ≤ work k s g := by
  have := work_upd k s s' t v ht h g
  by_cases e : k.grp t = g
  · have := hw e; simp [e] at *; omega
  · simp [e] at *; omega

/-- K1. 中止した後は、何が起きても残りは増えない -/
theorem drain_mono {k : Cfg} (G : Good k) {n : Nat} {s s' : State} {a : Action} (r : Reach k n s) {g : Nat}
    (hc : s.cancel g = true) (h : step k s a = some s') : work k s' g ≤ work k s g := by
  have I := inv_reach G r
  cases moves G I h with
  | same st _ => simp [work, st]
  | rest t v ht _ _ st _ w => exact work_le k s _ t v ht st g fun e => w (e ▸ hc)
  | off c t v h1 _ st _ =>
    have ⟨_, ht, hs⟩ := I.occ c t h1
    exact work_le k s _ t v ht st g fun _ => by rw [hs]; cases v <;> decide
  | on c t _ _ ok st _ => exact work_le k s _ t _ ok.2.2.1 st g fun e => by have := ok.2.2.2.2.1; simp [e, hc] at this

/-- K2. 残りがあれば、それを必ず減らす手が 1 つはできる: 走っている仕事が終わる、コア 0 が返事をする、待つ仕事を捨てる -/
theorem drain_step {k : Cfg} (G : Good k) {n : Nat} {s : State} (r : Reach k n s) {g : Nat}
    (hc : s.cancel g = true) (hw : 0 < work k s g) :
    ∃ a s', step k s a = some s' ∧ work k s' g < work k s g ∧ s'.cancel g = true := by
  have I := inv_reach G r
  obtain ⟨t, ht, hp⟩ := sum_pos hw
  have hg : k.grp t = g := Classical.byContradiction fun e => by simp [e] at hp
  simp [hg] at hp
  have key : ∀ (s' : State) (v : TS), s'.st = upd s.st t v → v.weight < (s.st t).weight → work k s' g < work k s g := by
    intro s' v e hv
    have := work_upd k s s' t v ht e g
    simp [hg] at this; omega
  cases hs : s.st t with
  | new => simp [hs, TS.weight] at hp
  | done => simp [hs, TS.weight] at hp
  | running =>
    obtain ⟨c, hcore⟩ := I.run t hs
    exact ⟨.finish c, { s with core := upd s.core c none, st := upd s.st t .done, slot := upd s.slot t none },
      by simp only [step, hcore], key _ .done rfl (by simp [hs, TS.weight]), hc⟩
  | waitReply =>
    have hv := (I.serve t).2 hs
    exact ⟨.reply t, { s with serving := upd s.serving t false, st := upd s.st t .ready },
      by simp only [step, hv, hs, ite_true], key _ .ready rfl (by simp [hs, TS.weight]), hc⟩
  | ready | waitEvent =>
    have hd : canDrop k s t := ⟨by rw [hg]; exact hc, by simp [hs]⟩
    exact ⟨.drop t, { s with st := upd s.st t .done, slot := upd s.slot t none },
      by simp only [step, hd, ite_true], key _ .done rfl (by simp [hs, TS.weight]), hc⟩

theorem live_zero (k : Cfg) (s : State) (g : Nat) (h : work k s g = 0) : live k s g = 0 := by
  apply Classical.byContradiction; intro hn
  obtain ⟨t, ht, hp⟩ := cnt_pos (Nat.pos_of_ne_zero hn)
  simp at hp
  have := work_upd k s { s with st := upd s.st t .done } t .done ht rfl g
  have hw : 0 < (s.st t).weight := by cases e : s.st t <;> simp_all [TS.live, TS.weight]
  have z : TS.done.weight = 0 := rfl
  simp only [hp.1, h, ite_true, z] at this; omega

/-- K3. 中止したグループは、残り以下の手数の後にメモリを返せる -/
theorem drain {k : Cfg} (G : Good k) {n : Nat} {g : Nat} : ∀ (m : Nat) {s : State}, Reach k n s → s.cancel g = true →
    work k s g ≤ m → ∃ as s', as.length ≤ m ∧ run k s as = some s' ∧ (step k s' (.free g)).isSome = true := by
  intro m
  induction m with
  | zero =>
    intro s _ hc hw
    exact ⟨[], s, by simp, rfl, by simp only [step]; rw [ite_eq_left ⟨hc, live_zero k s g (by omega)⟩]; rfl⟩
  | succ m ih =>
    intro s r hc hw
    by_cases h0 : work k s g = 0
    · exact ⟨[], s, by simp, rfl, by simp only [step]; rw [ite_eq_left ⟨hc, live_zero k s g h0⟩]; rfl⟩
    · obtain ⟨a, s1, h1, h2, h3⟩ := drain_step G r hc (by omega)
      obtain ⟨as, s', h4, h5, h6⟩ := ih (Reach.step r h1) h3 (by omega)
      exact ⟨a :: as, s', by simp; omega, by simp [run, h1, h5], h6⟩

end Groups
#print axioms Groups.one_core
#print axioms Groups.free_safe
#print axioms Groups.own_slot
#print axioms Groups.spare_core
#print axioms Groups.drain
#print axioms Groups.can_resume
#print axioms Groups.limit_respected
#print axioms Groups.in_quota
#print axioms Groups.no_lost_wakeup
#print axioms Groups.hold_respected
#print axioms Groups.drain_mono
#print axioms Groups.limit_zero_stuck
