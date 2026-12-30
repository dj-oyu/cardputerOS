/-
所有権の受け渡し 

コア何個でも、置き場 (バッファ、列の中身、JS のヒープ全体) 何個でも。置き場は「持ち主」だけが触る。
渡すときは release、受け取るときは acquire で、出来事の時計 (know) が一緒に伝わる。
know c d: コア c が知っている、コア d の時計。last b d: コア d が置き場 b を最後に触った時刻。
-/
namespace Own
inductive Holder | core (c : Nat) | flight | freed deriving DecidableEq

structure State where
  clk : Nat → Nat := fun _ => 0
  know : Nat → Nat → Nat := fun _ _ => 0
  last : Nat → Nat → Nat := fun _ _ => 0
  own : Nat → Holder
  msg : Nat → Nat → Nat := fun _ _ => 0      -- 渡している置き場とともに伝わる時計
  race : Bool := false

def upd {α} (f : Nat → α) (i : Nat) (v : α) : Nat → α := fun j => if j = i then v else f j

theorem ite_app {α β} (p : Prop) [Decidable p] (f g : α → β) (x : α) : (if p then f else g) x = if p then f x else g x := by split <;> rfl

inductive Act | touch (c b : Nat) | send (c b : Nat) | recv (c b : Nat) | free (c b : Nat)

/-- cores: コアの数。sync = false は、順序付けなしで渡すまずい設計 -/
def raced (cores : Nat) (s : State) (c b : Nat) : Bool :=
  (List.range cores).any fun d => d != c && decide (s.know c d < s.last b d)

def step (cores : Nat) (sync : Bool) (s : State) : Act → Option State
  | .touch c b =>
    if c < cores ∧ s.own b = .core c then
      some { s with clk := upd s.clk c (s.clk c + 1), last := upd s.last b (upd (s.last b) c (s.clk c + 1)),
                    know := upd s.know c (upd (s.know c) c (s.clk c + 1)), race := s.race || raced cores s c b } else none
  | .send c b =>
    if c < cores ∧ s.own b = .core c then
      some { s with own := upd s.own b .flight, msg := upd s.msg b (if sync then s.know c else fun _ => 0) } else none
  | .recv c b =>
    if c < cores ∧ s.own b = .flight then
      some { s with own := upd s.own b (.core c), know := upd s.know c (fun d => max (s.know c d) (s.msg b d)) } else none
  | .free c b =>
    if c < cores ∧ s.own b = .core c then
      some { s with own := upd s.own b .freed, race := s.race || raced cores s c b } else none

inductive Reach (cores : Nat) (sync : Bool) (own : Nat → Holder) : State → Prop
  | init : Reach cores sync own { own }
  | step {s s' a} : Reach cores sync own s → step cores sync s a = some s' → Reach cores sync own s'

structure Inv (s : State) : Prop where
  o : ∀ b c, s.own b = .core c → ∀ d, s.last b d ≤ s.know c d
  f : ∀ b, s.own b = .flight → ∀ d, s.last b d ≤ s.msg b d
  k : ∀ c d, s.know c d ≤ s.clk d
  m : ∀ b d, s.msg b d ≤ s.clk d
  r : s.race = false

theorem raced_false {cores : Nat} {s : State} {c b : Nat} (I : Inv s) (h : s.own b = .core c) : raced cores s c b = false := by
  simp only [raced, List.any_eq_false]
  intro d _
  have := I.o b c h d
  simp; intro _; omega

theorem inv_reach {cores : Nat} {own : Nat → Holder} {s : State} (r : Reach cores true own s) : Inv s := by
  induction r with
  | init => constructor <;> simp
  | @step s s' a _ h ih =>
    have rf := fun c b => raced_false (cores := cores) (s := s) (c := c) (b := b) ih
    obtain ⟨o, f, k, m, r⟩ := ih
    cases a <;> simp only [step] at h <;> split at h <;> simp at h <;> rename_i hg <;> subst h <;>
      constructor <;> (try simp only [upd]) <;>
      first
        | (simp [r, rf _ _ hg.2]; done)
        | grind
        | (simp only [ite_app, upd]; grind)

/-- 1. どんな順に渡しても、持ち主の読み書きと解放は、ほかのコアのどのアクセスとも競合しない -/
theorem race_free {cores : Nat} {own : Nat → Holder} {s : State} (r : Reach cores true own s) : s.race = false := (inv_reach r).r
/-- 2. 返した置き場には、誰も触れず、渡せず、受け取れない -/
theorem freed_dead {cores : Nat} {sync : Bool} {s : State} {b : Nat} (h : s.own b = .freed) (c : Nat) :
    step cores sync s (.touch c b) = none ∧ step cores sync s (.send c b) = none ∧
    step cores sync s (.recv c b) = none ∧ step cores sync s (.free c b) = none := by simp [step, h]

def run (cores : Nat) (sync : Bool) (s : State) : List Act → Option State
  | [] => some s | a :: as => (step cores sync s a).bind fun s' => run cores sync s' as
def isRace (o : Option State) : Bool := match o with | some s => s.race | none => false
/-- 順序付けなしで渡すと、受け取った側の読み書きも、解放も競合する -/
theorem bad_pass : isRace (run 2 false { own := fun _ => .core 1 } [.touch 1 0, .send 1 0, .recv 0 0, .touch 0 0]) = true := by decide
theorem bad_free : isRace (run 2 false { own := fun _ => .core 1 } [.touch 1 0, .send 1 0, .recv 0 0, .free 0 0]) = true := by decide
theorem good_pass : (match run 2 true { own := fun _ => .core 1 } [.touch 1 0, .send 1 0, .recv 0 0, .touch 0 0, .send 0 0, .recv 1 0, .touch 1 0,
    .send 1 0, .recv 0 0, .free 0 0] with | some s => !s.race | none => false) = true := by decide
end Own
#print axioms Own.race_free
