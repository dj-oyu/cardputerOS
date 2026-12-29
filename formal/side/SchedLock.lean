import SchedSafety
/-!
ミューテックスと優先度の継承:
* 持ち主と「持っている」一覧は食い違わない。ミューテックスを待つ者には必ず他の持ち主がいて、空いたものを待ち続ける者はいない (`Mx`、`mx_step`)
* 操作のたびに、全員の優先度は「本来の優先度と、自分の持つミューテックスを待つ者のうち一番高いもの」になる (`right_step`)。
  ただし継承を 8 人より先までたどらないので、打ち切ったことがなければ (`deep = false`)
-/
namespace Sched
variable {π : Policy}
set_option linter.unusedSimpArgs false

structure Mx (s : State) : Prop where
  own : ∀ m t, s.owner m = some t ↔ m ∈ s.held t
  held : ∀ t, (s.held t).Nodup
  lock : ∀ t, s.lock t = true ↔ ∃ q u, s.pl t = .blocked q ∧ s.owner q = some u ∧ u ≠ t
  self : ∀ t q, s.pl t = .blocked q → s.owner q ≠ some t
  timed : ∀ t, s.lock t = true → s.wake t = none
  gone : ∀ t, s.pl t = .none ∨ s.pl t = .dead → s.held t = []
  pend : s.pend ≠ [] → s.owe ≠ []

theorem mx_init {p} : Mx (init p) := by
  constructor <;> simp [init] <;> grind

theorem mx_setPrio {s t p} (h : Mx s) : Mx (setPrio s t p) := ⟨h.own, h.held, h.lock, h.self, h.timed, h.gone, h.pend⟩

/-- 継承の計算が変えないもの -/
theorem chain_keeps {n s t} : (chain n s t).pend = s.pend ∧ (chain n s t).owe = s.owe ∧ (chain n s t).pl = s.pl ∧
    (chain n s t).owner = s.owner ∧ (chain n s t).held = s.held ∧ (chain n s t).lock = s.lock ∧ (chain n s t).wake = s.wake := by
  induction n generalizing s t with
  | zero => simp [chain]
  | succ n ih =>
    unfold chain
    split
    · simp
    · dsimp only
      split
      · next u _ => have := @ih (setPrio s t (due s t)) u; simpa [setPrio] using this
      · simp [setPrio]

theorem mx_chain {n s t} (h : Mx s) : Mx (chain n s t) := by
  obtain ⟨a, b, c, d, e, f, g⟩ := @chain_keeps n s t
  constructor
  · rw [d, e]; exact h.own
  · rw [e]; exact h.held
  · rw [f, c, d]; exact h.lock
  · rw [c, d]; exact h.self
  · rw [f, g]; exact h.timed
  · rw [c, e]; exact h.gone
  · rw [a, b]; exact h.pend

theorem mx_fold {l s} (h : Mx s) : Mx (List.foldl (chain far) s l) := by
  induction l generalizing s with
  | nil => exact h
  | cons u l ih => exact ih (mx_chain h)

/-- `settle` の前: pend の条件だけがまだ成り立たない -/
theorem mx_settle {s} (h : Mx { s with pend := [] }) : Mx (settle s) := by
  unfold settle
  split
  · exact mx_fold h
  · next o => exact ⟨h.own, h.held, h.lock, h.self, h.timed, h.gone, fun _ => o⟩

/-- ミューテックスを待っていない者だけが動く操作 -/
theorem mx_move {s s'} (h : Mx s) (o : s'.owner = s.owner) (l : s'.held = s.held) (k : s'.lock = s.lock) (g : s'.pend = [])
    (w : ∀ t, s.lock t = true → s'.wake t = none)
    (p : ∀ t, s'.pl t = s.pl t ∨ (s.lock t = false ∧ (∀ q, s'.pl t = .blocked q → s.owner q = none) ∧
      (s'.pl t = .none ∨ s'.pl t = .dead → s.held t = []))) : Mx s' := by
  constructor
  · rw [o, l]; exact h.own
  · rw [l]; exact h.held
  · rw [o, k]; intro t
    rcases p t with e | ⟨a, b, _⟩
    · rw [e]; exact h.lock t
    · constructor
      · intro c; rw [a] at c; cases c
      · rintro ⟨q, u, x, y, _⟩; rw [b q x] at y; cases y
  · rw [o]; intro t q e
    rcases p t with c | ⟨_, b, _⟩
    · exact h.self t q (c ▸ e)
    · rw [b q e]; simp
  · rw [k]; exact w
  · rw [l]; intro t e
    rcases p t with c | ⟨_, _, c⟩
    · exact h.gone t (c ▸ e)
    · exact c e
  · intro c; exact absurd g c

