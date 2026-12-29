import Sched
/-!
仕様そのものの性質:
* 生きているスレッドはちょうど 1 つの場所にいて、列と食い違わない (`inv`)
* 実行待ちがいれば必ず誰かが選ばれる (`pick_idle`)。選ばれるのは最も高い列か、16 ms 以上待った者 (`pick_who`)
* 16 ms 以上待った列の先頭より新しい者は選ばれない (`pick_fair`)
* 期限の来た者は残らず起こされ、来ていない者は起こされない (`late_all`)。起こされた者を忘れて先へは進めない (`owed`)
-/
namespace Sched
variable {π : Policy}

structure Inv (s : State) : Prop where
  run : ∀ t, s.run = some t ↔ s.pl t = .run
  ready : ∀ t p, t ∈ s.ready p ↔ s.pl t = .ready ∧ s.prio t = p
  wait : ∀ t q, t ∈ s.wait q ↔ s.pl t = .blocked q
  slp : ∀ t, t ∈ s.slp ↔ (s.wake t).isSome
  timed : ∀ t, (s.wake t).isSome → s.pl t = .sleeping ∨ ∃ q, s.pl t = .blocked q
  sleeping : ∀ t, s.pl t = .sleeping → (s.wake t).isSome
  owe : ∀ t, t ∈ s.owe ↔ s.pl t = .owe
  nready : ∀ p, (s.ready p).Nodup
  nwait : ∀ q, (s.wait q).Nodup
  nslp : s.slp.Nodup
  nowe : s.owe.Nodup
  level : ∀ t, s.prio t < levels
  blevel : ∀ t, s.base t < levels
  sorted : s.slp.Pairwise fun a b => wakeAt s a ≤ wakeAt s b

theorem inv_init {p} (h : p < levels) : Inv (init p) := by
  have pl : ∀ t, (init p).pl t = if t = 0 then .run else .none := fun _ => rfl
  constructor <;> (try simp only [pl]) <;> simp only [init] <;> first | grind | simp

theorem mem_ins {f t u l} : u ∈ ins f t l ↔ u = t ∨ u ∈ l := by
  induction l <;> grind [ins]
theorem nodup_ins {f t l} (h : t ∉ l) (n : l.Nodup) : (ins f t l).Nodup := by
  induction l <;> grind [ins, mem_ins]
theorem sorted_ins {f : Nat → Nat} {t l} (h : l.Pairwise fun a b => f a ≤ f b) : (ins f t l).Pairwise fun a b => f a ≤ f b := by
  induction l with
  | nil => simp [ins]
  | cons o l ih =>
    have ⟨h1, h2⟩ := List.pairwise_cons.1 h
    unfold ins
    split
    · refine List.pairwise_cons.2 ⟨fun u m => ?_, h⟩
      rcases List.mem_cons.1 m with e | m
      · subst e; omega
      · have := h1 u m; omega
    · refine List.pairwise_cons.2 ⟨fun u m => ?_, ih h2⟩
      rcases mem_ins.1 m with e | m
      · subst e; omega
      · exact h1 u m

theorem inv_free {s l late} (h : Inv s) (n : l.Nodup) (w : ∀ t ∈ l, s.pl t = .sleeping ∨ ∃ q, s.pl t = .blocked q)
    (o : s.owe = []) : Inv (free s l late) := by
  have hs := h.sorted
  obtain ⟨h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, hb, h13⟩ := h
  have sort' : (s.slp.filter (· ∉ l)).Pairwise fun a b => wakeAt (free s l late) a ≤ wakeAt (free s l late) b := by
    refine (hs.filter _).imp_of_mem ?_
    simp only [free, wakeAt]; grind
  exact ⟨by simp only [free]; grind, by simp only [free]; grind, by simp only [free]; grind, by simp only [free]; grind,
    by simp only [free]; grind, by simp only [free]; grind, by simp only [free]; grind, h8, fun q => (h9 q).filter _, h10.filter _, n, h12, hb, sort'⟩

theorem inv_sleep {s t d} (h : Inv s) (f : s.wake t = none) (w : s.pl t = .sleeping ∨ ∃ q, s.pl t = .blocked q) :
    Inv (setSleep s t (some d)) := by
  have hs := h.sorted
  obtain ⟨h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, hb, h13⟩ := h
  have nt : t ∉ s.slp := by grind
  constructor <;> simp only [setSleep, wakeAt] at *
  case nslp => exact nodup_ins nt h10
  case sorted => refine sorted_ins (hs.imp_of_mem ?_); grind [upd]
  all_goals grind [upd, mem_ins]

