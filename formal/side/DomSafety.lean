import Dom
namespace Dom
variable {S : Sys}

def vans (v : S.V) : List S.W → List S.X
  | [] => [] | w :: ws => S.va v w :: vans (S.vw v w) ws
def vrun (v : S.V) : List (Op S) → S.V
  | [] => v | o :: os => vrun (o.vnext v) os

theorem vrun_app (v : S.V) (a b : List (Op S)) : vrun v (a ++ b) = vrun (vrun v a) b := by
  induction a generalizing v with | nil => rfl | cons o a ih => simp [vrun, ih]
theorem vans_app (v : S.V) (a : List S.W) (w : S.W) :
    vans v (a ++ [w]) = vans v a ++ [S.va (vrun v (a.map .w)) w] := by
  induction a generalizing v with
  | nil => rfl
  | cons o a ih => simp [vans, vrun, ih, Op.vnext]

theorem serial_app (d : S.D) (l : List (Nat × Ev S)) (n : Nat) (o : Op S) :
    serial d (l ++ [(n, .js o)]) = (o.next (serial d l).1, (serial d l).2 ++ [o.ans (serial d l).1]) := by
  induction l generalizing d with
  | nil => rfl
  | cons e l ih => obtain ⟨m, o' | a⟩ := e <;> simp [serial, ih]
theorem serial_app' (d : S.D) (l : List (Nat × Ev S)) (n : Nat) (a : S.A) :
    serial d (l ++ [(n, .app a)]) = (S.ap (serial d l).1 a, (serial d l).2) := by
  induction l generalizing d with
  | nil => rfl
  | cons e l ih => obtain ⟨m, o' | a⟩ := e <;> simp [serial, ih]
theorem jsOf_app (l : List (Nat × Ev S)) (n : Nat) (o : Op S) : jsOf (l ++ [(n, .js o)]) = jsOf l ++ [o] := by simp [jsOf]
theorem jsOf_app' (l : List (Nat × Ev S)) (n : Nat) (a : S.A) : jsOf (l ++ [(n, .app a)]) = jsOf l := by simp [jsOf]

def pend (s : State S) : List (Item S) := s.queue ++ s.loc

/-- JS の側の約束。told は「受け取った答え、または予想した答え」 -/
inductive Talk (s : State S) : Prop
  | idle (ws : List S.W) (h : s.phase = .idle) (p : pend s = ws.map .send) (b : s.box = none)
      (t : s.told = s.actual ++ vans (S.view s.doc) ws)
  | wait (ws : List S.W) (o : Op S) (h : s.phase = .wait) (p : pend s = ws.map .send ++ [.ask o]) (b : s.box = none)
      (t : s.told = s.actual ++ vans (S.view s.doc) ws)
  | replied (x : S.X) (h : s.phase = .replied) (p : pend s = []) (b : s.box = some x) (t : s.actual = s.told ++ [x])

structure Inv (s : State S) : Prop where
  ser : serial S.d0 s.log = (s.doc, s.actual)
  tag : ∀ e ∈ s.log, ∀ o, e.2 = .js o → e.1 = s.ep
  le : s.page ≤ s.ep
  old : s.page < s.ep → s.live = false ∧ s.reading = false
  fr : s.freed = true → s.live = false ∧ s.reading = false
  ord : s.page = s.ep → s.issued = jsOf s.log ++ (pend s).map Item.op
  know : s.page = s.ep → s.sh = vrun (S.view s.doc) ((pend s).map Item.op)
  talk : s.page = s.ep → Talk s
  fresh : s.page < s.ep → jsOf s.log = [] ∧ s.actual = [] ∧ S.view s.doc = S.view S.d0

structure Good (k : Cfg) : Prop where
  a : k.jump = false
  b : k.sharedBox = false
  c : k.openEarly = false
  d : k.freeEarly = false

theorem inv_init : Inv (init S) := by
  constructor <;> simp [init, serial, jsOf, pend, vrun]
  exact .idle [] rfl rfl rfl rfl

