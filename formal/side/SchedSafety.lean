import Sched
/-!
仕様そのものの性質:
* 生きているスレッドはちょうど 1 つの場所にいて、列と食い違わない (`inv`)
* 実行待ちがいれば必ず誰かが選ばれる (`pick_idle`)。選ばれるのは最も高い列か、16 ms 以上待った者 (`pick_who`)
* 16 ms 以上待った列の先頭より新しい者は選ばれない (`pick_fair`)
* 期限の来た者は残らず起こされ、来ていない者は起こされない (`late_all`)。起こされた者を忘れて先へは進めない (`owed`)
-/
namespace Sched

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

theorem highest_some {s n p t} (h : highest s n = some (p, t)) :
    p < n ∧ (s.ready p).head? = some t ∧ ∀ r, p < r → r < n → s.ready r = [] := by
  induction n with
  | zero => simp [highest] at h
  | succ n ih =>
    unfold highest at h
    split at h
    · next hl => cases h; refine ⟨by omega, by simp [hl], ?_⟩; intros; omega
    · next hl => have := ih h; refine ⟨by omega, this.2.1, ?_⟩; intro r _ _; by_cases r = n <;> grind
theorem highest_none {s n} (h : highest s n = none) : ∀ p, p < n → s.ready p = [] := by
  induction n with
  | zero => intros; omega
  | succ n ih =>
    unfold highest at h
    split at h
    · simp at h
    · next hl => intro p _; by_cases p = n <;> grind

theorem front_mem {s p t} (h : front s p = some t) : t ∈ s.ready p ∧ s.hog t = false := by
  unfold front at h
  exact ⟨List.mem_of_find?_eq_some h, by simpa using List.find?_some h⟩

theorem oldest_from {s p b t} : ∀ {since}, oldest s p since b = some t → b = some t ∨ ∃ r, r < p ∧ front s r = some t := by
  induction p generalizing b with
  | zero => intro _ h; exact .inl h
  | succ p ih =>
    intro since h
    unfold oldest at h
    split at h
    · split at h
      · rcases ih h with e | ⟨r, _, _⟩
        · cases e; exact .inr ⟨p, by omega, by assumption⟩
        · exact .inr ⟨r, by omega, by assumption⟩
      · rcases ih h with e | ⟨r, _, _⟩
        · exact .inl e
        · exact .inr ⟨r, by omega, by assumption⟩
    · rcases ih h with e | ⟨r, _, _⟩
      · exact .inl e
      · exact .inr ⟨r, by omega, by assumption⟩

theorem oldest_none_from {s p t} : ∀ {since}, oldest s p since (some t) = none → False := by
  induction p generalizing t with
  | zero => simp [oldest]
  | succ p ih =>
    intro since h
    unfold oldest at h
    split at h
    · split at h <;> exact ih h
    · exact ih h

/-- 選ばれた者は、どの列の先頭よりも古い -/
theorem oldest_le {s p} : ∀ {since b}, (∀ t, b = some t → s.since t = since) →
    (∀ t, oldest s p since b = some t → s.since t ≤ since ∧ ∀ r u, r < p → front s r = some u → s.since t ≤ s.since u) ∧
    (oldest s p since b = none → ∀ r u, r < p → front s r = some u → since ≤ s.since u) := by
  induction p with
  | zero => intro since b hb; simp only [oldest]; grind
  | succ p ih =>
    intro since b hb
    have lt : ∀ r, r < p + 1 ↔ r < p ∨ r = p := by omega
    unfold oldest
    split
    · next t ht =>
      split
      · next lt' =>
        have ⟨a, c⟩ := ih (since := s.since t) (b := some t) (by simp)
        refine ⟨fun v hv => ⟨by have := (a v hv).1; omega, fun r u hr hu => ?_⟩, fun hv r u hr hu => ?_⟩
        · rcases (lt r).1 hr with hr | hr
          · exact (a v hv).2 r u hr hu
          · subst hr; rw [ht] at hu; cases hu; exact (a v hv).1
        · rcases (lt r).1 hr with hr | hr
          · exact (oldest_none_from hv).elim
          · exact (oldest_none_from hv).elim
      · have ⟨a, c⟩ := ih hb
        refine ⟨fun v hv => ⟨(a v hv).1, fun r u hr hu => ?_⟩, fun hv r u hr hu => ?_⟩
        · rcases (lt r).1 hr with hr | hr
          · exact (a v hv).2 r u hr hu
          · subst hr; rw [ht] at hu; cases hu; have := (a v hv).1; omega
        · rcases (lt r).1 hr with hr | hr
          · exact c hv r u hr hu
          · subst hr; rw [ht] at hu; cases hu; omega
    · next hn =>
      have ⟨a, c⟩ := ih hb
      refine ⟨fun v hv => ⟨(a v hv).1, fun r u hr hu => ?_⟩, fun hv r u hr hu => ?_⟩
      · rcases (lt r).1 hr with hr | hr
        · exact (a v hv).2 r u hr hu
        · subst hr; rw [hn] at hu; cases hu
      · rcases (lt r).1 hr with hr | hr
        · exact c hv r u hr hu
        · subst hr; rw [hn] at hu; cases hu