theorem not_locked {s t} (h : Mx s) (p : ∀ q, s.pl t = .blocked q → s.owner q = none) : s.lock t = false := by
  cases e : s.lock t with
  | false => rfl
  | true => obtain ⟨q, u, a, b, _⟩ := (h.lock t).1 e; rw [p q a] at b; cases b

theorem mx_free {s l b} (h : Mx s) (g : s.pend = []) (p : ∀ t ∈ l, s.lock t = false) : Mx (free s l b) := by
  refine mx_move h rfl rfl rfl g (fun t e => ?_) fun t => ?_
  · have := h.timed t e; simp only [free]; split <;> simp [this]
  · by_cases c : t ∈ l
    · right; exact ⟨p t c, by simp [free, c], by simp [free, c]⟩
    · left; simp [free, c]

/-- ミューテックス m の待ち行列に並んだところ -/
theorem mx_wait {s m t u} (i : Inv s) (h : Mx s) (np : s.pend = []) (r : s.run = some t) (hu : s.owner m = some u) (ne : ¬u = t) :
    let s' := stop s t (.blocked m)
    Mx { s' with wait := upd s.wait m (s.wait m ++ [t]), tmo := upd s.tmo t false, lock := upd s.lock t true } := by
  have ht := i.timed
  have hr := i.run
  obtain ⟨m1, m2, m3, m4, m5, m6, m7⟩ := h
  constructor <;> dsimp only [stop]
  case lock =>
    intro v
    by_cases c : v = t
    · subst c; simp only [upd, ite_true]; exact ⟨fun _ => ⟨m, u, rfl, hu, ne⟩, fun _ => trivial⟩
    · simp only [upd, c, ite_false]; exact m3 v
  case self =>
    intro v q a
    by_cases c : v = t
    · subst c; simp only [upd, ite_true] at a; cases a; rw [hu]; simpa using ne
    · simp only [upd, c, ite_false] at a; exact m4 v q a
  case timed =>
    intro v a
    by_cases c : v = t
    · subst c
      cases d : s.wake v with
      | none => rfl
      | some _ => have := ht v (by simp [d]); rw [(hr v).1 r] at this; rcases this with b | ⟨_, b⟩ <;> cases b
    · simp only [upd, c, ite_false] at a; exact m5 v a
  all_goals grind [upd]

/-- 誰も待たないミューテックスを手放したところ -/
theorem mx_drop {s m t} (h : Mx s) (own : s.owner m = some t) (free : ∀ v q, s.pl v = .blocked q → q ≠ m) :
    Mx { s with held := upd s.held t ((s.held t).filter (· ≠ m)), owner := upd s.owner m none, depth := upd s.depth m 0, pend := [] } := by
  obtain ⟨m1, m2, m3, m4, m5, m6, m7⟩ := h
  constructor <;> dsimp only
  case lock =>
    intro v; rw [m3 v]
    constructor <;> rintro ⟨q, u, a, b, d⟩ <;> refine ⟨q, u, a, ?_, d⟩ <;> simpa [upd, free v q a] using b
  case self => intro v q a; simpa [upd, free v q a] using m4 v q a
  all_goals grind [upd]

theorem mx_step {s s' a} (i : Inv s) (h : Mx s) (e : step π s a = some s') : Mx s' := by
  have hw := i.wait
  have hs := i.slp
  have ht := i.timed
  have hr := i.run
  have ho := i.owe
  have nl : ∀ t, s.run = some t → s.lock t = false := fun t r => not_locked h fun q e => by rw [(hr t).1 r] at e; cases e
  have np : ¬(s.owe ≠ [] ∨ s.said ≠ []) → s.pend = [] := by have := h.pend; grind
  have mv := @mx_move s
  have h' := h
  obtain ⟨m1, m2, m3, m4, m5, m6, m7⟩ := h'
  cases a <;> simp only [step] at e
  case ready t since tmo =>
    split at e <;> try contradiction
    split at e <;> try contradiction
    cases e
    have : s.pl t = .owe := by grind
    apply mx_settle
    refine mv h rfl rfl rfl rfl m5 fun u => ?_
    by_cases c : u = t
    · subst c; right; exact ⟨not_locked h fun q e => (by rw [this] at e; cases e), by simp [upd], by simp [upd]⟩
    · left; simp [upd, c]
  case prio | arm | fired | stay | ask | again | busy =>
    repeat' split at e
    all_goals first | contradiction | (cases e; exact ⟨m1, m2, m3, m4, m5, m6, m7⟩)
  case one q | all q =>
    split at e <;> try contradiction
    split at e <;> try contradiction
    cases e
    refine mx_free h (np (by assumption)) fun t m => not_locked h fun q' e => ?_
    have : t ∈ s.wait q := by first | exact m | exact List.mem_of_mem_take m
    rw [(hw t q).1 this] at e; cases e; assumption
  case abort t =>
    split at e <;> try contradiction
    split at e <;> try contradiction
    split at e <;> try contradiction
    all_goals (cases e; refine mx_free h (np (by assumption)) fun u m => ?_)
    all_goals (have : u = t := by simpa using m); subst this; simpa using ‹¬s.lock u = true›
  case late now =>
    split at e <;> try contradiction
    cases e
    have := mx_free (b := true) h (np (by assumption)) (l := s.slp.takeWhile (lateAt s now)) fun t m => by
      have := (hs t).1 ((List.takeWhile_sublist _).mem m)
      cases c : s.lock t with
      | false => rfl
      | true => rw [m5 t c] at this; cases this
    exact ⟨this.own, this.held, this.lock, this.self, this.timed, this.gone, this.pend⟩
  case new t p =>
    split at e <;> try contradiction
    split at e <;> try contradiction
    rename_i c
    cases e
    refine mv h rfl rfl rfl (np (by assumption)) m5 fun u => ?_
    by_cases c' : u = t
    · subst c'; right; refine ⟨not_locked h fun q e => ?_, by simp [upd], by simp [upd]⟩; rcases c.1 with c | c <;> rw [c] at e <;> cases e
    · left; simp [upd, c']
  case sleep | kick =>
    repeat' split at e
    all_goals try contradiction
    all_goals rename_i t heq r
    all_goals
      cases heq
      cases e
      refine mv h rfl rfl rfl (np (by assumption)) ?_ fun u => ?_
      · intro u c
        have : u ≠ t := by intro e; subst e; rw [nl u r] at c; cases c
        simp [stop, setSleep, upd, this, m5 u c]
      · by_cases c' : u = t
        · subst c'; right; refine ⟨nl u r, by simp [stop, setSleep, upd], ?_⟩; simp [stop, setSleep, upd] <;> assumption
        · left; simp [stop, setSleep, upd, c']
  case exit | give =>
    repeat' split at e
    all_goals try contradiction
    all_goals rename_i t heq r _
    all_goals
      cases heq
      cases e
      refine mv h rfl rfl rfl (np (by assumption)) ?_ fun u => ?_
      · intro u c
        have : u ≠ t := by intro e; subst e; rw [nl u r] at c; cases c
        simp [stop, setSleep, upd, this, m5 u c]
      · by_cases c' : u = t
        · subst c'; right; refine ⟨nl u r, by simp [stop, setSleep, upd], ?_⟩; simp [stop, setSleep, upd] <;> assumption
        · left; simp [stop, setSleep, upd, c']
  case pick now r =>
    repeat' split at e
    all_goals try contradiction
    · cases e; exact ⟨m1, m2, m3, m4, m5, m6, m7⟩
    · rename_i t heq c
      cases e
      obtain ⟨p, m⟩ := π.waits c.2.2
      refine mv h rfl rfl rfl (np (by assumption)) m5 fun u => ?_
      by_cases c' : u = t
      · subst c'; right; refine ⟨not_locked h fun q e => ?_, by simp [upd], by simp [upd]⟩; rw [((i.ready u p).1 m).1] at e; cases e
      · left; simp [upd, c']
  case take m =>
    repeat' split at e
    all_goals try contradiction
    rename_i t heq r c
    cases heq
    cases e
    have free : ∀ v q, s.pl v = .blocked q → q ≠ m := by
      intro v q a b; subst b; have := (hw v q).2 a; rw [c.2] at this; cases this
    constructor <;> dsimp only
    case lock =>
      intro v; rw [m3 v]
      constructor <;> rintro ⟨q, u, a, b, d⟩ <;> refine ⟨q, u, a, ?_, d⟩ <;> simpa [upd, free v q a] using b
    case self => intro v q a; simpa [upd, free v q a] using m4 v q a
    all_goals grind [upd]
  case base | hog =>
    repeat' split at e
    all_goals try contradiction
    all_goals (cases e; exact mx_chain ⟨m1, m2, m3, m4, m5, m6, m7⟩)
  case wait m =>
    repeat' split at e
    all_goals try contradiction
    rename_i t heq r _ u hu ne
    cases heq
    cases e
    exact mx_chain (mx_wait i h (np (by assumption)) r hu ne)
  case block q d =>
    repeat' split at e
    all_goals try contradiction
    rename_i t heq r c
    cases heq
    cases e
    refine mv h (by cases d <;> rfl) (by cases d <;> rfl) (by cases d <;> rfl) (by cases d <;> exact np (by assumption)) ?_ fun u => ?_
    · intro u c
      have : u ≠ t := by intro e; subst e; rw [nl u r] at c; cases c
      cases d <;> simp [stop, setSleep, upd, this, m5 u c]
    · by_cases c' : u = t
      · subst c'; right; cases d <;> refine ⟨nl u r, ?_, ?_⟩ <;> simp_all [stop, setSleep, upd]
      · left; cases d <;> simp [stop, setSleep, upd, c']
  case unlock m =>
    split at e <;> try contradiction
    split at e <;> try contradiction
    rename_i t heq r
    cases heq
    split at e <;> try contradiction
    rename_i own
    have own : s.owner m = some t := by simpa using own
    split at e
    · cases e; exact ⟨m1, m2, m3, m4, m5, m6, m7⟩
    · split at e <;> cases e
      · next hm =>
        have free : ∀ v q, s.pl v = .blocked q → q ≠ m := by
          intro v q a b; subst b; have := (hw v q).2 a; rw [hm] at this; cases this
        exact mx_settle (mx_drop h own free)
      · next u _ hm =>
        have hu : s.pl u = .blocked m := (hw u m).1 (by rw [hm]; simp)
        have ut : u ≠ t := by intro c; subst c; rw [(hr u).1 r] at hu; cases hu
        constructor <;> dsimp only [free]
        case lock =>
          intro v
          by_cases c : v = u
          · subst c; simp [upd]
          · simp only [upd, c, ite_false, List.mem_singleton]; rw [m3 v]
            constructor <;> rintro ⟨q, w, a, b, d⟩
            · by_cases x : q = m
              · exact ⟨q, u, a, by simp [x], Ne.symm c⟩
              · exact ⟨q, w, a, by simpa [x] using b, d⟩
            · by_cases x : q = m
              · subst x; exact ⟨q, t, a, own, by intro y; subst y; rw [(hr t).1 r] at a; cases a⟩
              · exact ⟨q, w, a, by simpa [x] using b, d⟩
        case self =>
          intro v q a
          by_cases c : v = u
          · subst c; simp at a
          · simp only [c, ite_false, List.mem_singleton] at a
            by_cases x : q = m
            · simp [upd, x, Ne.symm c]
            · simpa [upd, x] using m4 v q a
        case own =>
          intro m' v
          have := m1 m' v; have := m1 m v
          by_cases c : v = u <;> by_cases x : m' = m <;> simp [upd, c, x, ut] <;> grind
        case held =>
          intro v
          have a := m2 v
          have : m ∉ s.held u := by intro c; have := (m1 m u).2 c; rw [own] at this; cases this; exact ut rfl
          by_cases c : v = u
          · subst c; simp only [upd, ite_true]; exact List.nodup_cons.2 ⟨this, a⟩
          · by_cases y : v = t
            · subst y; simp only [upd, c, ite_false, ite_true]; exact a.filter _
            · simpa [upd, c, y] using a
        case timed =>
          intro v a
          by_cases c : v = u
          · subst c; simp
          · simp only [upd, c, ite_false, List.mem_singleton] at a ⊢; exact m5 v a
        case gone =>
          intro v a
          by_cases c : v = u
          · subst c; simp at a
          · simp only [c, ite_false, List.mem_singleton] at a
            have y : v ≠ t := by intro y; subst y; rw [(hr v).1 r] at a; rcases a with a | a <;> cases a
            simpa [upd, c, y] using m6 v a
        case pend => simp

/-! 優先度 -/

theorem due_congr {s s' t} (b : s'.base t = s.base t) (g : s'.hog t = s.hog t) (l : s'.held t = s.held t)
    (w : ∀ m ∈ s.held t, s'.wait m = s.wait m) (p : ∀ m ∈ s.held t, ∀ u ∈ s.wait m, s'.prio u = s.prio u) : due s' t = due s t := by
  unfold due
  rw [b, g, l]
  split
  · rfl
  · have e : (s.held t).flatMap s'.wait = (s.held t).flatMap s.wait := by
      rw [List.flatMap_def, List.flatMap_def, List.map_congr_left w]
    rw [e]
    have key : ∀ (l : List Nat) (b : Nat), (∀ u ∈ l, s'.prio u = s.prio u) →
        l.foldl (fun p u => max p (s'.prio u)) b = l.foldl (fun p u => max p (s.prio u)) b := by
      intro l; induction l with
      | nil => exact fun _ _ => rfl
      | cons u l ih => intro b h; simp only [List.foldl_cons]; rw [h u (by simp)]; exact ih _ fun v m => h v (by simp [m])
    exact key _ _ (by simp only [List.mem_flatMap]; rintro u ⟨m, a, c⟩; exact p m a u c)

/-- t の優先度を変えて影響を受けるのは、t の待つミューテックスの持ち主だけ -/
theorem due_setPrio {s t p v} (i : Inv s) (h : Mx s) (n : lends s t ≠ some v) : due (setPrio s t p) v = due s v := by
  apply due_congr <;> simp only [setPrio] <;> try grind
  intro m a u c
  have : u ≠ t := by
    intro e; subst e
    exact n (by unfold lends; rw [(i.wait u m).1 c]; exact (h.own m v).2 a)
  simp [upd, this]

theorem chain_deep {n s t} : (chain n s t).deep = false → s.deep = false := by
  induction n generalizing s t with
  | zero => simp [chain]
  | succ n ih =>
    unfold chain
    split
    · exact id
    · dsimp only
      split
      · exact fun h => ih (s := setPrio s t (due s t)) h
      · exact id

/-- t と l の者のほかが正しければ、t から伝えた後は l の者のほかが正しい -/
theorem chain_right {n s t} {l : List Nat} (i : Inv s) (h : Mx s) (d : (chain n s t).deep = false)
    (r : ∀ v, v ≠ t → v ∉ l → s.prio v = due s v) : ∀ v, v ∉ l → (chain n s t).prio v = due (chain n s t) v := by
  induction n generalizing s t with
  | zero => simp [chain] at d
  | succ n ih =>
    unfold chain at d ⊢
    split at d
    · next e => simp only [e, ite_true]; intro v hv; by_cases c : v = t <;> grind
    · next e =>
      simp only [e, ite_false]
      have i' := inv_setPrio (t := t) i (due_level (t := t) i)
      have h' := mx_setPrio (t := t) (p := due s t) h
      have no : lends s t ≠ some t := by unfold lends; have := h.self t; split <;> grind
      have le : lends (setPrio s t (due s t)) t = lends s t := rfl
      have step : ∀ v, lends s t ≠ some v → v ∉ l → (setPrio s t (due s t)).prio v = due (setPrio s t (due s t)) v := by
        intro v nv hv
        rw [due_setPrio i h nv]
        by_cases c : v = t
        · subst c; simp [setPrio, upd]
        · simp only [setPrio, upd, c, ite_false]; exact r v c hv
      dsimp only at d ⊢
      split at d
      · next u hu => exact ih i' h' d fun v hv => step v (by rw [← le, hu]; simp; exact fun e => hv e.symm)
      · next hu => exact fun v => step v (by rw [← le, hu]; simp)

theorem fold_right {l s} (i : Inv s) (h : Mx s) (d : (List.foldl (chain far) s l).deep = false)
    (r : ∀ v, v ∉ l → s.prio v = due s v) : ∀ v, (List.foldl (chain far) s l).prio v = due (List.foldl (chain far) s l) v := by
  induction l generalizing s with
  | nil => exact fun v => r v (by simp)
  | cons u l ih =>
    simp only [List.foldl_cons] at d ⊢
    have d1 : (chain far s u).deep = false := by
      have : ∀ (l : List Nat) s, (List.foldl (chain far) s l).deep = false → s.deep = false := by
        intro l; induction l with
        | nil => exact fun _ h => h
        | cons u l ih => exact fun s h => chain_deep (ih _ h)
      exact this _ _ d
    exact ih (inv_chain i) (mx_chain h) d (chain_right i h d1 fun v a b => r v (by simp [a, b]))

def Right (s : State) : Prop := s.deep = false → ∀ v, v ∉ s.pend → s.prio v = due s v

theorem right_init {p} : Right (init p) := by
  intro _ v _; simp [init, due]

/-- 優先度に関わるものが変わらない操作 -/
theorem right_same {s s'} (r : Right s) (d : s'.deep = s.deep) (g : s'.pend = s.pend) (p : s'.prio = s.prio) (b : s'.base = s.base)
    (o : s'.hog = s.hog) (l : s'.held = s.held) (w : ∀ t, ∀ m ∈ s.held t, s'.wait m = s.wait m) : Right s' := by
  intro d' v hv
  rw [p, r (by rw [← d]; exact d') v (by rw [← g]; exact hv)]
  exact (due_congr (by rw [b]) (by rw [o]) (by rw [l]) (w v) (by rw [p]; intros; rfl)).symm

theorem right_settle {s} (i : Inv s) (h : Mx { s with pend := [] }) (r : Right s) : Right (settle s) := by
  unfold settle
  split
  · intro d v _
    have d0 : s.deep = false := by
      have : ∀ (l : List Nat) s, (List.foldl (chain far) s l).deep = false → s.deep = false := by
        intro l; induction l with
        | nil => exact fun _ h => h
        | cons u l ih => exact fun s h => chain_deep (ih _ h)
      exact this _ { s with pend := [] } d
    refine fold_right (s := { s with pend := [] }) ?_ h d (fun v hv => r d0 v hv) v
    obtain ⟨h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, hb, h13⟩ := i
    exact ⟨h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, hb, h13⟩
  · exact r

/-- 1 人の優先度に関わるものだけが変わり、その者から伝える操作 -/
theorem right_chain {s t} (i : Inv s) (h : Mx s) (r : s.deep = false → ∀ v, v ≠ t → s.prio v = due s v) :
    Right (chain far s t) := by
  intro d v _
  exact chain_right (l := []) i h d (fun v hv _ => r (chain_deep d) v hv) v (by simp)

/-- 誰も持っていない待ち行列は、優先度に関わらない -/
theorem owned_ne {s t m q} (h : Mx s) (a : m ∈ s.held t) (o : s.owner q = none) : m ≠ q := by
  intro c; subst c; rw [(h.own m t).2 a] at o; cases o

theorem right_free {s l b} (i : Inv s) (h : Mx s) (r : Right s) (p : ∀ t ∈ l, s.lock t = false) : Right (free s l b) := by
  refine right_same r rfl rfl rfl rfl rfl rfl fun t m a => ?_
  simp only [free]
  refine List.filter_eq_self.2 fun u c => ?_
  have pu := (i.wait u m).1 c
  have : s.lock u = true := (h.lock u).2 ⟨m, t, pu, (h.own m t).2 a, by intro e; subst e; exact h.self t m pu ((h.own m t).2 a)⟩
  simp; intro d; rw [p u d] at this; cases this

/-- 操作のたびに、全員の優先度は正しい -/
theorem right_step {s s' a} (i : Inv s) (h : Mx s) (r : Right s) (e : step π s a = some s') : Right s' := by
  have np : ¬(s.owe ≠ [] ∨ s.said ≠ []) → s.pend = [] := by have := h.pend; grind
  cases a <;> simp only [step] at e
  case ready t since tmo =>
    split at e <;> try contradiction
    split at e <;> try contradiction
    rename_i u rest ho c
    obtain ⟨c, _⟩ := c
    subst c
    cases e
    have pt : s.pl t = .owe := (i.owe t).1 (by rw [ho]; simp)
    have nl := not_locked h fun q e => by rw [pt] at e; cases e
    apply right_settle
    · obtain ⟨h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, hb, h13⟩ := i
      constructor <;> simp only [wakeAt] at * <;> grind [upd]
    · refine mx_move h rfl rfl rfl rfl h.timed fun u => ?_
      by_cases c : u = t
      · subst c; right; exact ⟨nl, by simp [upd], by simp [upd]⟩
      · left; simp [upd, c]
    · exact right_same r rfl rfl rfl rfl rfl rfl fun _ _ _ => rfl
  case prio | arm | fired | stay | ask | again | busy | exit | give | kick | pick =>
    repeat' split at e
    all_goals first | contradiction | (cases e; exact right_same r rfl rfl rfl rfl rfl rfl fun _ _ _ => rfl)
  case sleep d =>
    repeat' split at e
    all_goals first | contradiction | (cases e; exact right_same r rfl rfl rfl rfl rfl rfl fun _ _ _ => rfl)
  case one q | all q =>
    split at e <;> try contradiction
    split at e <;> try contradiction
    cases e
    refine right_free i h r fun t m => not_locked h fun q' e => ?_
    have : t ∈ s.wait q := by first | exact m | exact List.mem_of_mem_take m
    rw [(i.wait t q).1 this] at e; cases e; assumption
  case abort t =>
    split at e <;> try contradiction
    split at e <;> try contradiction
    split at e <;> try contradiction
    all_goals cases e; refine right_free i h r fun u m => ?_
    all_goals (have : u = t := by simpa using m); subst this; simpa using ‹¬s.lock u = true›
  case late now =>
    split at e <;> try contradiction
    cases e
    refine right_same (right_free (b := true) (l := s.slp.takeWhile (lateAt s now)) i h r fun t m => ?_) rfl rfl rfl rfl rfl rfl fun _ _ _ => rfl
    have := (i.slp t).1 ((List.takeWhile_sublist _).mem m)
    cases c : s.lock t with
    | false => rfl
    | true => rw [h.timed t c] at this; cases this
  case new t p =>
    split at e <;> try contradiction
    split at e <;> try contradiction
    rename_i c
    cases e
    intro d v hv
    have ht := h.gone t c.1
    by_cases x : v = t
    · subst x; simp [due, upd, ht]
    · have := r d v hv
      simp only [upd, x, ite_false]; rw [this]
      symm
      refine due_congr (by simp [upd, x]) (by simp [upd, x]) rfl (fun _ _ => rfl) fun m _ u a => ?_
      have : u ≠ t := by intro y; subst y; have := (i.wait u m).1 a; rcases c.1 with c | c <;> rw [c] at this <;> cases this
      simp [upd, this]
  case take m =>
    repeat' split at e
    all_goals try contradiction
    rename_i t heq _ c
    cases heq
    cases e
    intro d v hv
    show s.prio v = _
    rw [r d v hv]
    unfold due
    by_cases x : v = t
    · subst x; simp [upd, c.2]
    · simp [upd, x]
  case base t p =>
    repeat' split at e
    all_goals try contradiction
    cases e
    have pn := np (by assumption)
    refine right_chain ?_ ⟨h.own, h.held, h.lock, h.self, h.timed, h.gone, h.pend⟩ fun d v hv => ?_
    · obtain ⟨h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, hb, h13⟩ := i
      exact ⟨h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, by simp only [upd]; grind, h13⟩
    · show s.prio v = _
      rw [r d v (by simp [pn])]; symm; exact due_congr (by simp [upd, hv]) rfl rfl (fun _ _ => rfl) fun _ _ _ _ => rfl
  case hog on =>
    repeat' split at e
    all_goals try contradiction
    cases e
    have pn := np (by assumption)
    refine right_chain ?_ ⟨h.own, h.held, h.lock, h.self, h.timed, h.gone, h.pend⟩ fun d v hv => ?_
    · obtain ⟨h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, hb, h13⟩ := i
      exact ⟨h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, hb, h13⟩
    · show s.prio v = _
      rw [r d v (by simp [pn])]; symm; exact due_congr rfl (by simp [upd, hv]) rfl (fun _ _ => rfl) fun _ _ _ _ => rfl
  case wait m =>
    have pn : s.pend = [] := by split at e <;> first | contradiction | exact np (by assumption)
    have e0 := e
    repeat' split at e
    all_goals try contradiction
    rename_i t heq hr _ u hu ne
    cases heq
    cases e
    refine right_chain ?_ ?_ fun d v hv => ?_
    · obtain ⟨h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, hb, h13⟩ := i
      constructor <;> simp only [stop, wakeAt] at * <;> grind [upd]
    · exact mx_wait i h pn hr hu ne
    · show s.prio v = _
      rw [r d v (by simp [pn])]
      symm
      refine due_congr rfl rfl rfl (fun q a => ?_) fun _ _ _ _ => rfl
      have : q ≠ m := by intro c; subst c; rw [(h.own q v).2 a] at hu; cases hu; exact hv rfl
      simp [stop, upd, this]
  case block q d =>
    repeat' split at e
    all_goals try contradiction
    rename_i t heq _ o
    cases heq
    cases e
    cases d
    all_goals
      apply right_same r
      all_goals first | rfl | (intro t m a; simp [stop, setSleep, upd, owned_ne h a (by assumption)])
  case unlock m =>
    split at e <;> try contradiction
    have pn := np (by assumption)
    split at e <;> try contradiction
    rename_i t heq hr
    cases heq
    split at e <;> try contradiction
    rename_i own
    have own : s.owner m = some t := by simpa using own
    split at e
    · cases e; exact right_same r rfl rfl rfl rfl rfl rfl fun _ _ _ => rfl
    · split at e <;> cases e
      · next hm =>
        have free : ∀ v q, s.pl v = .blocked q → q ≠ m := by
          intro v q a b; subst b; have := (i.wait v q).2 a; rw [hm] at this; cases this
        apply right_settle
        · obtain ⟨h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, hb, h13⟩ := i
          exact ⟨h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, hb, h13⟩
        · exact mx_drop h own free
        · intro d v hv
          show s.prio v = _
          rw [r d v (by simp [pn])]
          symm
          exact due_congr rfl rfl (by simp [upd, show v ≠ t by simpa using hv]) (fun _ _ => rfl) fun _ _ _ _ => rfl
      · next u _ hm =>
        intro d v hv
        simp only [List.mem_cons, not_or, List.not_mem_nil, not_false_eq_true, and_true] at hv
        show s.prio v = _
        rw [r d v (by simp [pn])]
        symm
        refine due_congr rfl rfl (by simp [upd, hv.1, hv.2]) (fun q a => ?_) fun _ _ _ _ => rfl
        have hu := (i.wait u m).1 (by rw [hm]; simp)
        have : u ∉ s.wait q := by
          intro c; have c := (i.wait u q).1 c; rw [hu] at c; cases c
          rw [(h.own m v).2 a] at own; cases own; exact hv.2 rfl
        simp only [free]
        exact List.filter_eq_self.2 fun w c => by simp; intro x; subst x; exact this c

/-- どんな順番でも: 継承を打ち切ったことがなければ、全員の優先度が正しい -/
theorem reach_right {p s} (hp : p < levels) (r : Reach π p s) : Inv s ∧ Mx s ∧ Right s := by
  induction r with
  | init => exact ⟨inv_init hp, mx_init, right_init⟩
  | step _ e ih => exact ⟨inv_step ih.1 e, mx_step ih.1 ih.2.1 e, right_step ih.1 ih.2.1 ih.2.2 e⟩

/-- ミューテックスを待つ者には、いつも他の持ち主がいる -/
theorem no_orphan {p s t} (hp : p < levels) (r : Reach π p s) (l : s.lock t = true) :
    ∃ m u, s.pl t = .blocked m ∧ s.owner m = some u ∧ u ≠ t := ((reach_right hp r).2.1.lock t).1 l

/-- 手放されたミューテックスは、待つ者の先頭のものになる -/
theorem unlock_hands {s s' m u l} (w : s.wait m = u :: l) (d : s.depth m = 1) (e : step π s (.unlock m) = some s') :
    s'.owner m = some u ∧ s'.owe = [u] := by
  simp only [step] at e
  repeat' split at e
  all_goals first | contradiction | (exfalso; omega) | skip
  all_goals (rename_i hm; simp_all)
  all_goals (first | (cases e; simp [free, upd]) | (subst e; simp [free, upd]))

end Sched
