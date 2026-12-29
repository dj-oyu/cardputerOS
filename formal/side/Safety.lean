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

theorem used_off {k : Cfg} {s s' : State} {t : Nat} {v : TS} (q : ∀ g, used k s g ≤ k.quota g) (ht : t < k.nt)
    (h : s'.st = upd s.st t v) (hv : v ≠ .running) (g : Nat) : used k s' g ≤ k.quota g := by
  have := used_upd k s s' t v ht h g
  have := q g
  simp [hv] at *; omega

theorem used_run (k : Cfg) (s s' : State) (t : Nat) (ht : t < k.nt) (h : s'.st = upd s.st t .running)
    (hs : s.st t ≠ .running) (hq : used k s (k.grp t) < k.quota (k.grp t))
    (q : ∀ g, used k s g ≤ k.quota g) (g : Nat) : used k s' g ≤ k.quota g := by
  have h1 := used_upd k s s' t .running ht h g
  have h2 := q g
  by_cases e : k.grp t = g
  · subst e; simp [hs] at h1; omega
  · simp [e] at h1; omega

/-! 操作ごとに 1 つの補題にする: 並列に検査できる -/

/-- 変わらない項目はそのまま、割り当ては `used_off`、残りは `grind` -/
macro "each" : tactic => `(tactic| (constructor <;> (try simp only [upd]) <;>
  first | assumption | exact used_off (by assumption) (by assumption) rfl (by simp) | grind [TS.live]))

theorem step_submit {k : Cfg} {s s' : State} {t : Nat} (I : Inv k s)
    (h : step k s (.submit t) = some s') : Inv k s' := by
  obtain ⟨occ, inj, rn, rng, quota, serve, token, slotLive, slotRun, slotUniq, dead⟩ := I
  simp only [step] at h; split at h <;> simp at h
  rename_i hg; obtain ⟨ht, hs, hc⟩ := hg; subst h; each

theorem step_dispatch {k : Cfg} (G : Good k) {s s' : State} {c} {t} {j} (I : Inv k s)
    (h : step k s (.dispatch c t j) = some s') : Inv k s' := by
  obtain ⟨occ, inj, rn, rng, quota, serve, token, slotLive, slotRun, slotUniq, dead⟩ := I
  simp only [step] at h; split at h <;> simp at h
  rename_i hg; obtain ⟨hc, hf, ht, hs, hcan, hq, hb, hsl⟩ := hg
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
  have := used_run k s { s with st := upd s.st t .running } t ht rfl (by simp [hs]) hq quota
  simp only [newSlot, G.a]; each

theorem step_yield {k : Cfg} {s s' : State} {c : Nat} (I : Inv k s)
    (h : step k s (.yield c) = some s') : Inv k s' := by
  obtain ⟨occ, inj, rn, rng, quota, serve, token, slotLive, slotRun, slotUniq, dead⟩ := I
  simp only [step] at h; split at h <;> try simp at h
  rename_i t hcore; have ⟨hc, ht, hs⟩ := occ c t hcore
  obtain ⟨_, h⟩ := h; subst h; each

theorem step_request {k : Cfg} {s s' : State} {c : Nat} (I : Inv k s)
    (h : step k s (.request c) = some s') : Inv k s' := by
  obtain ⟨occ, inj, rn, rng, quota, serve, token, slotLive, slotRun, slotUniq, dead⟩ := I
  simp only [step] at h; split at h <;> try simp at h
  rename_i t hcore; have ⟨hc, ht, hs⟩ := occ c t hcore
  obtain ⟨_, h⟩ := h; subst h; each

theorem step_reply {k : Cfg} {s s' : State} {t : Nat} (I : Inv k s)
    (h : step k s (.reply t) = some s') : Inv k s' := by
  obtain ⟨occ, inj, rn, rng, quota, serve, token, slotLive, slotRun, slotUniq, dead⟩ := I
  simp only [step] at h; split at h <;> simp at h
  rename_i hsv; have hw := (serve t).1 hsv; have ht := rng t (by simp [hw])
  simp only [hw, ite_true] at h; subst h; each

theorem step_park {k : Cfg} (G : Good k) {s s' : State} {c : Nat} (I : Inv k s)
    (h : step k s (.park c) = some s') : Inv k s' := by
  obtain ⟨occ, inj, rn, rng, quota, serve, token, slotLive, slotRun, slotUniq, dead⟩ := I
  simp only [step] at h; split at h <;> try simp at h
  rename_i t hcore; have ⟨hc, ht, hs⟩ := occ c t hcore
  obtain ⟨_, h⟩ := h; have hi := G.b
  split at h <;> simp at h <;> subst h <;> each

theorem step_event {k : Cfg} {s s' : State} {t : Nat} (I : Inv k s)
    (h : step k s (.event t) = some s') : Inv k s' := by
  obtain ⟨occ, inj, rn, rng, quota, serve, token, slotLive, slotRun, slotUniq, dead⟩ := I
  simp only [step] at h; split at h <;> try simp at h
  rename_i hl; have ht := rng t (by intro e; simp [e, TS.live] at hl)
  split at h <;> simp at h <;> subst h <;> each

theorem step_finish {k : Cfg} {s s' : State} {c : Nat} (I : Inv k s)
    (h : step k s (.finish c) = some s') : Inv k s' := by
  obtain ⟨occ, inj, rn, rng, quota, serve, token, slotLive, slotRun, slotUniq, dead⟩ := I
  simp only [step] at h; split at h <;> try simp at h
  rename_i t hcore; have ⟨hc, ht, hs⟩ := occ c t hcore
  subst h; each

theorem step_drop {k : Cfg} (G : Good k) {s s' : State} {t : Nat} (I : Inv k s)
    (h : step k s (.drop t) = some s') : Inv k s' := by
  obtain ⟨occ, inj, rn, rng, quota, serve, token, slotLive, slotRun, slotUniq, dead⟩ := I
  simp only [step] at h; split at h <;> simp at h
  rename_i hg; simp [canDrop, G.c] at hg
  have ht := rng t (by intro e; simp [e] at hg)
  subst h; each

theorem step_free {k : Cfg} {s s' : State} {g : Nat} (I : Inv k s)
    (h : step k s (.free g) = some s') : Inv k s' := by
  obtain ⟨occ, inj, rn, rng, quota, serve, token, slotLive, slotRun, slotUniq, dead⟩ := I
  simp only [step] at h; split at h <;> simp at h
  rename_i hg
  have hz : ∀ t, k.grp t = g → (s.st t).live = false := by
    intro t e
    by_cases ht : t < k.nt
    · simpa [e] using cnt_zero hg.2 t ht
    · simp [show s.st t = .new from Classical.byContradiction fun hn => ht (rng t hn), TS.live]
  subst h; each

theorem inv_step {k : Cfg} (G : Good k) {s s' : State} {a : Action} (I : Inv k s) (h : step k s a = some s') :
    Inv k s' := by
  cases a with
  | submit => exact step_submit I h
  | dispatch => exact step_dispatch G I h
  | yield => exact step_yield I h
  | request => exact step_request I h
  | reply => exact step_reply I h
  | park => exact step_park G I h
  | event => exact step_event I h
  | finish => exact step_finish I h
  | drop => exact step_drop G I h
  | free => exact step_free I h
  | cancel g => simp [step] at h; subst h; exact { I with dead := fun x hx => by have := I.dead x hx; grind [upd] }
  | setLimit => simp only [step] at h; split at h <;> simp at h; subst h; exact { I with }
  | setHold => simp [step] at h; subst h; exact { I with }

theorem inv_reach {k : Cfg} (G : Good k) {n : Nat} {s : State} (r : Reach k n s) : Inv k s := by
  induction r with
  | init => exact inv_init k n
  | step _ h ih => exact inv_step G ih h

end Groups
