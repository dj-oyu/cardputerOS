import SchedSafety
/-!
今の方針 (kernel/core/runq.h の pick_ready、somebody_else、somebody_better): 一番高い優先度の列の先頭。ただし、下の列で 16 ms 以上
待った者には 1 回順番を回す。方針を変えるときはここだけを変える。`today` を作れるなら、決まりの証明はそのまま残る。
-/
namespace Sched

def aged : Nat := 16000       -- READY_AGE_US
def realtime : Nat := 3

def front (s : State) (p : Nat) : Option Nat := (s.ready p).find? fun t => !s.hog t

/-- p より下の列の先頭のうち、since より前から待つ最も古いもの -/
def oldest (s : State) : Nat → Nat → Option Nat → Option Nat
  | 0, _, b => b
  | p+1, since, b =>
    match front s p with
    | some t => if s.since t < since then oldest s p (s.since t) (some t) else oldest s p since b
    | none => oldest s p since b

def overdue (s : State) (top since now : Nat) : Option Nat :=
  if top = realtime then none else (oldest s top since none).filter fun t => decide (aged ≤ now - s.since t)

/-- n より下で、空でない一番上の列の先頭 -/
def highest (s : State) : Nat → Option (Nat × Nat)
  | 0 => none
  | p+1 => match s.ready p with
    | t :: _ => some (p, t)
    | [] => highest s p

def choose (s : State) (now : Nat) : Option Nat :=
  match highest s levels with
  | none => none
  | some (p, t) => some ((overdue s p (s.since t) now).getD t)

/-- 走っているスレッド t は譲るべきか -/
def others (s : State) (t now : Nat) (equal : Bool) : Bool :=
  (overdue s (s.prio t) never now).isSome ||
  (List.range levels).any fun p => (decide (s.prio t < p) || (equal && decide (s.prio t = p))) && !(s.ready p).isEmpty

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

def today : Policy where
  choose := choose
  others := others
  waits := choose_mem
  idle := by
    intro s now c p lt
    unfold choose at c
    split at c
    · next hn => exact highest_none hn p lt
    · cases c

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
theorem pick_who {s s' now t} (h : Inv s) (e : step today s (.pick now (some t)) = some s') :
    (∀ u, s.pl u = .ready → s.prio u ≤ s.prio t) ∨
    (aged ≤ now - s.since t ∧ s.hog t = false ∧ ∀ u, s.pl u = .ready → s.prio u ≠ realtime) := by
  obtain ⟨p, u, hu, ho | ⟨-, e'⟩⟩ := choose_le (pick_choose (π := today) e)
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
theorem pick_fair {s s' now t u q} (e : step today s (.pick now (some t)) = some s') (hu : front s q = some u)
    (old : aged ≤ now - s.since u) (rt : s.ready realtime = []) (low : ∀ p v, highest s levels = some (p, v) → q < p) :
    s.since t ≤ s.since u := by
  obtain ⟨p, v, hv, ho⟩ := choose_le (pick_choose (π := today) e)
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

end Sched
