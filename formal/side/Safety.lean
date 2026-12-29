import Model
namespace Groups

/-! ## 数え上げの補題 -/

theorem cnt_congr {n : Nat} {p q : Nat → Bool} (h : ∀ i, i < n → p i = q i) : cnt n p = cnt n q := by
  induction n with
  | zero => rfl
  | succ n ih =>
    simp only [cnt]
    rw [ih fun i hi => h i (by omega), h n (by omega)]

/-- 1 か所だけ違うときの差 -/
theorem cnt_one {n : Nat} {p q : Nat → Bool} (i : Nat) (hi : i < n) (h : ∀ j, j ≠ i → p j = q j) :
    cnt n p + (if q i then 1 else 0) = cnt n q + (if p i then 1 else 0) := by
  induction n with
  | zero => omega
  | succ n ih =>
    simp only [cnt]
    by_cases e : i = n
    · subst e
      rw [cnt_congr fun j hj => h j (by omega)]; omega
    · have := ih (by omega)
      rw [h n (by omega)]; omega

theorem cnt_zero {n : Nat} {p : Nat → Bool} (h : cnt n p = 0) (i : Nat) (hi : i < n) : p i = false := by
  induction n with
  | zero => omega
  | succ n ih =>
    simp only [cnt] at h
    by_cases e : i = n
    · subst e; cases hp : p i <;> simp_all
    · exact ih (by omega) (by omega)

theorem cnt_pos {n : Nat} {p : Nat → Bool} (h : 0 < cnt n p) : ∃ i, i < n ∧ p i = true := by
  induction n with
  | zero => simp [cnt] at h
  | succ n ih =>
    simp only [cnt] at h
    cases hp : p n
    · simp [hp] at h
      obtain ⟨i, hi, hq⟩ := ih h
      exact ⟨i, by omega, hq⟩
    · exact ⟨n, by omega, hp⟩

theorem cnt_lt {n : Nat} {p : Nat → Bool} (h : cnt n p < n) : ∃ i, i < n ∧ p i = false := by
  induction n with
  | zero => omega
  | succ n ih =>
    simp only [cnt] at h
    cases hp : p n
    · exact ⟨n, by omega, hp⟩
    · simp [hp] at h
      obtain ⟨i, hi, hq⟩ := ih h
      exact ⟨i, by omega, hq⟩

/-! ## 不変条件 -/

structure Inv (k : Cfg) (s : State) : Prop where
  occ : ∀ c t, s.core c = some t → c < k.nc ∧ t < k.nt ∧ s.st t = .running
  inj : ∀ c d t, s.core c = some t → s.core d = some t → c = d
  run : ∀ t, s.st t = .running → ∃ c, s.core c = some t
  rng : ∀ t, s.st t ≠ .new → t < k.nt
  quota : ∀ g, used k s g ≤ k.quota g
  serve : ∀ t, s.serving t = true ↔ s.st t = .waitReply
  token : ∀ t, s.st t = .waitEvent → s.due t = false
  slotLive : ∀ t j, s.slot t = some j → (s.st t).live = true ∧ j < k.slots (k.grp t)
  slotRun : ∀ t, s.st t = .running → s.slot t ≠ none
  slotUniq : ∀ t u j, k.grp t = k.grp u → s.slot t = some j → s.slot u = some j → t = u
  dead : ∀ g, s.freed g = true → s.cancel g = true ∧ ∀ t, k.grp t = g → (s.st t).live = false

theorem inv_init (k : Cfg) (n : Nat) : Inv k (init n) := by
  constructor <;> simp [init, used, TS.live]
  intro g
  have : cnt k.nt (fun _ => false) = 0 := by
    generalize k.nt = m
    induction m <;> simp_all [cnt]
  omega

