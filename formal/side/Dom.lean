/-
DOM 依頼の手順のモデル 

JS (別コア) は操作を手元 (loc) にため、列 (queue) へ順に送る。描画側 (コア 0) は先頭から 1 つずつ行う。
答えが要る操作 (ask) は同じ列に並び、JS は答えが来るまで待つ。答えの要らない書き込み (issue) は、
JS が自分の知識 (sh) から答えを予想して先へ進む。アプリの操作 (スクロール、フォーム、描画) は
描画側でいつ割り込んでもよい。切り離された JS も、気づくまでは依頼を送り続けてよい。
-/
namespace Dom

/-- 文書。W: 書き込み、R: 問い合わせ (レイアウトのやり直しで文書が変わってよい)、A: アプリの操作。
    V は、書き込みの答えを決める部分 (木の形、節の種類、次の番号)。 -/
structure Sys where
  (D W R A V X : Type)
  d0 : D
  wr : D → W → D
  wa : D → W → X
  rd : D → R → D
  ra : D → R → X
  ap : D → A → D
  aa : D → A → X
  view : D → V
  vw : V → W → V
  va : V → W → X

/-- 設計が頼る条件 -/
structure Lawful (S : Sys) : Prop where
  hw : ∀ d w, S.view (S.wr d w) = S.vw (S.view d) w
  ha : ∀ d w, S.wa d w = S.va (S.view d) w
  hr : ∀ d r, S.view (S.rd d r) = S.view d       -- 問い合わせは V を変えない
  hp : ∀ d a, S.view (S.ap d a) = S.view d       -- アプリの操作も V を変えない

inductive Op (S : Sys) | w (x : S.W) | r (x : S.R)
variable {S : Sys}
def Op.next (d : S.D) : Op S → S.D | .w x => S.wr d x | .r x => S.rd d x
def Op.ans (d : S.D) : Op S → S.X | .w x => S.wa d x | .r x => S.ra d x
def Op.vnext (v : S.V) : Op S → S.V | .w x => S.vw v x | .r _ => v

inductive Item (S : Sys) | send (x : S.W) | ask (o : Op S)
def Item.op : Item S → Op S | .send x => .w x | .ask o => o

inductive Ev (S : Sys) | js (o : Op S) | app (a : S.A)

inductive Phase | idle | wait | replied deriving DecidableEq

/-- まずい設計のスイッチ -/
structure Cfg where
  cap : Nat
  jump : Bool := false        -- 問い合わせが、たまった書き込みを追い越す
  sharedBox : Bool := false   -- 答えの置き場をアプリの操作と共用する (今の E.dom.text)
  openEarly : Bool := false   -- JS を切り離す前に次のページを開く
  freeEarly : Bool := false   -- 描画側が読んでいる間に JS のメモリを返す

structure State (S : Sys) where
  -- 描画側
  ep : Nat
  doc : S.D
  log : List (Nat × Ev S)     -- 行った順の記録 (JS の操作には、その JS のページ番号)
  actual : List S.X           -- JS の操作に実際に出した答え
  reading : Bool              -- JS のメモリを読んでいる最中
  -- JS
  page : Nat
  live : Bool                 -- 描画側とつながっている
  freed : Bool
  loc : List (Item S)
  queue : List (Item S)
  sh : S.V
  phase : Phase
  box : Option S.X
  issued : List (Op S)        -- スクリプトが頼んだ順
  told : List S.X             -- スクリプトが受け取った (または予想した) 答え

def init (S : Sys) : State S :=
  { ep := 0, doc := S.d0, log := [], actual := [], reading := false, page := 0, live := true, freed := false,
    loc := [], queue := [], sh := S.view S.d0, phase := .idle, box := none, issued := [], told := [] }

inductive Act (S : Sys)
  | issue (x : S.W)     -- 答えを待たない書き込み
  | ask (o : Op S)      -- 答えを待つ操作
  | push                -- 手元の先頭を列へ
  | take                -- 答えを受け取る
  | begin | apply       -- 描画側が先頭を読み始める / 行う
  | app (a : S.A)
  | halt                -- JS を切り離す
  | open                -- 次のページ
  | start               -- 次のページの JS
  | free

def step (k : Cfg) (s : State S) : Act S → Option (State S)
  | .issue x =>
    if s.phase = .idle then
      some { s with loc := s.loc ++ [.send x], sh := S.vw s.sh x, issued := s.issued ++ [.w x], told := s.told ++ [S.va s.sh x] }
    else none
  | .ask o =>
    if s.phase = .idle then
      if k.jump then some { s with queue := .ask o :: s.queue, sh := o.vnext s.sh, issued := s.issued ++ [o], phase := .wait }
      else some { s with loc := s.loc ++ [.ask o], sh := o.vnext s.sh, issued := s.issued ++ [o], phase := .wait }
    else none
  | .push =>
    match s.loc with
    | i :: l => if s.queue.length < k.cap then some { s with loc := l, queue := s.queue ++ [i] } else none
    | [] => none
  | .take =>
    match s.phase, s.box with
    | .replied, some x => some { s with phase := .idle, box := none, told := s.told ++ [x] }
    | _, _ => none
  | .begin => if s.queue ≠ [] ∧ s.live ∧ s.reading = false then some { s with reading := true } else none
  | .apply =>
    match s.queue with
    | i :: q =>
      if s.reading then
        some { s with
          queue := q, reading := false, doc := i.op.next s.doc, log := s.log ++ [(s.page, .js i.op)],
          actual := s.actual ++ [i.op.ans s.doc],
          phase := (match i with | .ask _ => .replied | .send _ => s.phase),
          box := (match i with | .ask o => some (o.ans s.doc) | .send _ => s.box) }
      else none
    | [] => none
  | .app a =>
    some { s with doc := S.ap s.doc a, log := s.log ++ [(s.ep, .app a)],
                  box := if k.sharedBox ∧ s.box.isSome then some (S.aa s.doc a) else s.box }
  | .halt => some { s with live := false }
  | .open =>
    if s.reading = false ∧ (s.live = false ∨ k.openEarly) then
      some { s with ep := s.ep + 1, doc := S.d0, log := [], actual := [] } else none
  | .start =>
    if s.live = false ∧ s.reading = false ∧ s.page < s.ep then
      some { s with page := s.ep, live := true, freed := false, loc := [], queue := [], sh := S.view S.d0,
                    phase := .idle, box := none, issued := [], told := [] } else none
  | .free =>
    if s.live = false ∧ (s.reading = false ∨ k.freeEarly) then some { s with freed := true } else none

inductive Reach (S : Sys) (k : Cfg) : State S → Prop
  | init : Reach S k (init S)
  | step {s s' a} : Reach S k s → step k s a = some s' → Reach S k s'

def run (k : Cfg) (s : State S) : List (Act S) → Option (State S)
  | [] => some s
  | a :: as => (step k s a).bind fun s' => run k s' as

/-- 記録を 1 スレッドで順に行ったときの、文書と答え -/
def serial (d : S.D) : List (Nat × Ev S) → S.D × List S.X
  | [] => (d, [])
  | (_, .app a) :: l => serial (S.ap d a) l
  | (_, .js o) :: l => let r := serial (o.next d) l; (r.1, o.ans d :: r.2)

def jsOf (l : List (Nat × Ev S)) : List (Op S) := l.filterMap fun e => match e.2 with | .js o => some o | .app _ => none

end Dom
