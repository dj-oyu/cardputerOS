import DomSafety
import Results
import Weak
/-
全体の結合 

g: ワーカーのグループ、w: 弱いメモリの上の列、e: DOM の手順 (e.queue は使わず、常に空)。
列の中身は items の番号としてメモリに置き、コア 0 は「メモリから読んだ番号」で操作を取り出す。
JS の操作は、JS の仕事がコアで動いているときだけ起きる。各コアの条件は、自分が見た値 (古いことがある) だけで書く。
acc: JS のメモリへの JS 側のアクセスの時計。lockAcc: 管理用ロック / メールボックスで伝わったところまで。
JS は返事や空きを待つとき、確認 (look) してから眠る (park)。コア 0 は 1 つ行うたびに起こす。
眠ってよいのは、返事が来ておらず、送る物がないか列が満杯のときだけ。
-/
namespace Join
open Groups (TS)

structure Cfg where
  N : Nat
  gk : Groups.Cfg
  limit : Nat
  syncLock : Bool := true     -- 仕事を離れるとき、JS の書き込みを知らせてから離れる
  freeReading : Bool := false -- コア 0 が列を読んでいる間に返す
  noLook : Bool := false      -- 確認せずに眠る

structure State (S : Dom.Sys) where
  g : Groups.State
  w : Weak.State
  items : Nat → Dom.Item S
  e : Dom.State S
  acc : Nat
  lockAcc : Nat
  race : Bool
  looked : Bool
  lookRd : Nat
  lookRep : Bool

variable {S : Dom.Sys}

def Cfg.dom (k : Cfg) : Dom.Cfg := { cap := k.N, freeEarly := k.freeReading }
def Cfg.weak (k : Cfg) : Weak.Cfg := { N := k.N }

def init (S : Dom.Sys) (k : Cfg) (o : Dom.Op S) : State S :=
  { g := Groups.init k.limit, w := {}, items := fun _ => .ask o, e := Dom.init S, acc := 0, lockAcc := 0, race := false,
    looked := false, lookRd := 0, lookRep := false }

inductive Act (S : Dom.Sys)
  | issue (x : S.W) | ask (o : Dom.Op S) | take          -- JS
  | fill | publish | seeRd (m : Nat) | look | park (c : Nat)
  | seeWr (n : Nat) | begin | apply                      -- コア 0
  | app (a : S.A) | halt | open | start | free
  | g (a : Groups.Action)                                -- グループの管理 (切り替え、中止、ほかの仕事)

def running (s : State S) : Prop := s.g.st s.e.page = .running
instance (s : State S) : Decidable (running s) := by unfold running; infer_instance

/-- JS の仕事については、眠る、返す、を専用の操作で行う -/
def okG (s : State S) (k : Cfg) : Groups.Action → Bool
  | .park c | .request c => decide (s.g.core c ≠ some s.e.page)
  | .free x => decide (x ≠ k.gk.grp s.e.page)
  | _ => true

def poke (k : Cfg) (g : Groups.State) (p : Nat) : Groups.State := (Groups.step k.gk g (.event p)).getD g

def js (s : State S) (e : Dom.State S) : State S := { s with e := e, acc := s.acc + 1, looked := false }

