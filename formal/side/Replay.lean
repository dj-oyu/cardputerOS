import Join
import DomCounter
import Wait
/-!
Replays what the C code did (tests/host/side, and the group trace of the kernel self test) on the proved models.
Every line must be a step the model allows; a race, a wrong answer or a step out of turn ends with its line number.

  lean --run Replay.lean side N FILE       the queue between a page's scripts and core 0 (lib/web/side.c), N slots
  lean --run Replay.lean groups FILE       cores given to groups (kernel/core/resident.c)
  lean --run Replay.lean queue FILE        starts that wait for a core (the same file; times in us); several traces, with a
                                           line `--` after each but the last, get an answer each
-/
namespace Replay
open Groups (TS)

abbrev T := Dom.toy false

/-- A long run would leave a long chain of updates: the same function below n as a table.  The table is made where it is
    named (`let`), not each time that the function is asked. -/
@[noinline] def tab {α} (n : Nat) (f : Nat → α) : Array α := (Array.range n).map f
@[noinline] def at' {α} (a : Array α) (d : α) (i : Nat) : α := a.getD i d

def nPages := 8
def cfg (n : Nat) : Join.Cfg :=
  { N := n, limit := 4,
    gk := { nc := 4, nt := nPages, grp := fun t => t + 1, quota := fun _ => 1, slots := fun _ => 1, yieldable := fun _ => true } }