/-- タスク t の状態だけが変わったときの used -/
theorem used_upd (k : Cfg) (s s' : State) (t : Nat) (v : TS) (ht : t < k.nt) (h : s'.st = upd s.st t v) (g : Nat) :
    used k s' g + (if k.grp t = g ∧ s.st t = .running then 1 else 0)
      = used k s g + (if k.grp t = g ∧ v = .running then 1 else 0) := by
  have := cnt_one (n := k.nt) (p := fun u => decide (k.grp u = g) && decide (s'.st u = .running))
    (q := fun u => decide (k.grp u = g) && decide (s.st u = .running)) t ht
    (by intro j hj; simp [h, upd, hj])
  simpa [used, h, upd] using this

theorem used_le (k : Cfg) (s s' : State) (t : Nat) (v : TS) (ht : t < k.nt) (h : s'.st = upd s.st t v)
    (hv : v ≠ .running) (g : Nat) : used k s' g ≤ used k s g := by
  have := used_upd k s s' t v ht h g
  simp [hv] at this; omega

theorem used_run (k : Cfg) (s s' : State) (t : Nat) (ht : t < k.nt) (h : s'.st = upd s.st t .running)
    (hs : s.st t ≠ .running) (hq : used k s (k.grp t) < k.quota (k.grp t))
    (q : ∀ g, used k s g ≤ k.quota g) (g : Nat) : used k s' g ≤ k.quota g := by
  have h1 := used_upd k s s' t .running ht h g
  have h2 := q g
  by_cases e : k.grp t = g
  · subst e; simp [hs] at h1; omega
  · simp [e] at h1; omega

theorem used_same (k : Cfg) (s s' : State) (h : s'.st = s.st) (g : Nat) : used k s' g = used k s g := by
  simp [used, h]

theorem inv_step {k : Cfg} (G : Good k) {s s' : State} {a : Action} (I : Inv k s) (h : step k s a = some s') :
    Inv k s' := by
  obtain ⟨occ, inj, rn, rng, quota, serve, token, slotLive, slotRun, slotUniq, dead⟩ := I
  cases a with
  | submit t =>
    simp only [step] at h
    split at h <;> simp at h
    rename_i hg; obtain ⟨ht, hs, hc⟩ := hg
    subst h
    constructor <;> (try simp only [upd])
    case quota => intro g; exact Nat.le_trans (used_le k s _ t .ready ht rfl (by simp) g) (quota g)
    all_goals grind [TS.live]
  | dispatch c t j =>
    simp only [step] at h
    split at h <;> simp at h
    rename_i hg
    obtain ⟨hc, hf, ht, hs, hcan, hq, hb, hsl⟩ := hg
    have hfree : s.slot t = none → j < k.slots (k.grp t) ∧
        ∀ u, k.grp u = k.grp t → s.slot u ≠ some j := by
      intro hn
      simp [slotOk, G.a, hn] at hsl
      refine ⟨hsl.1, fun u hu he => ?_⟩
      have hl := (slotLive u j he).1
      have : u < k.nt := rng u (by intro e; simp [e, TS.live] at hl)
      have := cnt_zero hsl.2 u this
      simp [hu, he] at this
    subst h
    constructor <;> (try simp only [upd, newSlot, G.a])
    case quota => exact used_run k s _ t ht rfl (by simp [hs]) hq quota
    all_goals grind [TS.live]
  | yield c =>
    simp only [step] at h
    split at h <;> try simp at h
    rename_i t hcore
    obtain ⟨hy, h⟩ := h
    have ⟨hc, ht, hs⟩ := occ c t hcore
    subst h
    constructor <;> (try simp only [upd])
    case quota => intro g; exact Nat.le_trans (used_le k s _ t .ready ht rfl (by simp) g) (quota g)
    all_goals grind [TS.live]
  | request c =>
    simp only [step] at h
    split at h <;> try simp at h
    rename_i t hcore
    obtain ⟨hy, h⟩ := h
    have ⟨hc, ht, hs⟩ := occ c t hcore
    subst h
    constructor <;> (try simp only [upd])
    case quota => intro g; exact Nat.le_trans (used_le k s _ t .waitReply ht rfl (by simp) g) (quota g)
    all_goals grind [TS.live]
  | reply t =>
    simp only [step] at h
    split at h <;> simp at h
    rename_i hsv
    have hw := (serve t).1 hsv
    have ht := rng t (by simp [hw])
    simp only [hw, ite_true] at h
    subst h
    constructor <;> (try simp only [upd])
    case quota => intro g; exact Nat.le_trans (used_le k s _ t .ready ht rfl (by simp) g) (quota g)
    all_goals grind [TS.live]
  | park c =>
    simp only [step] at h
    split at h <;> try simp at h
    rename_i t hcore
    obtain ⟨hy, h⟩ := h
    have ⟨hc, ht, hs⟩ := occ c t hcore
    have hi := G.b
    split at h <;> simp at h <;> subst h
    · constructor <;> (try simp only [upd])
      case quota => exact quota
      all_goals grind [TS.live]
    · constructor <;> (try simp only [upd])
      case quota => intro g; exact Nat.le_trans (used_le k s _ t .waitEvent ht rfl (by simp) g) (quota g)
      all_goals grind [TS.live]
  | event t =>
    simp only [step] at h
    split at h <;> try simp at h
    rename_i hl
    have ht := rng t (by intro e; simp [e, TS.live] at hl)
    split at h <;> simp at h <;> subst h
    · constructor <;> (try simp only [upd])
      case quota => intro g; exact Nat.le_trans (used_le k s _ t .ready ht rfl (by simp) g) (quota g)
      all_goals grind [TS.live]
    · constructor <;> (try simp only [upd])
      case quota => exact quota
      all_goals grind [TS.live]
  | finish c =>
    simp only [step] at h
    split at h <;> simp at h
    rename_i t hcore
    have ⟨hc, ht, hs⟩ := occ c t hcore
    subst h
    constructor <;> (try simp only [upd])
    case quota => intro g; exact Nat.le_trans (used_le k s _ t .done ht rfl (by simp) g) (quota g)
    all_goals grind [TS.live]
  | cancel g =>
    simp [step] at h; subst h
    constructor <;> (try simp only [upd])
    case quota => exact quota
    all_goals grind [TS.live]
  | drop t =>
    simp only [step] at h
    split at h <;> simp at h
    rename_i hg
    simp [canDrop, G.c] at hg
    have ht := rng t (by intro e; simp [e] at hg)
    subst h
    constructor <;> (try simp only [upd])
    case quota => intro g; exact Nat.le_trans (used_le k s _ t .done ht rfl (by simp) g) (quota g)
    all_goals grind [TS.live]
  | free g =>
    simp only [step] at h
    split at h <;> simp at h
    rename_i hg
    have hz : ∀ t, k.grp t = g → (s.st t).live = false := by
      intro t e
      by_cases ht : t < k.nt
      · have := cnt_zero hg.2 t ht; simpa [e] using this
      · have : s.st t = .new := Classical.byContradiction fun hn => ht (rng t hn)
        simp [this, TS.live]
    subst h
    constructor <;> (try simp only [upd])
    case quota => exact quota
    all_goals grind [TS.live]
  | setLimit n =>
    simp only [step] at h
    split at h <;> simp at h
    subst h; exact ⟨occ, inj, rn, rng, quota, serve, token, slotLive, slotRun, slotUniq, dead⟩
  | setHold n =>
    simp [step] at h
    subst h; exact ⟨occ, inj, rn, rng, quota, serve, token, slotLive, slotRun, slotUniq, dead⟩

theorem inv_reach {k : Cfg} (G : Good k) {n : Nat} {s : State} (r : Reach k n s) : Inv k s := by
  induction r with
  | init => exact inv_init k n
  | step _ h ih => exact inv_step G ih h

end Groups
