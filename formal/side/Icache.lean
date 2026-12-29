/-
実行時に作るコード 

コード 1 か所。値は版の番号。mem: データ側、pou: 命令側から見える中身 (dc cvau で届く)、
ic c: コア c の命令キャッシュ、pipe c: コア c が先に取り込んだ命令。取り込みはいつ起きてもよい。
作るコア m: 書く → dc cvau → ic ivau (全コア) → 公開 (release)。使うコア: 公開を見る (acquire) → ISB → 実行。
-/
namespace Icache
structure Cfg where
  dc : Bool := true
  icAll : Bool := true       -- 全コアの命令キャッシュを消す (false: 自分だけ)
  isb : Bool := true         -- 使うコアも ISB する

inductive Stage | written | cleaned | invalidated | published deriving DecidableEq

structure State where
  mem : Nat := 0
  pou : Nat := 0
  ic : Nat → Option Nat := fun _ => none
  pipe : Nat → Option Nat := fun _ => none
  ready : Nat → Bool := fun _ => true      -- コアが今の版の公開を見て、ISB も済ませた
  stage : Stage := .published
  bad : Bool := false

def upd {α} (f : Nat → α) (i : Nat) (v : α) : Nat → α := fun j => if j = i then v else f j

inductive Act | make (v : Nat) | dc | drain | ic (m : Nat) | publish | fill (c : Nat) | fetch (c : Nat) | sync (c : Nat) | exec (c : Nat)

def step (k : Cfg) (s : State) : Act → Option State
  -- 作り直しは、誰もこのコードを使わなくなってから (所有権を受け取ってから)
  | .make v => if s.stage = .published then some { s with mem := v, stage := .written, ready := fun _ => false } else none
  | .drain => some { s with pou := s.mem }                                   -- 自然に書き戻ることもある
  | .dc => if s.stage = .written then some { s with pou := if k.dc then s.mem else s.pou, stage := .cleaned } else none
  | .ic m => if s.stage = .cleaned then some { s with ic := if k.icAll then fun _ => none else upd s.ic m none, stage := .invalidated } else none
  | .publish => if s.stage = .invalidated then some { s with stage := .published } else none
  | .fill c => if s.ic c = none then some { s with ic := upd s.ic c (some s.pou) } else none
  | .fetch c => if s.pipe c = none then some { s with pipe := upd s.pipe c (some ((s.ic c).getD s.pou)) } else none
  | .sync c => if s.stage = .published then some { s with pipe := if k.isb then upd s.pipe c none else s.pipe, ready := upd s.ready c true } else none
  | .exec c =>
    if s.stage = .published ∧ s.ready c then
      some { s with bad := s.bad || decide ((s.pipe c).getD ((s.ic c).getD s.pou) ≠ s.mem), pipe := upd s.pipe c none } else none

inductive Reach (k : Cfg) : State → Prop
  | init : Reach k {}
  | step {s s' a} : Reach k s → step k s a = some s' → Reach k s'

structure Inv (s : State) : Prop where
  b : s.bad = false
  p : s.stage ≠ .written → s.pou = s.mem
  i : s.stage = .invalidated ∨ s.stage = .published → ∀ c v, s.ic c = some v → v = s.mem
  q : s.stage = .published → ∀ c v, s.ready c = true → s.pipe c = some v → v = s.mem
  n : s.stage ≠ .published → ∀ c, s.ready c = false

theorem inv_reach {k : Cfg} (h1 : k.dc = true) (h2 : k.icAll = true) (h3 : k.isb = true) {s : State} (r : Reach k s) : Inv s := by
  induction r with
  | init => constructor <;> simp
  | @step s s' a _ h ih =>
    obtain ⟨b, p, i, q, n⟩ := ih
    cases a with
    | exec c =>
      simp only [step] at h; split at h <;> simp at h
      rename_i hg; obtain ⟨hs, hr⟩ := hg
      have e : (s.pipe c).getD ((s.ic c).getD s.pou) = s.mem := by
        cases hp : s.pipe c with
        | some v => exact q hs c v hr hp
        | none =>
          cases hi : s.ic c with
          | some v => simpa using i (.inr hs) c v hi
          | none => simpa using p (by simp [hs])
      subst h
      constructor <;> (try simp only [upd]) <;> grind
    | fetch c =>
      simp only [step] at h; split at h <;> simp at h
      subst h
      refine ⟨b, p, i, ?_, n⟩
      intro hs d v hr hv
      show v = s.mem
      simp only [upd] at hv
      split at hv
      · cases hi : s.ic c with
        | some w => simp [hi] at hv; have := i (.inr hs) c w hi; omega
        | none => simp [hi] at hv; have := p (by simp [show s.stage = .published from hs]); omega
      · exact q hs d v hr hv
    | _ =>
      simp only [step, h1, h2, h3, ite_true] at h
      all_goals (first | (split at h <;> simp at h; subst h; constructor <;> (try simp only [upd]) <;> grind)
                       | (simp at h; subst h; constructor <;> (try simp only [upd]) <;> grind))

/-- どのコアも、古い命令を実行しない -/
theorem fresh {k : Cfg} (h1 : k.dc = true) (h2 : k.icAll = true) (h3 : k.isb = true) {s : State} (r : Reach k s) : s.bad = false :=
  (inv_reach h1 h2 h3 r).b

def run (k : Cfg) (s : State) : List Act → Option State
  | [] => some s | a :: as => (step k s a).bind fun s' => run k s' as
def isBad (o : Option State) : Bool := match o with | some s => s.bad | none => false
def make : List Act := [.make 7, .dc, .ic 0, .publish]
theorem bad_dc : isBad (run { dc := false } {} (make ++ [.sync 0, .exec 0])) = true := by decide
theorem bad_local_ic : isBad (run { icAll := false } {} ([.fill 1] ++ make ++ [.sync 1, .exec 1])) = true := by decide
theorem bad_no_isb : isBad (run { isb := false } {} ([.fetch 1] ++ make ++ [.sync 1, .exec 1])) = true := by decide

/-! 実行許可の使用数 (cz_exec_add): 「読む」と「書く」を分けると、コア 2 つで 1 つ失う -/
structure Cnt where
  n : Nat := 0
  tmp : Nat → Nat := fun _ => 0
inductive CA | load (c : Nat) | store (c : Nat) | locked
def cstep (s : Cnt) : CA → Cnt
  | .load c => { s with tmp := upd s.tmp c s.n } | .store c => { s with n := s.tmp c + 1 } | .locked => { s with n := s.n + 1 }
theorem bad_count : ([CA.load 0, .load 1, .store 0, .store 1].foldl cstep {}).n = 1 := by decide
theorem locked_count (m : Nat) (s : Cnt) : ((List.replicate m CA.locked).foldl cstep s).n = s.n + m := by
  induction m generalizing s with | zero => rfl | succ m ih => simp [List.replicate_succ, ih, cstep]; omega
end Icache
#print axioms Icache.fresh