theorem overdue_some {s p since now t} (h : overdue s p since now = some t) :
    p ≠ realtime ∧ aged ≤ now - s.since t ∧ s.hog t = false ∧ ∃ r, r < p ∧ t ∈ s.ready r := by
  unfold overdue at h
  split at h
  · simp at h
  · simp only [Option.filter_eq_some_iff, decide_eq_true_eq] at h
    obtain ⟨ho, ha⟩ := h
    rcases oldest_from ho with e | ⟨r, hr, hf⟩
    · cases e
    · exact ⟨by assumption, ha, (front_mem hf).2, r, hr, (front_mem hf).1⟩

theorem choose_mem {s now t} (h : choose s now = some t) : ∃ p, t ∈ s.ready p := by
  unfold choose at h
  split at h
  · simp at h
  · next p u hu =>
    have hm := List.mem_of_mem_head? (highest_some hu).2.1
    cases ho : overdue s p (s.since u) now with
    | none => rw [ho] at h; cases h; exact ⟨p, hm⟩
    | some v => rw [ho] at h; cases h; obtain ⟨-, -, -, r, -, m⟩ := overdue_some ho; exact ⟨r, m⟩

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

theorem inv_step {s s' a} (h : Inv s) (e : step s a = some s') : Inv s' := by
  have h' := h
  obtain ⟨h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, hb, h13⟩ := h'
  cases a with
  | ready t since tmo =>
    simp only [step] at e
    split at e <;> try contradiction
    split at e <;> try contradiction
    cases e
    apply inv_settle
    constructor <;> simp only [wakeAt] at * <;> grind [upd]
  | arm d =>
    simp only [step] at e
    cases e
    exact ⟨h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, hb, h13⟩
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
    have base : Inv { stop s t (.blocked q) with wait := upd s.wait q (s.wait q ++ [t]), tmo := upd s.tmo t false } := by
      constructor <;> simp only [stop, wakeAt] at * <;> grind [upd]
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
    · obtain ⟨p, m⟩ := choose_mem c.2.2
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
    split at e <;> try contradiction
    try split at e <;> try contradiction
    rename_i t ht _
    cases e
    constructor <;> simp only [stop, wakeAt] at * <;> grind [upd]
  | prio t p =>
    simp only [step] at e
    split at e <;> try contradiction
    split at e <;> try contradiction
    cases e
    exact ⟨h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, hb, h13⟩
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
    cases e
    apply inv_chain
    constructor <;> simp only [stop, wakeAt] at * <;> grind [upd]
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
  | stay now | ask now r | fired | take m | again m | busy m =>
    simp only [step] at e
    split at e <;> try contradiction
    try split at e <;> try contradiction
    try split at e <;> try contradiction
    all_goals
      cases e
      exact ⟨h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, hb, h13⟩

theorem reach_inv {p s} (hp : p < levels) (r : Reach p s) : Inv s := by
  induction r with
  | init => exact inv_init hp
  | step _ e ih => exact inv_step ih e

/-- 誰も選ばれないのは、実行待ちが 1 人もいないときだけ -/
theorem pick_idle {s s' now} (h : Inv s) (e : step s (.pick now none) = some s') : ∀ t, s.pl t ≠ .ready := by
  have c : choose s now = none := by simp only [step] at e; grind
  intro t ht
  unfold choose at c
  split at c
  · next hn =>
    have := highest_none hn (s.prio t) (h.level t)
    have := (h.ready t (s.prio t)).2 ⟨ht, rfl⟩
    grind
  · cases c

