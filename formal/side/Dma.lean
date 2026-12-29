/-
DMA とキャッシュ 

キャッシュ線 1 本。CPU 側のコア同士はハードウェアが一貫させるので 1 つのキャッシュとみなす。
追い出し (evict) と先読み (fill) は、いつ起きてもよい。DMA は RAM だけを見る。
値は版の番号。want は、その時点で正しい中身。
-/
namespace Dma
structure Cfg where
  pre : Bool := true     -- 渡す前に clean / invalidate する
  post : Bool := true    -- DMA が書いた後、読む前に invalidate する

inductive Who | cpu | dmaRead | dmaWrite | back deriving DecidableEq   -- back: DMA が書き終え、invalidate 待ち

structure State where
  ram : Nat := 0
  line : Option Nat := none
  dirty : Bool := false
  who : Who := .cpu
  want : Nat := 0
  bad : Bool := false       -- 古い中身を読んだ

inductive Act | write (v : Nat) | read | evict | fill | toDev | fromDev | dmaRead | dmaWrite (v : Nat) | doneRead | doneWrite | inval

def clean (s : State) : State := match s.line with
  | some v => { s with ram := if s.dirty then v else s.ram, line := none, dirty := false } | none => s
def look (s : State) : Nat := s.line.getD s.ram

def step (k : Cfg) (s : State) : Act → Option State
  | .write v => if s.who = .cpu then some { s with line := some v, dirty := true, want := v } else none
  | .read => if s.who = .cpu then some { s with bad := s.bad || decide (look s ≠ s.want), line := some (look s) } else none
  | .evict => some (clean s)
  | .fill => if s.line = none then some { s with line := some s.ram, dirty := false } else none
  | .toDev => if s.who = .cpu then some { (if k.pre then clean s else s) with who := .dmaRead } else none
  | .fromDev => if s.who = .cpu then some { (if k.pre then clean s else s) with who := .dmaWrite } else none
  | .dmaRead => if s.who = .dmaRead then some { s with bad := s.bad || decide (s.ram ≠ s.want) } else none
  | .dmaWrite v => if s.who = .dmaWrite then some { s with ram := v, want := v } else none
  | .doneRead => if s.who = .dmaRead then some { s with who := .cpu } else none
  | .doneWrite => if s.who = .dmaWrite then some { s with who := if k.post then .back else .cpu } else none
  | .inval => if s.who = .back then some { s with line := none, dirty := false, who := .cpu } else none

inductive Reach (k : Cfg) : State → Prop
  | init : Reach k {}
  | step {s s' a} : Reach k s → step k s a = some s' → Reach k s'

structure Inv (s : State) : Prop where
  b : s.bad = false
  d : s.dirty = true → s.who = .cpu ∧ s.line ≠ none
  c : s.who = .cpu ∨ s.who = .dmaRead → look s = s.want
  r : s.who ≠ .cpu → s.ram = s.want
  e : s.who = .cpu → s.dirty = false → s.ram = s.want

theorem inv_reach {k : Cfg} (h1 : k.pre = true) (h2 : k.post = true) {s : State} (r : Reach k s) : Inv s := by
  induction r with
  | init => constructor <;> simp [look]
  | @step s s' a _ h ih =>
    obtain ⟨b, d, c, r, e⟩ := ih
    obtain ⟨ram, line, dirty, who, want, bad⟩ := s
    cases a <;> cases line <;> cases dirty <;> cases who <;> simp_all [step, clean, look] <;> subst h <;> constructor <;> simp_all [look]

/-- CPU も DMA も、古い中身を読まない -/
theorem fresh {k : Cfg} (h1 : k.pre = true) (h2 : k.post = true) {s : State} (r : Reach k s) : s.bad = false := (inv_reach h1 h2 r).b
def run (k : Cfg) (s : State) : List Act → Option State
  | [] => some s | a :: as => (step k s a).bind fun s' => run k s' as
def isBad (o : Option State) : Bool := match o with | some s => s.bad | none => false
/-- 書き戻さずに渡す: DMA が古い RAM を読む -/
theorem bad_out : isBad (run { pre := false } {} [.write 7, .toDev, .dmaRead]) = true := by decide
/-- 汚れた線を残して受信する: 後から追い出され、受信した中身を消す -/
theorem bad_in_dirty : isBad (run { pre := false } {} [.write 7, .fromDev, .dmaWrite 9, .evict, .doneWrite, .inval, .read]) = true := by decide
/-- 受信の後に invalidate しない: 先読みされた古い線を読む -/
theorem bad_in_stale : isBad (run { post := false } {} [.fromDev, .fill, .dmaWrite 9, .doneWrite, .read]) = true := by decide
end Dma
#print axioms Dma.fresh