theorem inv_step (L : Lawful S) {k : Cfg} (G : Good k) {s s' : State S} {a : Act S} (I : Inv s)
    (h : step k s a = some s') : Inv s' := by
  obtain ⟨ser, tag, le, old, fr, ord, know, talk, fresh⟩ := I
  cases a <;> simp only [step] at h
  case issue x =>
    split at h <;> simp at h
    rename_i hp; subst h
    refine ⟨ser, tag, le, old, fr, fun e => ?_, fun e => ?_, fun e => ?_, fresh⟩
    · simp [pend, ord e, Item.op]
    · have := know e
      simp only [pend, ← List.append_assoc, List.map_append, List.map_cons, List.map_nil, Item.op] at this ⊢
      rw [vrun_app, ← this]; rfl
    · cases talk e with
      | idle ws h p b t =>
        refine .idle (ws ++ [x]) h ?_ b ?_
        · simp only [pend] at p ⊢; rw [← List.append_assoc, p]; simp
        · have kn := know e; rw [p] at kn
          have : (List.map Item.op (List.map Item.send ws) : List (Op S)) = ws.map .w := by simp [Function.comp_def, Item.op]
          rw [this] at kn
          simp only [t, vans_app, kn, List.append_assoc]
      | wait _ _ h => simp [h] at hp
      | replied _ h => simp [h] at hp
  case ask o =>
    split at h <;> try simp at h
    rename_i hp
    simp [G.a] at h; subst h
    refine ⟨ser, tag, le, old, fr, fun e => ?_, fun e => ?_, fun e => ?_, fresh⟩
    · simp [pend, ord e, Item.op]
    · have := know e
      simp only [pend, ← List.append_assoc, List.map_append, List.map_cons, List.map_nil, Item.op] at this ⊢
      rw [vrun_app, ← this]; rfl
    · cases talk e with
      | idle ws h p b t =>
        refine .wait ws o rfl ?_ b t
        simp only [pend] at p ⊢; rw [← List.append_assoc, p]
      | wait _ _ h => simp [h] at hp
      | replied _ h => simp [h] at hp
  case push =>
    split at h <;> try simp at h
    rename_i i l hloc
    obtain ⟨_, h⟩ := h
    have pe : pend s' = pend s := by subst h; simp [pend, hloc]
    have : s'.log = s.log ∧ s'.doc = s.doc ∧ s'.actual = s.actual ∧ s'.ep = s.ep ∧ s'.page = s.page ∧ s'.live = s.live ∧
      s'.reading = s.reading ∧ s'.freed = s.freed ∧ s'.issued = s.issued ∧ s'.sh = s.sh ∧ s'.phase = s.phase ∧
      s'.box = s.box ∧ s'.told = s.told := by subst h; simp
    obtain ⟨h1, h2, h3, h4, h5, h6, h7, h8, h9, h10, h11, h12, h13⟩ := this
    refine ⟨by rw [h1, h2, h3]; exact ser, by rw [h1, h4]; exact tag, by omega, by rw [h4, h5, h6, h7]; exact old,
      by rw [h6, h7, h8]; exact fr, by rw [h1, h4, h5, h9, pe]; exact ord, by rw [h2, h4, h5, h10, pe]; exact know, ?_, by rw [h1, h2, h3, h4, h5]; exact fresh⟩
    intro e
    cases talk (by omega) with
    | idle ws h p b t => exact .idle ws (h11 ▸ h) (pe ▸ p) (h12 ▸ b) (by rw [h13, h3, h2]; exact t)
    | wait ws o h p b t => exact .wait ws o (h11 ▸ h) (pe ▸ p) (h12 ▸ b) (by rw [h13, h3, h2]; exact t)
    | replied x h p b t => exact .replied x (h11 ▸ h) (pe ▸ p) (h12 ▸ b) (by rw [h13, h3]; exact t)
  case take =>
    split at h <;> simp at h
    rename_i x hph hbox; subst h
    refine ⟨ser, tag, le, old, fr, ord, know, fun e => ?_, fresh⟩
    cases talk e with
    | idle _ h => simp [h] at hph
    | wait _ _ h => simp [h] at hph
    | replied y h p b t =>
      have : x = y := by rw [hbox] at b; exact Option.some.inj b
      subst this
      exact .idle [] rfl p rfl (by simp [vans, t])
  case begin =>
    split at h <;> simp at h
    rename_i hg; obtain ⟨hq, hl, hr⟩ := hg; subst h
    refine ⟨ser, tag, le, fun h => ?_, fun h => ?_, ord, know, fun e => ?_, fresh⟩
    · have := (old h).1; simp [this] at hl
    · have := (fr h).1; simp [this] at hl
    · cases talk e with
      | idle ws h p b t => exact .idle ws h p b t
      | wait ws o h p b t => exact .wait ws o h p b t
      | replied x h p b t => exact .replied x h p b t
  case apply =>
    split at h <;> try simp at h
    rename_i i q hq
    obtain ⟨hr, h⟩ := h
    have e : s.page = s.ep := by
      rcases Nat.lt_or_ge s.page s.ep with h | h
      · simp [(old h).2] at hr
      · omega
    have pe : pend s = i :: (q ++ s.loc) := by simp [pend, hq]
    have view_next : S.view (i.op.next s.doc) = i.op.vnext (S.view s.doc) := by
      cases i.op with
      | w x => exact L.hw _ _
      | r x => exact L.hr _ _
    have o1 := ord e
    have k1 := know e
    rw [pe] at o1 k1
    subst h
    refine ⟨?_, ?_, le, fun h => ?_, fun h => ?_, fun _ => ?_, fun _ => ?_, fun _ => ?_, fun h => by simp at h; omega⟩
    · simp [serial_app, ser]
    · intro ev hev o ho
      simp at hev
      rcases hev with hev | hev
      · exact tag ev hev o ho
      · subst hev; exact e
    · exact ⟨(old h).1, rfl⟩
    · exact ⟨(fr h).1, rfl⟩
    · simp [jsOf_app, pend, o1]
    · simp only [pend, view_next]; rw [k1]; rfl
    · cases talk e with
      | idle ws h p b t =>
        rw [pe] at p
        cases ws with
        | nil => simp at p
        | cons w ws =>
          simp at p; obtain ⟨p1, p2⟩ := p; subst p1
          refine .idle ws h (by simpa [pend] using p2) b ?_
          simp only [t, vans, Item.op, Op.ans, L.ha, List.append_assoc]
          rw [show S.view (Op.next s.doc (Op.w w)) = S.vw (S.view s.doc) w from L.hw _ _]; rfl
      | wait ws o h p b t =>
        rw [pe] at p
        cases ws with
        | nil =>
          simp at p; obtain ⟨p1, p2, p3⟩ := p; subst p1
          refine .replied (o.ans s.doc) rfl (by simp [pend, p2, p3]) rfl ?_
          simp [t, vans, Item.op]
        | cons w ws =>
          simp at p; obtain ⟨p1, p2⟩ := p; subst p1
          refine .wait ws o h (by simpa [pend] using p2) b ?_
          simp only [t, vans, Item.op, Op.ans, L.ha, List.append_assoc]
          rw [show S.view (Op.next s.doc (Op.w w)) = S.vw (S.view s.doc) w from L.hw _ _]; rfl
      | replied x h p b t => rw [pe] at p; simp at p
  case app a =>
    simp [G.b] at h; subst h
    refine ⟨by simp [serial_app', ser], ?_, le, old, fr, fun e => ?_, fun e => ?_, fun e => ?_,
      fun h => by have := fresh h; simpa [jsOf_app', L.hp] using this⟩
    · intro ev hev o ho
      simp at hev
      rcases hev with hev | hev
      · exact tag ev hev o ho
      · subst hev; simp at ho
    · simpa [jsOf_app', pend] using ord e
    · simpa [L.hp, pend] using know e
    · cases talk e with
      | idle ws h p b t => exact .idle ws h p b (by simpa [L.hp] using t)
      | wait ws o h p b t => exact .wait ws o h p b (by simpa [L.hp] using t)
      | replied x h p b t => exact .replied x h p b t
  case halt =>
    simp at h; subst h
    refine ⟨ser, tag, le, fun h => ⟨rfl, (old h).2⟩, fun h => ⟨rfl, (fr h).2⟩, ord, know, fun e => ?_, fresh⟩
    cases talk e with
    | idle ws h p b t => exact .idle ws h p b t
    | wait ws o h p b t => exact .wait ws o h p b t
    | replied x h p b t => exact .replied x h p b t
  case «open» =>
    split at h <;> simp at h
    rename_i hg; simp [G.c] at hg; subst h
    exact ⟨rfl, by simp, by simp; omega, fun _ => ⟨hg.2, hg.1⟩, fr, fun h => by simp at h; omega,
      fun h => by simp at h; omega, fun h => by simp at h; omega, fun _ => ⟨rfl, rfl, rfl⟩⟩
  case start =>
    split at h <;> simp at h
    rename_i hg; obtain ⟨h1, h2, h3⟩ := hg; subst h
    obtain ⟨f1, f2, f3⟩ := fresh h3
    exact ⟨ser, tag, Nat.le_refl _, by simp, by simp, fun _ => by simp [f1, pend],
      fun _ => by simp [pend, vrun, f3], fun _ => .idle [] rfl rfl rfl (by simp [vans, f2]), by simp⟩
  case free =>
    split at h <;> simp at h
    rename_i hg; simp [G.d] at hg; subst h
    refine ⟨ser, tag, le, old, fun _ => hg, ord, know, fun e => ?_, fresh⟩
    cases talk e with
    | idle ws h p b t => exact .idle ws h p b t
    | wait ws o h p b t => exact .wait ws o h p b t
    | replied x h p b t => exact .replied x h p b t

theorem inv_reach (L : Lawful S) {k : Cfg} (G : Good k) {s : State S} (r : Reach S k s) : Inv s := by
  induction r with
  | init => exact inv_init
  | step _ h ih => exact inv_step L G ih h

/-! ## 結果 -/
section
variable (L : Lawful S) {k : Cfg} (G : Good k) {s : State S} (r : Reach S k s)
include L G r

/-- A. 描画側が行った JS の操作は、スクリプトが頼んだ順の先頭部分そのもの (抜け、重複、入れ替わりなし) -/
theorem in_order (e : s.page = s.ep) : jsOf s.log <+: s.issued :=
  ⟨_, ((inv_reach L G r).ord e).symm⟩

/-- B. 予想は必ず当たる: 実際の答えの列は、スクリプトが受け取った (予想した) 答えの先頭部分と一致する。
    受け取り待ちの間だけ、実際の答えが 1 つ先にある -/
theorem predictions_true (e : s.page = s.ep) (h : s.phase ≠ .replied) : (serial S.d0 s.log).2 <+: s.told := by
  have I := inv_reach L G r
  rw [I.ser]
  cases I.talk e with
  | idle ws _ _ _ t => exact ⟨_, t.symm⟩
  | wait ws _ _ _ _ t => exact ⟨_, t.symm⟩
  | replied _ h' => exact absurd h' h

/-- C. 答えを待つ操作が済んだ時点では、それまでの書き込みが全部済んでいる。その答えも、
    1 スレッドで順に行った (アプリの操作がどこかに挟まった) 場合の答えと同じ -/
theorem read_your_writes (e : s.page = s.ep) {x : S.X} (h : s.phase = .replied) (b : s.box = some x) :
    jsOf s.log = s.issued ∧ (serial S.d0 s.log).2 = s.told ++ [x] := by
  have I := inv_reach L G r
  cases I.talk e with
  | idle _ h' => simp [h] at h'
  | wait _ _ h' => simp [h] at h'
  | replied y _ p b' t =>
    have : x = y := by rw [b] at b'; exact Option.some.inj b'
    subst this
    exact ⟨by simp [I.ord e, p], by rw [I.ser]; exact t⟩

/-- D. 新しいページの文書に、前のページの JS の操作は入らない -/
theorem no_old_page {n : Nat} {o : Op S} (h : (n, Ev.js o) ∈ s.log) : n = s.ep := (inv_reach L G r).tag _ h o rfl

/-- E. JS のメモリを返した後、描画側はそこを読まないし、読み始めもしない -/
theorem free_safe (h : s.freed = true) : s.reading = false ∧ step k s .begin = none := by
  have := (inv_reach L G r).fr h
  exact ⟨this.2, by simp [step, this.1]⟩

/-- F. 答えを待つ JS は、列に 1 つでも置き場があれば必ず答えを受け取れる (残り以下の手数で) -/
theorem answered (hc : 0 < k.cap) (hw : s.phase = .wait) (hl : s.live = true) :
    ∃ as s', run k s as = some s' ∧ s'.phase = .replied := by
  have key : ∀ (m : Nat) (s : State S), Reach S k s → s.phase = .wait → s.live = true →
      3 * s.loc.length + 2 * s.queue.length + (if s.reading then 0 else 1) ≤ m →
      ∃ as s', run k s as = some s' ∧ s'.phase = .replied := by
    intro m
    induction m with
    | zero =>
      intro s r hw hl hm
      have I := inv_reach L G r
      have e : s.page = s.ep := by
        rcases Nat.lt_or_ge s.page s.ep with h | h
        · simp [(I.old h).1] at hl
        · have := I.le; omega
      cases I.talk e with
      | idle _ h => simp [h] at hw
      | replied _ h => simp [h] at hw
      | wait ws o h p =>
        have := congrArg List.length p
        simp [pend] at this; omega
    | succ m ih =>
      intro s r hw hl hm
      have I := inv_reach L G r
      have e : s.page = s.ep := by
        rcases Nat.lt_or_ge s.page s.ep with h | h
        · simp [(I.old h).1] at hl
        · have := I.le; omega
      cases hq : s.queue with
      | nil =>
        cases hloc : s.loc with
        | nil =>
          cases I.talk e with
          | idle _ h => simp [h] at hw
          | replied _ h => simp [h] at hw
          | wait ws o h p => simp [pend, hq, hloc] at p
        | cons i l =>
          have hs : step k s .push = some { s with loc := l, queue := s.queue ++ [i] } := by simp [step, hloc, hq, hc, hl]
          obtain ⟨as, s', h1, h2⟩ := ih _ (r.step hs) hw hl (by simp [hq, hloc] at hm ⊢; omega)
          exact ⟨.push :: as, s', by simp [run, hs, h1], h2⟩
      | cons i q =>
        cases hr : s.reading with
        | false =>
          have hs : step k s .begin = some { s with reading := true } := by simp [step, hq, hl, hr]
          obtain ⟨as, s', h1, h2⟩ := ih _ (r.step hs) hw hl (by simp [hq, hr] at hm ⊢; omega)
          exact ⟨.begin :: as, s', by simp [run, hs, h1], h2⟩
        | true =>
          cases i with
          | ask o =>
            exact ⟨[.apply], _, by simp only [run, step, hq, hr, ite_true, Option.bind_some]; rfl, rfl⟩
          | send x =>
            obtain ⟨s1, hs, h3, h4, h5⟩ : ∃ s1, step k s .apply = some s1 ∧ s1.phase = .wait ∧ s1.live = true ∧
                3 * s1.loc.length + 2 * s1.queue.length + (if s1.reading then 0 else 1) ≤ m := by
              refine ⟨{ s with queue := q, reading := false, doc := S.wr s.doc x, log := s.log ++ [(s.page, .js (.w x))], actual := s.actual ++ [S.wa s.doc x] }, by simp only [step, hq, hr, ite_true]; rfl, hw, hl, ?_⟩
              simp [hq, hr] at hm ⊢; omega
            obtain ⟨as, s', h1, h2⟩ := ih _ (r.step hs) h3 h4 h5
            exact ⟨.apply :: as, s', by simp [run, hs, h1], h2⟩
  exact key _ s r hw hl (Nat.le_refl _)
end
end Dom
#print axioms Dom.in_order
#print axioms Dom.predictions_true
#print axioms Dom.read_your_writes
#print axioms Dom.no_old_page
#print axioms Dom.free_safe
#print axioms Dom.answered