theorem pick_choose {s s' now t} (e : step s (.pick now (some t)) = some s') : choose s now = some t := by
  simp only [step] at e; grind

theorem choose_le {s now t} (h : choose s now = some t) :
    ∃ p u, highest s levels = some (p, u) ∧ (overdue s p (s.since u) now = some t ∨ (overdue s p (s.since u) now = none ∧ t = u)) := by
  unfold choose at h
  split at h
  · cases h
  · next p u hu =>
    refine ⟨p, u, hu, ?_⟩
    cases ho : overdue s p (s.since u) now with
    | none => rw [ho] at h; cases h; exact .inr ⟨rfl, rfl⟩
    | some v => rw [ho] at h; cases h; exact .inl rfl

/-- 選ばれるのは、一番高い列の者か、下で 16 ms 以上待った、落とされていない者 (上がリアルタイムならいない) -/
theorem pick_who {s s' now t} (h : Inv s) (e : step s (.pick now (some t)) = some s') :
    (∀ u, s.pl u = .ready → s.prio u ≤ s.prio t) ∨
    (aged ≤ now - s.since t ∧ s.hog t = false ∧ ∀ u, s.pl u = .ready → s.prio u ≠ realtime) := by
  obtain ⟨p, u, hu, ho | ⟨-, e'⟩⟩ := choose_le (pick_choose e)
  all_goals
    have ⟨_, m, z⟩ := highest_some hu
    have top : ∀ v, s.pl v = .ready → s.prio v ≤ p := by
      intro v hv
      have := (h.ready v (s.prio v)).2 ⟨hv, rfl⟩
      have := z (s.prio v); have := h.level v
      grind
  · right
    have ⟨a, b, c, _⟩ := overdue_some ho
    refine ⟨b, c, fun v hv => ?_⟩
    have := top v hv
    unfold realtime at *; unfold levels at *; omega
  · left
    subst e'
    have := (h.ready t p).1 (List.mem_of_mem_head? m)
    intro v hv; have := top v hv; omega

/-- 飢えない: u が列の先頭で 16 ms 以上待っているなら、選ばれるのは u と同じかそれより前から待つ者。
    順番が来るたびに u より古い者は減る (新しく来る者は u より新しい) -/
theorem pick_fair {s s' now t u q} (e : step s (.pick now (some t)) = some s') (hu : front s q = some u)
    (old : aged ≤ now - s.since u) (rt : s.ready realtime = []) (low : ∀ p v, highest s levels = some (p, v) → q < p) :
    s.since t ≤ s.since u := by
  obtain ⟨p, v, hv, ho⟩ := choose_le (pick_choose e)
  have lt := low p v hv
  have ⟨_, m, _⟩ := highest_some hv
  have np : p ≠ realtime := by intro c; subst c; rw [rt] at m; cases m
  have ⟨a, c⟩ := oldest_le (s := s) (p := p) (since := s.since v) (b := none) (by simp)
  unfold overdue at ho
  simp only [np, ite_false] at ho
  cases hx : oldest s p (s.since v) none with
  | none =>
    have := c hx q u lt hu
    rw [hx] at ho; simp at ho; subst ho; exact this
  | some x =>
    have := (a x hx).2 q u lt hu
    rw [hx] at ho
    have : aged ≤ now - s.since x := by omega
    simp [Option.filter, this] at ho
    subst ho; assumption

/-- 期限の来た者は残らず起こされ、残りの期限はすべて先 -/
theorem late_all {s s' now} (h : Inv s) (e : step s (.late now) = some s') :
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
theorem one_wakes {s s' q t l} (w : s.wait q = t :: l) (e : step s (.one q) = some s') : s'.owe = [t] ∧ s'.pl t = .owe := by
  simp only [step] at e
  split at e
  · cases e
  · split at e
    · cases e; simp [free, w]
    · cases e

/-- 起こすと決まった者が列に入るまで、ほかの操作はできない (忘れると再生が止まる) -/
theorem owed {s s' a} (o : s.owe ≠ []) (e : step s a = some s') :
    (∃ t since b, a = .ready t since b ∧ s.owe.head? = some t) ∨ (∃ d, a = .arm d) ∨ ∃ t p, a = .prio t p := by
  cases a <;> simp only [step] at e <;> grind

end Sched