def tidyG (nt : Nat) (g : Groups.State) : Groups.State :=
  let core := tab 8 g.core; let st := tab nt g.st; let slot := tab nt g.slot; let due := tab nt g.due
  let serving := tab nt g.serving; let cancel := tab (nt+1) g.cancel; let freed := tab (nt+1) g.freed
  { g with core := at' core none, st := at' st .new, slot := at' slot none, due := at' due false,
           serving := at' serving false, cancel := at' cancel false, freed := at' freed false }

def tidy (s : Join.State T) : Join.State T :=
  let n := s.w.wr + 2
  let items := tab n s.items; let wrMsg := tab n s.w.wrMsg; let rdMsg := tab n s.w.rdMsg; let val := tab n s.w.val
  let tw := tab n s.w.tw; let tr := tab n s.w.tr
  let mem := tab 8 s.w.mem; let lastW := tab 8 s.w.lastW; let lastR := tab 8 s.w.lastR
  { s with
    g := tidyG nPages s.g
    items := at' items (.ask (.r ()))
    w := { s.w with wrMsg := at' wrMsg 0, rdMsg := at' rdMsg 0, mem := at' mem 0, lastW := at' lastW 0, lastR := at' lastR 0,
                    val := at' val 0, tw := at' tw 0, tr := at' tr 0, out := [] }
    e := { s.e with log := [], actual := [], issued := [], told := s.e.told.drop (s.e.told.length - 1) } }

abbrev R := Except String

def act (k : Join.Cfg) (s : Join.State T) (a : Join.Act T) (why : String) : R (Join.State T) :=
  match Join.step k s a with
  | some s' => if s'.race || s'.w.race then .error s!"{why}: a race" else .ok s'
  | none => .error s!"{why}: the model does not allow it"

def sideLine (k : Join.Cfg) (s : Join.State T) (l : List String) : R (Join.State T) := do
  let num (w : String) : R Nat := match w.toNat? with | some n => .ok n | none => .error s!"not a number: {w}"
  match l with
  | ["issue", v] => act k s (.issue (.put (← num v))) "issue"
  | ["ask"] => act k s (.ask (.r ())) "ask"
  | ["fill"] => act k s .fill "fill"
  | ["publish"] => act k s .publish "publish"
  | ["look", m] => act k (← act k s (.seeRd (← num m)) "seeRd") .look "look"
  | ["park", c] =>
    let s' ← act k s (.park (← num c)) "park"
    -- something has happened since the look: the model's JS goes on, ours is given a core again
    if Join.running s' then act k s' (.g (.yield (← num c))) "park, yield" else pure s'
  | ["yield", c] => act k s (.g (.yield (← num c))) "yield"
  | ["seeWr", n] => act k s (.seeWr (← num n)) "seeWr"
  | ["begin"] => act k s .begin "begin"
  | ["applied", "put", v] =>
    let got := s.w.got.map s.items
    let s' ← act k s .apply "apply"
    match got with
    | some (.send (.put n)) => if n = (← num v) then pure s' else throw s!"applied put {v}, sent was {n}"
    | _ => throw s!"applied put {v}, sent was something else"
  | ["applied", "ask", v] =>
    let s' ← act k s .apply "apply"
    if (show Option Nat from s'.e.box) = some (← num v) then pure s' else throw s!"answered {v}, right is {repr (show Option Nat from s'.e.box)}"
  | ["take", v] =>
    let s' ← act k s .take "take"
    if (show List Nat from s'.e.told).getLast? = some (← num v) then pure s' else throw s!"took {v}, right is {repr (show List Nat from s'.e.told).getLast?}"
  | ["app"] => act k s (.app ()) "app"
  | ["dispatch", c] => act k s (.g (.dispatch (← num c) s.e.page 0)) "dispatch"
  | ["submit"] => act k s (.g (.submit s.e.page)) "submit"
  | ["finish", c] => act k s (.g (.finish (← num c))) "finish"
  | ["halt"] => act k s .halt "halt"
  | ["open"] => act k s .open "open"
  | ["free"] => act k (← act k s (.g (.cancel (s.e.page + 1))) "cancel") .free "free"
  | ["start"] => act k s .start "start"
  | _ => throw s!"unknown: {l}"

/-- `start TASK GROUP CORE LIMIT` and `exit CORE`; first `group NUMBER QUOTA`, each once. -/
structure G where
  grp : List (Nat × Nat) := []
  quota : List (Nat × Nat) := []
  s : Groups.State := Groups.init 3

def nTasks := 512
def G.cfg (g : G) : Groups.Cfg :=
  { nc := 3, nt := nTasks, grp := fun t => (g.grp.lookup t).getD 0, quota := fun x => (g.quota.lookup x).getD 3,
    slots := fun _ => 3, yieldable := fun _ => false }

def groupLine (g : G) (l : List String) : R G := do
  let num (w : String) : R Nat := match w.toNat? with | some n => .ok n | none => .error s!"not a number: {w}"
  let go (g : G) (a : Groups.Action) (why : String) : R G :=
    match Groups.step g.cfg g.s a with | some s => .ok { g with s } | none => .error s!"{why}: the model does not allow it"
  match l with
  | ["group", n, q] => pure { g with quota := (← num n, ← num q) :: g.quota }
  | ["start", t, x, c, lim] =>
    let t ← num t; let x ← num x
    let g := { g with grp := (t, x) :: g.grp }
    let g ← go g (.setLimit (← num lim)) "limit"
    let g ← go g (.submit t) "submit"
    let some j := (List.range 3).find? (fun j => Groups.slotUsers g.cfg g.s x j = 0) | throw "no working memory"
    go g (.dispatch ((← num c) - 1) t j) "start"
  | ["exit", c] => go g (.finish ((← num c) - 1)) "exit"
  | _ => throw s!"unknown: {l}"

/-- `submit TASK KIND GRACE T` (0 a page's work, 1 `Worker`, 2 a compile), `start TASK CORE T`, `exit CORE T`, `cancel TASK T`,
    `limit N T`.  After every line but `start`, the jobs that the model has begun because of it have to follow as `start`s:
    a core that the code forgot to give, or gave to somebody else, is found at the next line. -/
structure Q where
  kinds : Array Wait.Kind := #[]
  grace : Array Nat := #[]
  s : Wait.State := Wait.init 3
  sure : List Nat := []          -- begun in the model and in the code

def far := 1000000000000000
def Q.cfg (q : Q) : Wait.Cfg :=
  let kinds := q.kinds; let grace := q.grace
  { nc := 3, nt := kinds.size, kind := fun t => kinds.getD t .page, grace := fun t => grace.getD t 0,
    quota := fun g => if g = 0 then 3 else if g = 1 then 2 else 1, P := far, L := far }

def Q.running (q : Q) : List Nat := (List.range 3).filterMap q.s.core

def Q.act (q : Q) (a : Wait.Action) (why : String) : R Q :=
  match Wait.step q.cfg q.s a with | some s => .ok { q with s } | none => .error s!"{why}: the model does not allow it"

/-- To the time t in one step: until then nothing happened -/
def Q.at (q : Q) (t : Nat) : R Q :=
  if q.s.now < t then { q with s := { q.s with now := t - 1 } }.act .tick "time" else .ok q

def Q.settled (q : Q) : R Unit :=
  match q.running.filter (!q.sure.contains ·) with
  | [] => .ok ()
  | t :: _ => .error s!"task {t} should have had a core before this"

def queueLine (q : Q) (l : List String) : R Q := do
  let num (w : String) : R Nat := match w.toNat? with | some n => .ok n | none => .error s!"not a number: {w}"
  match l with
  | ["start", t, c, at'] =>
    let q ← q.at (← num at'); let t ← num t; let c := (← num c) - 1
    let q ← if q.s.st t = .home then q.act (.offer t) "start" else pure q
    let some d := (List.range 3).find? (fun d => q.s.core d = some t) | throw s!"task {t} got a core out of turn"
    if q.sure.contains t then throw s!"task {t} begins twice"
    -- which of the free cores it is makes no difference
    let other := q.s.core c
    if d ≠ c ∧ other.any q.sure.contains then throw s!"core {c + 1} is taken"
    let core := Groups.upd (Groups.upd q.s.core d other) c (some t)
    let stamp := Groups.upd (Groups.upd q.s.stamp d (q.s.stamp c)) c (q.s.stamp d)
    pure { q with s := { q.s with core, stamp }, sure := t :: q.sure }
  | _ =>
    q.settled
    match l with
    | ["submit", t, k, g, at'] =>
      let q ← q.at (← num at'); let t ← num t
      if t ≠ q.kinds.size then throw s!"task {t} is not the next one"
      let kind ← match k with | "0" => pure Wait.Kind.page | "1" => pure .worker | "2" => pure .compile | _ => throw s!"kind {k}"
      { q with kinds := q.kinds.push kind, grace := q.grace.push (← num g) }.act (.submit t) "submit"
    | ["exit", c, at'] =>
      let q ← q.at (← num at'); let c := (← num c) - 1
      let gone := q.s.core c
      let q ← q.act (.finish c) "exit"
      pure { q with sure := q.sure.filter (some · ≠ gone) }
    | ["cancel", t, at'] => (← q.at (← num at')).act (.cancel (← num t)) "cancel"
    | ["limit", n, at'] => (← q.at (← num at')).act (.setLimit (← num n)) "limit"
    | _ => throw s!"unknown: {l}"

def tidyQ (q : Q) : Q :=
  let s := q.s; let n := q.kinds.size
  let core := tab 3 s.core; let st := tab n s.st; let due := tab n s.due; let stamp := tab 3 s.stamp; let opened := tab 3 s.opened
  { q with s := { s with core := at' core none, st := at' st .new, due := at' due 0, stamp := at' stamp 0, opened := at' opened 0 } }

def play {σ} (lines : Array String) (init : σ) (line : σ → List String → R σ) (tidy : σ → σ) (last : σ → R Unit := fun _ => .ok ()) : IO UInt32 := do
  let mut s := init
  let mut n := 0
  for l in lines do
    n := n + 1
    let w := (l.trimAscii.toString.splitOn " ").filter (· ≠ "")
    if w.isEmpty then continue
    match line s w with
    | .ok s' => s := if n % 32 = 0 then tidy s' else s'
    | .error e =>
      IO.println s!"line {n} \"{l.trimAscii}\": {e}"
      return 1
  if let .error e := last s then
    IO.println s!"at the end: {e}"
    return 1
  if n = 0 then
    IO.eprintln "an empty trace"
    return 1
  IO.println s!"{n} steps, all allowed by the model"
  return 0

end Replay

def main (a : List String) : IO UInt32 := do
  match a with
  | ["side", n, f] =>
    let k := Replay.cfg n.toNat!
    Replay.play (← IO.FS.lines f) (Join.init Replay.T k (.r ())) (Replay.sideLine k) Replay.tidy
  | ["groups", f] =>
    Replay.play (← IO.FS.lines f) ({} : Replay.G) Replay.groupLine fun g => { g with s := Replay.tidyG Replay.nTasks g.s }
  | ["queue", f] =>
    let mut rc := 0
    let mut part := #[]
    for l in (← IO.FS.lines f).push "--" do
      if l ≠ "--" then part := part.push l
      else
        rc := max rc (← Replay.play part ({} : Replay.Q) Replay.queueLine Replay.tidyQ Replay.Q.settled)
        part := #[]
    return rc
  | _ => IO.eprintln "Replay.lean side N FILE | groups FILE | queue FILE"; return 2