theorem late_mem {s now t} (h : Inv s) :
    t ∈ s.slp.takeWhile (lateAt s now) ↔ ∃ w, s.wake t = some w ∧ w ≤ now := by
  have key : ∀ l : List Nat, (l.Pairwise fun a b => wakeAt s a ≤ wakeAt s b) →
      (t ∈ l.takeWhile (lateAt s now) ↔ t ∈ l ∧ wakeAt s t ≤ now) := by
    intro l
    induction l with
    | nil => simp
    | cons o l ih =>
      intro h
      have ⟨h1, h2⟩ := List.pairwise_cons.1 h
      have := ih h2
      by_cases c : wakeAt s o ≤ now
      · simp only [List.takeWhile_cons, lateAt, c, decide_true, ite_true, List.mem_cons]
        rw [this]
        constructor
        · rintro (e | ⟨m, w⟩)
          · subst e; exact ⟨.inl rfl, c⟩
          · exact ⟨.inr m, w⟩
        · rintro ⟨e | m, w⟩
          · exact .inl e
          · exact .inr ⟨m, w⟩
      · simp only [List.takeWhile_cons, lateAt, c, decide_false, List.mem_cons]
        constructor
        · simp
        · rintro ⟨e | m, w⟩
          · subst e; omega
          · have := h1 t m; omega
  rw [key _ h.sorted, h.slp]
  unfold wakeAt; cases s.wake t <;> simp

theorem due_level {s t} (h : Inv s) : due s t < levels := by
  have key : ∀ (l : List Nat) (b : Nat), b < levels → l.foldl (fun p u => max p (s.prio u)) b < levels := by
    intro l; induction l with
    | nil => exact fun _ h => h
    | cons u l ih => intro b hb; exact ih _ (by have := h.level u; show max b (s.prio u) < levels; omega)
  unfold due; split
  · decide
  · exact key _ _ (h.blevel t)

theorem inv_setPrio {s t p} (h : Inv s) (hp : p < levels) : Inv (setPrio s t p) := by
  obtain ⟨h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, hb, h13⟩ := h
  constructor <;> simp only [setPrio, wakeAt] at * <;> grind [upd]

theorem inv_chain {n s t} (h : Inv s) : Inv (chain n s t) := by
  induction n generalizing s t with
  | zero =>
    obtain ⟨h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, hb, h13⟩ := h
    exact ⟨h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, hb, h13⟩
  | succ n ih =>
    unfold chain
    split
    · exact h
    · have := inv_setPrio (t := t) h (due_level (t := t) h)
      dsimp only
      split
      · exact ih this
      · exact this

theorem inv_settle {s} (h : Inv s) : Inv (settle s) := by
  unfold settle
  split
  · have : ∀ (l : List Nat) s, Inv s → Inv (l.foldl (chain far) s) := by
      intro l; induction l with
      | nil => exact fun _ h => h
      | cons u l ih => exact fun s h => ih _ (inv_chain h)
    apply this
    obtain ⟨h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, hb, h13⟩ := h
    exact ⟨h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, hb, h13⟩
  · exact h

/-- 誰の居場所も優先度も持ち物も変えない操作 -/
def same : Action → Bool
  | .prio .. | .arm _ | .fired | .stay _ | .ask .. | .again _ | .busy _ => true
  | _ => false

theorem step_same {s s' a} (e : step π s a = some s') (b : same a = true) :
    ∃ armed said depth, s' = { s with armed, said, depth } := by
  cases a <;> try cases b
  all_goals simp only [step] at e
  all_goals repeat' split at e
  all_goals first | contradiction | (cases e; exact ⟨_, _, _, rfl⟩)

/-- 起こされた t が列に入ったところ -/
theorem inv_ready {s t since rest} (h : Inv s) (o : s.owe = t :: rest) :
    Inv { s with owe := rest, pl := upd s.pl t .ready, since := upd s.since t since,
                 ready := upd s.ready (s.prio t) (s.ready (s.prio t) ++ [t]) } := by
  obtain ⟨h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, hb, h13⟩ := h
  constructor <;> simp only [wakeAt] at * <;> grind [upd]

/-- 走っている t が q の待ち行列に並んだところ -/
theorem inv_wait {s t q tmo lock} (h : Inv s) (r : s.run = some t) :
    Inv { stop s t (.blocked q) with wait := upd s.wait q (s.wait q ++ [t]), tmo, lock } := by
  obtain ⟨h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, hb, h13⟩ := h
  constructor <;> simp only [stop, wakeAt] at * <;> grind [upd]