def step (k : Cfg) (s : State S) : Act S → Option (State S)
  | .issue x => if running s then (Dom.step k.dom s.e (.issue x)).map (js s) else none
  | .ask o => if running s then (Dom.step k.dom s.e (.ask o)).map (js s) else none
  | .take => if running s then (Dom.step k.dom s.e .take).map (js s) else none
  | .fill =>
    match s.e.loc with
    | i :: _ => if running s then (Weak.step k.weak s.w (.write s.w.wr)).map fun w =>
        { js s s.e with w := w, items := fun j => if j = s.w.wr then i else s.items j } else none
    | [] => none
  | .publish => if running s then (Weak.step k.weak s.w .storeWr).map fun w =>
        { js s { s.e with loc := s.e.loc.tail } with w := w } else none
  | .seeRd m => if running s then (Weak.step k.weak s.w (.loadRd m)).map fun w => { js s s.e with w := w } else none
  | .look => if running s then
        some { s with acc := s.acc + 1, looked := true, lookRd := s.w.rd, lookRep := decide (s.e.phase = .replied) } else none
  | .park c =>
    if s.g.core c = some s.e.page ∧ ((s.looked = true ∧ s.lookRep = false ∧ (s.e.loc.isEmpty = true ∨ s.lookRd + k.N ≤ s.w.wr)) ∨ k.noLook = true) then
      (Groups.step k.gk s.g (.park c)).map fun g =>
        { s with g := g, looked := false, lockAcc := if k.syncLock then s.acc else s.lockAcc } else none
  | .seeWr n => (Weak.step k.weak s.w (.loadWr n)).map fun w => { s with w := w }
  | .begin => if s.e.live = true ∧ s.e.reading = false then
        (Weak.step k.weak s.w .read).map fun w => { s with w := w, e := { s.e with reading := true } } else none
  | .apply =>
    match s.w.got with
    | some v =>
      (Weak.step k.weak s.w .storeRd).bind fun w =>
      (Dom.step k.dom { s.e with queue := [s.items v] } .apply).map fun e =>
        { s with w := w, e := e, g := poke k s.g s.e.page }
    | none => none
  | .app a => (Dom.step k.dom s.e (.app a)).map fun e => { s with e := e }
  | .halt => (Dom.step k.dom s.e .halt).map fun e => { s with e := e }
  | .open => (Dom.step k.dom s.e .open).map fun e => { s with e := e }
  | .start =>
    if s.e.freed = true ∧ s.g.st s.e.ep = .new then
      (Dom.step k.dom s.e .start).map fun e => { s with e := e, w := {}, acc := 0, lockAcc := 0, looked := false }
    else none
  | .free =>
    (Dom.step k.dom s.e .free).bind fun e =>
    (Groups.step k.gk s.g (.free (k.gk.grp s.e.page))).map fun g =>
      { s with e := e, g := g, race := s.race || decide (s.lockAcc < s.acc) }
  | .g a =>
    if okG s k a then
      (Groups.step k.gk s.g a).map fun g =>
        { s with g := g,
                 -- 動いていた JS がコアを離れるとき: それまでのアクセスを知らせる
                 lockAcc := if running s ∧ g.st s.e.page ≠ .running ∧ k.syncLock then s.acc else s.lockAcc,
                 -- 別のコアで再開するとき: 前のコアのアクセスを全部知っているはず
                 race := s.race || (decide (g.st s.e.page = .running) && decide (¬ running s) && decide (s.lockAcc < s.acc)) }
    else none