/-- 走っている t が終わるか、譲ったところ -/
theorem inv_leave {s t p owe} (h : Inv s) (r : s.run = some t) (o : s.owe = []) (c : p = .dead ∧ owe = [] ∨ p = .owe ∧ owe = [t]) :
    Inv { stop s t p with owe } := by
  obtain ⟨h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, hb, h13⟩ := h
  rcases c with ⟨rfl, rfl⟩ | ⟨rfl, rfl⟩ <;> constructor <;> simp only [stop, wakeAt] at * <;> grind [upd]

theorem inv_step {s s' a} (h : Inv s) (e : step π s a = some s') : Inv s' := by
  have h' := h
  obtain ⟨h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, hb, h13⟩ := h'
  by_cases b : same a = true
  · obtain ⟨_, _, _, rfl⟩ := step_same e b
    exact ⟨h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, hb, h13⟩
  cases a with
  | prio | arm | fired | stay | ask | again | busy => exact absurd rfl b
  | ready t since tmo =>
    simp only [step] at e
    split at e <;> try contradiction
    split at e <;> try contradiction
    rename_i o c
    cases e
    exact inv_settle (inv_ready h (c.1 ▸ o))
  | one q =>
    simp only [step] at e
    split at e <;> try contradiction
    split at e <;> try contradiction
    cases e
    exact inv_free h ((h9 q).sublist (List.take_sublist ..)) (fun t m => .inr ⟨q, (h3 t q).1 (List.mem_of_mem_take m)⟩) (by grind)
  | all q =>
    simp only [step] at e
    split at e <;> try contradiction
    split at e <;> try contradiction
    cases e
    exact inv_free h (h9 q) (fun t m => .inr ⟨q, (h3 t q).1 m⟩) (by grind)
  | abort t =>
    simp only [step] at e
    split at e <;> try contradiction
    split at e <;> try contradiction
    split at e <;> try contradiction
    all_goals
      cases e
      exact inv_free h (by simp) (by grind) (by grind)
  | late now =>
    simp only [step] at e
    split at e <;> try contradiction
    cases e
    have := inv_free (late := true) h (h10.sublist (List.takeWhile_sublist (lateAt s now)))
      (fun t m => h5 t ((h4 t).1 ((List.takeWhile_sublist _).mem m))) (by grind)
    obtain ⟨k1, k2, k3, k4, k5, k6, k7, k8, k9, k10, k11, k12, kb, k13⟩ := this
    exact ⟨k1, k2, k3, k4, k5, k6, k7, k8, k9, k10, k11, k12, kb, k13⟩
  | block q d =>
    simp only [step] at e
    split at e <;> try contradiction
    split at e <;> try contradiction
    rename_i heq _
    cases heq
    rename_i t ht
    split at e <;> try contradiction
    cases e
    have base := inv_wait (q := q) (tmo := upd s.tmo t false) (lock := s.lock) h ht
    cases d with
    | none => exact base
    | some d =>
      have w : s.wake t = none := by
        have := (h1 t).1 ht; have := h5 t
        cases hw : s.wake t <;> grind
      exact inv_sleep base w (.inr ⟨q, by simp [stop, upd]⟩)
  | sleep d =>
    simp only [step] at e
    split at e <;> try contradiction
    split at e <;> try contradiction
    rename_i t heq ht
    cases heq
    cases e
    have := h.sorted
    have nt : t ∉ s.slp := by grind
    constructor <;> simp only [stop, setSleep, wakeAt] at *
    case nslp => exact nodup_ins nt h10
    case sorted => refine sorted_ins (this.imp_of_mem ?_); grind [upd]
    all_goals grind [upd, mem_ins]
  | pick now r =>
    simp only [step] at e
    split at e <;> try contradiction
    split at e <;> try contradiction
    rename_i heq hr
    cases heq
    split at e <;> try contradiction
    rename_i c
    split at e <;> cases e
    · exact ⟨h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, hb, h13⟩
    · obtain ⟨p, m⟩ := π.waits c.2.2
      constructor <;> simp only [wakeAt] at * <;> grind [upd]
  | new t p =>
    simp only [step] at e
    split at e <;> try contradiction
    split at e <;> try contradiction
    cases e
    constructor <;> simp only [wakeAt] at * <;> grind [upd]
  | exit | give now | kick =>
    simp only [step] at e
    split at e <;> try contradiction
    rename_i np
    have o : s.owe = [] := by grind
    split at e <;> try contradiction
    all_goals try split at e <;> try contradiction
    all_goals
      cases e
      first
        | exact inv_leave h (by assumption) o (.inr ⟨rfl, rfl⟩)
        | exact inv_leave (owe := s.owe) h (by assumption) o (.inl ⟨rfl, o⟩)
  | base t p =>
    simp only [step] at e
    split at e <;> try contradiction
    split at e <;> try contradiction
    cases e
    exact inv_chain ⟨h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, by simp only [upd]; grind, h13⟩
  | hog on =>
    simp only [step] at e
    split at e <;> try contradiction
    split at e <;> try contradiction
    cases e
    exact inv_chain ⟨h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, hb, h13⟩
  | wait m =>
    simp only [step] at e
    split at e <;> try contradiction
    split at e <;> try contradiction
    split at e <;> try contradiction
    split at e <;> try contradiction
    rename_i heq hr _ _ _ _
    cases heq
    cases e
    exact inv_chain (inv_wait h hr)
  | unlock m =>
    simp only [step] at e
    split at e <;> try contradiction
    split at e <;> try contradiction
    rename_i heq _
    cases heq
    split at e <;> try contradiction
    split at e
    · cases e; exact ⟨h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, hb, h13⟩
    · split at e <;> cases e
      · exact inv_settle ⟨h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, hb, h13⟩
      · next u l hw =>
        have := inv_free (late := false) (l := [u]) h (by simp) (fun t m => .inr ⟨_, (h3 t _).1 (by rw [hw]; grind)⟩) (by grind)
        obtain ⟨k1, k2, k3, k4, k5, k6, k7, k8, k9, k10, k11, k12, kb, k13⟩ := this
        exact ⟨k1, k2, k3, k4, k5, k6, k7, k8, k9, k10, k11, k12, kb, k13⟩
  | take m =>
    simp only [step] at e
    split at e <;> try contradiction
    split at e <;> try contradiction
    split at e <;> try contradiction
    · cases e
      exact ⟨h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, hb, h13⟩