inductive Reach (S : Dom.Sys) (k : Cfg) (o : Dom.Op S) : State S → Prop
  | init : Reach S k o (init S k o)
  | step {s s' a} : Reach S k o s → step k s a = some s' → Reach S k o s'

def run (k : Cfg) (s : State S) : List (Act S) → Option (State S)
  | [] => some s
  | a :: as => (step k s a).bind fun s' => run k s' as

structure Good (k : Cfg) : Prop where
  g : Groups.Good k.gk
  a : k.syncLock = true
  b : k.freeReading = false
  c : k.noLook = false

/-! ## 列の中身 -/
def qOf (rd wr : Nat) (f : Nat → Dom.Item S) : List (Dom.Item S) := (List.range' rd (wr - rd)).map f
def abs (s : State S) : Dom.State S := { s.e with queue := qOf s.w.rd s.w.wr s.items }

theorem q_len (rd wr : Nat) (f : Nat → Dom.Item S) : (qOf rd wr f).length = wr - rd := by simp [qOf]
theorem q_push {rd wr : Nat} (f : Nat → Dom.Item S) (h : rd ≤ wr) : qOf rd (wr+1) f = qOf rd wr f ++ [f wr] := by
  have e : wr + 1 - rd = (wr - rd) + 1 := by omega
  have e2 : rd + (wr - rd) = wr := by omega
  simp [qOf, e, List.range'_concat, e2]
theorem q_pop {rd wr : Nat} (f : Nat → Dom.Item S) (h : rd < wr) : qOf rd wr f = f rd :: qOf (rd+1) wr f := by
  have e : wr - rd = (wr - (rd+1)) + 1 := by omega
  simp only [qOf]; rw [e, List.range'_succ]; simp
theorem q_congr {rd wr : Nat} {f f' : Nat → Dom.Item S} (h : ∀ j, j < wr → f j = f' j) : qOf rd wr f = qOf rd wr f' := by
  simp only [qOf]; apply List.map_congr_left; intro j hj; simp [List.mem_range'] at hj; exact h j (by omega)

/-! ## グループの側で、JS の仕事 p に起こること -/
theorem gframe {k : Groups.Cfg} {g g' : Groups.State} {a : Groups.Action} (p : Nat) (h : Groups.step k g a = some g')
    (h1 : ∀ c, a = .park c → g.core c ≠ some p) (h2 : ∀ c, a = .request c → g.core c ≠ some p)
    (occ : ∀ c t, g.core c = some t → g.st t = .running) :
    (g'.due p = false → g.due p = false) ∧ (g'.st p = .waitEvent → g.st p = .waitEvent) ∧
    ((g'.st p).live = true → (g.st p).live = true ∨ g.st p = .new) ∧ (g'.st p = .new → g.st p = .new) ∧
    (∀ x, g.freed x = true → g'.freed x = true) := by
  cases a <;> simp only [Groups.step, Groups.canDispatch, Groups.canDrop] at h <;> (repeat' split at h) <;> simp at h <;> subst h <;>
    simp only [Groups.upd] <;> grind [Groups.TS.live]

structure Inv (k : Cfg) (s : State S) : Prop where
  wr : Weak.Reach k.weak s.w
  gr : Groups.Reach k.gk k.limit s.g
  dr : Dom.Reach S k.dom (abs s)
  va : ∀ j, j < s.w.wr ∨ (j = s.w.wr ∧ s.w.filled = true) → s.w.val j = j
  fl : s.w.filled = true → ∃ l, s.e.loc = s.items s.w.wr :: l
  rg : s.e.reading = true ↔ s.w.got ≠ none
  fr : s.e.freed = true → s.g.freed (k.gk.grp s.e.page) = true
  lk : s.g.st s.e.page ≠ .running → s.lockAcc = s.acc
  rc : s.race = false
  s1 : s.looked = true → (s.g.st s.e.page).live = true → s.g.due s.e.page = false →
        s.lookRd = s.w.rd ∧ (s.e.phase = .replied → s.lookRep = true)
  s2 : s.g.st s.e.page = .waitEvent → s.lookRd = s.w.rd ∧ s.e.phase ≠ .replied ∧ (s.e.loc = [] ∨ s.w.rd + k.N ≤ s.w.wr)
  s3 : s.g.st s.e.page = .new → s.looked = false
  sl : s.g.st s.e.page = .waitEvent → s.looked = false

theorem inv_init (k : Cfg) (o : Dom.Op S) : Inv k (init S k o) := by
  constructor <;> simp [init, Dom.init, Groups.init]
  · exact .init
  · exact .init
  · exact .init

theorem inv_js {k : Cfg} {s : State S} {e : Dom.State S} {a : Dom.Act S} (I : Inv k s) (hr : running s)
    (hd : Dom.step k.dom (abs s) a = some { e with queue := (abs s).queue })
    (hl : ∃ t, e.loc = s.e.loc ++ t) (h1 : e.reading = s.e.reading) (h2 : e.page = s.e.page) (h3 : e.freed = s.e.freed) :
    Inv k (js s e) := by
  have hr' : s.g.st s.e.page = .running := hr
  constructor <;> simp only [js, h1, h2, h3]
  case dr => exact I.dr.step hd
  case fl => intro h; obtain ⟨l, hl'⟩ := I.fl h; obtain ⟨t, ht⟩ := hl; exact ⟨l ++ t, by rw [ht, hl']; rfl⟩
  case lk => intro h; exact absurd hr' h
  case s1 => simp
  case s2 => intro h; simp [hr'] at h
  case s3 => simp
  case sl => simp
  case wr => exact I.wr
  case gr => exact I.gr
  case va => exact I.va
  case rg => exact I.rg
  case fr => exact I.fr
  case rc => exact I.rc

theorem inv_step {k : Cfg} (G : Good k) {s s' : State S} {a : Act S} (I : Inv k s) (h : step k s a = some s') : Inv k s' := by
  have W := Weak.inv_reach (k := k.weak) rfl rfl I.wr
  have GI := Groups.inv_reach G.g I.gr
  have rw1 : s.w.rd ≤ s.w.wr := Nat.le_trans W.o2 W.o3
  cases a with
  | issue x =>
    simp only [step] at h; split at h <;> simp at h
    rename_i hr; obtain ⟨e, he, rfl⟩ := h
    simp only [Dom.step] at he; split at he <;> simp at he
    rename_i hp; subst he
    exact inv_js (a := .issue x) I hr (by simp [Dom.step, abs, hp]) ⟨_, rfl⟩ rfl rfl rfl
  | ask o =>
    simp only [step] at h; split at h <;> simp at h
    rename_i hr; obtain ⟨e, he, rfl⟩ := h
    simp only [Dom.step, Cfg.dom] at he; split at he <;> simp at he
    rename_i hp; subst he
    exact inv_js (a := .ask o) I hr (by simp [Dom.step, abs, hp, Cfg.dom]) ⟨_, rfl⟩ rfl rfl rfl
  | take =>
    simp only [step] at h; split at h <;> simp at h
    rename_i hr; obtain ⟨e, he, rfl⟩ := h
    simp only [Dom.step] at he; split at he <;> simp at he
    rename_i x hp hb; subst he
    exact inv_js (a := .take) I hr (by simp [Dom.step, abs, hp, hb]) ⟨[], by simp⟩ rfl rfl rfl
  | fill =>
    simp only [step] at h; split at h <;> try simp at h
    rename_i i l hloc; obtain ⟨hr, w, hw, rfl⟩ := h
    have hr' : s.g.st s.e.page = .running := hr
    have hw' := hw
    simp only [Weak.step] at hw; split at hw <;> simp at hw
    rename_i hg; subst hw
    constructor <;> simp only [js]
    case wr => exact I.wr.step hw'
    case dr =>
      have : qOf s.w.rd s.w.wr (fun j => if j = s.w.wr then i else s.items j) = qOf s.w.rd s.w.wr s.items :=
        q_congr fun j hj => by simp [Nat.ne_of_lt hj]
      simp only [abs, this]; exact I.dr
    case va =>
      intro j hj; simp only [Weak.upd]
      by_cases e : j = s.w.wr
      · simp [e]
      · simp only [e, ite_false]; exact I.va j (by simp at hj; omega)
    case fl => intro _; exact ⟨l, by simp [hloc]⟩
    case lk => intro h; exact absurd hr' h
    case s1 => simp
    case s2 => intro h; simp [hr'] at h
    case s3 => simp
    case sl => simp
    case gr => exact I.gr
    case rg => exact I.rg
    case fr => exact I.fr
    case rc => exact I.rc
  | publish =>
    simp only [step] at h; split at h <;> simp at h
    rename_i hr; obtain ⟨w, hw, rfl⟩ := h
    have hr' : s.g.st s.e.page = .running := hr
    have hw' := hw
    simp only [Weak.step] at hw; split at hw <;> simp at hw
    rename_i hf; subst hw
    obtain ⟨l, hl⟩ := I.fl hf
    have cap := W.o5 hf
    constructor <;> simp only [js]
    case wr => exact I.wr.step hw'
    case dr =>
      refine I.dr.step (a := .push) ?_
      have : s.w.wr - s.w.rd < k.N := by have := W.o1; have : s.w.wr < s.w.rdSeen + k.N := cap; omega
      simp [Dom.step, abs, hl, q_len, Cfg.dom, this, q_push s.items rw1]
    case va => intro j hj; exact I.va j (by simp at hj; have := hf; grind)
    case fl => simp
    case lk => intro h; exact absurd hr' h
    case s1 => simp
    case s2 => intro h; simp [hr'] at h
    case s3 => simp
    case sl => simp
    case gr => exact I.gr
    case rg => exact I.rg
    case fr => exact I.fr
    case rc => exact I.rc
  | seeRd m =>
    simp only [step] at h; split at h <;> simp at h
    rename_i hr; obtain ⟨w, hw, rfl⟩ := h
    have hr' : s.g.st s.e.page = .running := hr
    have hw' := hw
    simp only [Weak.step] at hw; split at hw <;> simp at hw
    subst hw
    exact ⟨I.wr.step hw', I.gr, I.dr, I.va, I.fl, I.rg, I.fr, fun h => absurd hr' h, I.rc, by simp [js],
      fun h => by simp [js, hr'] at h, by simp [js], by simp [js]⟩
  | look =>
    simp only [step] at h; split at h <;> simp at h
    rename_i hr; subst h
    have hr' : s.g.st s.e.page = .running := hr
    exact ⟨I.wr, I.gr, I.dr, I.va, I.fl, I.rg, I.fr, fun h => absurd hr' h, I.rc, fun _ _ _ => ⟨rfl, by simp⟩,
      fun h => by simp [hr'] at h, fun h => by simp [hr'] at h, fun h => by simp [hr'] at h⟩
  | park c =>
    simp only [step, G.c] at h; split at h <;> simp at h
    rename_i hg; obtain ⟨hc, hk⟩ := hg; simp at hk; obtain ⟨g, hs, rfl⟩ := h
    have hr' := (GI.occ c _ hc).2.2
    have hs' := hs
    simp only [Groups.step, hc, G.g.b] at hs
    split at hs <;> simp at hs
    split at hs <;> simp at hs <;> rename_i hd <;> subst hs
    · constructor <;> simp only [G.a, ite_true]
      case gr => exact I.gr.step hs'
      case s1 => simp
      case s2 => intro h; simp [hr'] at h
      case s3 => simp
      case sl => simp
      case wr => exact I.wr
      case dr => exact I.dr
      case va => exact I.va
      case fl => exact I.fl
      case rg => exact I.rg
      case fr => exact I.fr
      case rc => exact I.rc
      case lk => simp
    · have h1 := I.s1 hk.1 (by simp [hr', TS.live]) (by simpa using hd)
      constructor <;> simp only [G.a, ite_true]
      case gr => exact I.gr.step hs'
      case s1 => simp
      case s2 => intro _; exact ⟨h1.1, fun h => by simp [h1.2 h] at hk, by have := hk.2.2; rwa [h1.1] at this⟩
      case s3 => simp
      case sl => simp
      case wr => exact I.wr
      case dr => exact I.dr
      case va => exact I.va
      case fl => exact I.fl
      case rg => exact I.rg
      case fr => exact I.fr
      case rc => exact I.rc
      case lk => simp
  | seeWr n =>
    simp only [step] at h; simp at h
    obtain ⟨w, hw, rfl⟩ := h
    have hw' := hw
    simp only [Weak.step] at hw; split at hw <;> simp at hw
    subst hw
    exact ⟨I.wr.step hw', I.gr, I.dr, I.va, I.fl, I.rg, I.fr, I.lk, I.rc, I.s1, I.s2, I.s3, I.sl⟩
  | begin =>
    simp only [step] at h; split at h <;> simp at h
    rename_i hg; obtain ⟨w, hw, rfl⟩ := h
    have hw' := hw
    simp only [Weak.step] at hw; split at hw <;> simp at hw
    rename_i hlt; subst hw
    refine ⟨I.wr.step hw', I.gr, ?_, I.va, I.fl, by simp, I.fr, I.lk, I.rc, I.s1, I.s2, I.s3, I.sl⟩
    refine I.dr.step (a := .begin) ?_
    simp [Dom.step, abs, hg, q_pop s.items (Nat.lt_of_lt_of_le hlt W.o3)]
  | apply =>
    simp only [step] at h; split at h
    case h_2 => simp at h
    rename_i v hv
    simp only [Option.bind_eq_some_iff, Option.map_eq_some_iff] at h
    obtain ⟨w, hw, e, he, rfl⟩ := h
    have hw' := hw
    simp only [Weak.step, hv] at hw; simp at hw; subst hw
    obtain ⟨g1, g2⟩ := W.g v hv
    have lt : s.w.rd < s.w.wr := Nat.lt_of_lt_of_le g1 W.o3
    have hv' : v = s.w.rd := by rw [g2]; exact I.va _ (.inl lt)
    subst hv'
    have hread : s.e.reading = true := I.rg.2 (by simp [hv])
    simp only [Dom.step, hread, ite_true] at he; simp at he
    have dr' : Dom.Reach S k.dom { e with queue := qOf (s.w.rd + 1) s.w.wr s.items } := by
      refine I.dr.step (a := .apply) ?_
      simp only [Dom.step, abs, q_pop s.items lt, hread, ite_true, ← he]
    have p1 : e.page = s.e.page := by rw [← he]
    have p2 : e.loc = s.e.loc := by rw [← he]
    have p3 : e.reading = false := by rw [← he]
    have p4 : e.freed = s.e.freed := by rw [← he]
    -- 起こす操作の効き目
    have gp : Groups.Reach k.gk k.limit (poke k s.g s.e.page) ∧ (∀ x, s.g.freed x = true → (poke k s.g s.e.page).freed x = true) ∧
        ((poke k s.g s.e.page).st s.e.page ≠ .running → s.g.st s.e.page ≠ .running) ∧
        ((poke k s.g s.e.page).st s.e.page ≠ .waitEvent) ∧
        ((poke k s.g s.e.page).st s.e.page = .new → s.g.st s.e.page = .new) ∧
        ((poke k s.g s.e.page).st s.e.page |>.live) = (s.g.st s.e.page).live ∧
        ((s.g.st s.e.page).live = true → s.g.st s.e.page ≠ .waitEvent → (poke k s.g s.e.page).due s.e.page = true) := by
      unfold poke
      cases hs : Groups.step k.gk s.g (.event s.e.page) with
      | none =>
        simp only [Option.getD_none]
        have : (s.g.st s.e.page).live = false := by
          simp only [Groups.step] at hs; split at hs
          · split at hs <;> simp at hs
          · rename_i h; simpa using h
        refine ⟨I.gr, fun _ h => h, id, ?_, id, by trivial, by simp [this]⟩
        intro h; simp [h, TS.live] at this
      | some g =>
        simp only [Option.getD_some]
        refine ⟨I.gr.step hs, ?_⟩
        simp only [Groups.step] at hs; split at hs <;> try simp at hs
        split at hs <;> simp at hs <;> subst hs <;> simp [Groups.upd, *, TS.live]
    obtain ⟨q1, q2, q3, q4, q5, q6, q7⟩ := gp
    constructor <;> (try simp only [p1, p2, p3, p4])
    case wr => exact I.wr.step hw'
    case gr => exact q1
    case dr => exact dr'
    case va => exact I.va
    case fl => exact I.fl
    case rg => simp
    case fr => intro h; exact q2 _ (I.fr h)
    case lk => intro h; exact I.lk (q3 h)
    case rc => exact I.rc
    case s1 =>
      intro h1 h2 h3
      rw [q6] at h2
      by_cases hw : s.g.st s.e.page = .waitEvent
      · exact absurd h1 (by simp [I.sl hw])
      · simp [q7 h2 hw] at h3
    case s2 => intro h; exact absurd h q4
    case s3 => intro h; exact I.s3 (q5 h)
    case sl => intro h; exact absurd h q4
  | app a =>
    simp [step, Dom.step, Cfg.dom] at h; subst h
    exact ⟨I.wr, I.gr, I.dr.step (a := .app a) (by simp [Dom.step, abs, Cfg.dom]), I.va, I.fl, I.rg, I.fr, I.lk, I.rc, I.s1, I.s2, I.s3, I.sl⟩
  | halt =>
    simp [step, Dom.step] at h; subst h
    exact ⟨I.wr, I.gr, I.dr.step (a := .halt) (by simp [Dom.step, abs]), I.va, I.fl, I.rg, I.fr, I.lk, I.rc, I.s1, I.s2, I.s3, I.sl⟩
  | «open» =>
    simp only [step] at h; simp at h; obtain ⟨e, he, rfl⟩ := h
    simp only [Dom.step] at he; split at he <;> simp at he
    rename_i hg; subst he
    exact ⟨I.wr, I.gr, I.dr.step (a := .open) (ite_eq_left hg), I.va, I.fl, I.rg, I.fr, I.lk, I.rc, I.s1, I.s2, I.s3, I.sl⟩
  | start =>
    simp only [step] at h; split at h <;> simp at h
    rename_i hn; obtain ⟨e, he, rfl⟩ := h
    simp only [Dom.step] at he; split at he <;> simp at he
    rename_i hg; subst he
    refine ⟨.init, I.gr, I.dr.step (a := .start) ?_, by simp, by simp, by simp [hg.2.1], by simp, by simp, I.rc, by simp, ?_, by simp, by simp⟩
    · exact (ite_eq_left hg).trans (by simp [abs, qOf])
    · intro h; exact absurd (h.symm.trans hn.2) (by decide)
  | free =>
    simp only [step, Option.bind_eq_some_iff, Option.map_eq_some_iff] at h
    obtain ⟨e, he, g, hs, rfl⟩ := h
    simp only [Dom.step] at he; split at he <;> simp at he
    rename_i hg; subst he
    have hs' := hs
    simp only [Groups.step] at hs; split at hs <;> simp at hs
    rename_i hz; subst hs
    have dead : (s.g.st s.e.page).live = false := by
      by_cases hn : s.g.st s.e.page = .new
      · simp [hn, TS.live]
      · have := Groups.cnt_zero hz.2 s.e.page (GI.rng _ hn); simpa using this
    have nr : s.g.st s.e.page ≠ .running := by intro h; simp [h, TS.live] at dead
    refine ⟨I.wr, I.gr.step hs', I.dr.step (a := .free) (ite_eq_left hg), I.va, I.fl, I.rg, ?_, I.lk, ?_, I.s1, I.s2, I.s3, I.sl⟩
    · intro _; simp [Groups.upd]
    · simp [I.rc, I.lk nr]
  | g a =>
    simp only [step] at h; split at h <;> simp at h
    rename_i ok; obtain ⟨g, hs, rfl⟩ := h
    obtain ⟨f1, f2, f3, f4, f5⟩ := gframe s.e.page hs (fun c e => by subst e; simpa [okG] using ok) (fun c e => by subst e; simpa [okG] using ok)
      (fun c t h => (GI.occ c t h).2.2)
    refine ⟨I.wr, I.gr.step hs, I.dr, I.va, I.fl, I.rg, fun h => f5 _ (I.fr h), ?_, ?_, ?_, fun h => I.s2 (f2 h), fun h => I.s3 (f4 h), fun h => I.sl (f2 h)⟩
    · intro h; simp only [G.a]
      by_cases hr : running s
      · rw [ite_eq_left ⟨hr, h, trivial⟩]
      · rw [ite_eq_right (by simp [hr])]; exact I.lk hr
    · simp only [I.rc, Bool.false_or, Bool.and_eq_false_iff, decide_eq_false_iff_not]
      by_cases hr : running s
      · simp [hr]
      · right; have := I.lk hr; omega
    · intro h1 h2 h3
      rcases f3 h2 with h | h
      · exact I.s1 h1 h (f1 h3)
      · simp [I.s3 h] at h1

theorem inv_reach {k : Cfg} (G : Good k) {o : Dom.Op S} {s : State S} (r : Reach S k o s) : Inv k s := by
  induction r with
  | init => exact inv_init k o
  | step _ h ih => exact inv_step G ih h
end Join