theorem reach_inv {p s} (hp : p < levels) (r : Reach π p s) : Inv s := by
  induction r with
  | init => exact inv_init hp
  | step _ e ih => exact inv_step ih e

/-- 誰も選ばれないのは、実行待ちが 1 人もいないときだけ -/
theorem pick_idle {s s' now} (h : Inv s) (e : step π s (.pick now none) = some s') : ∀ t, s.pl t ≠ .ready := by
  have c : π.choose s now = none := by simp only [step] at e; grind
  intro t ht
  have := π.idle c (s.prio t) (h.level t)
  have := (h.ready t (s.prio t)).2 ⟨ht, rfl⟩
  grind

theorem pick_choose {s s' now t} (e : step π s (.pick now (some t)) = some s') : π.choose s now = some t := by
  simp only [step] at e; grind

/-- 期限の来た者は残らず起こされ、残りの期限はすべて先 -/
theorem late_all {s s' now} (h : Inv s) (e : step π s (.late now) = some s') :
    (∀ t w, s.wake t = some w → w ≤ now → s'.pl t = .owe) ∧ (∀ t w, s'.wake t = some w → now < w ∧ s.wake t = some w) := by
  have m := @late_mem s now
  simp only [step] at e
  split at e
  · cases e
  · cases e
    simp only [free]
    exact ⟨fun t w a b => by have := (m h (t := t)).2 ⟨w, a, b⟩; simp [this],
      fun t w a => by have := @m t h; grind⟩

/-- 待つ者がいれば、起こす合図は先頭に届く -/
theorem one_wakes {s s' q t l} (w : s.wait q = t :: l) (e : step π s (.one q) = some s') : s'.owe = [t] ∧ s'.pl t = .owe := by
  simp only [step] at e
  split at e
  · cases e
  · split at e
    · cases e; simp [free, w]
    · cases e

/-- 起こすと決まった者が列に入るまで、ほかの操作はできない (忘れると再生が止まる) -/
theorem owed {s s' a} (o : s.owe ≠ []) (e : step π s a = some s') :
    (∃ t since b, a = .ready t since b ∧ s.owe.head? = some t) ∨ (∃ d, a = .arm d) ∨ ∃ t p, a = .prio t p := by
  cases a <;> simp [step, o] at e ⊢ <;> grind

end Sched
