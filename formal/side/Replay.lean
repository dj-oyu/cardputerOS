import Join
import DomCounter
import Wait
import SchedNow
import Std.Data.HashMap
/-!
Replays what the C code did (tests/host/side, and the group trace of the kernel self test) on the proved models.
Every line must be a step the model allows; a race, a wrong answer or a step out of turn ends with its line number.

  lean --run Replay.lean side N FILE       the queue between a page's scripts and core 0 (lib/web/side.c), N slots
  lean --run Replay.lean groups FILE       cores given to groups (kernel/core/resident.c)
  lean --run Replay.lean queue FILE        starts that wait for a core (the same file; times in us); several traces, with a
                                           line `--` after each but the last, get an answer each
  lean --run Replay.lean sched FILE        the scheduler of core 0 (kernel/core/runq.h), several traces like queue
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
    `limit N T`, `want TASK T` (a page was told to give its core back).  After every line but `start`, the jobs that the model has begun because of it have to follow as `start`s:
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
    | ["want", t, at'] =>
      let q ← q.at (← num at')
      if Wait.asked q.cfg q.s then pure q else throw s!"task {t} was asked for its core, and nobody needs one"
    | ["cancel", t, at'] => (← q.at (← num at')).act (.cancel (← num t)) "cancel"
    | ["limit", n, at'] => (← q.at (← num at')).act (.setLimit (← num n)) "limit"
    | _ => throw s!"unknown: {l}"

def tidyQ (q : Q) : Q :=
  let s := q.s; let n := q.kinds.size
  let core := tab 3 s.core; let st := tab n s.st; let due := tab n s.due; let stamp := tab 3 s.stamp; let opened := tab 3 s.opened
  { q with s := { s with core := at' core none, st := at' st .new, due := at' due 0, stamp := at' stamp 0, opened := at' opened 0 } }

/-- One line for each `Sched.Action`; threads and queues are named by their addresses.  First `boot THREAD PRIO`.
    What the code did (`ready`, `pick`, `stay`, `give`) has to be what the model does with the same past. -/
structure S where
  s : Option Sched.State := none
  threads : Std.HashMap String Nat := {}
  queues : Std.HashMap String Nat := {}

def Sched.at' : Sched.Pl → String
  | .none => "never made" | .run => "running" | .ready => "ready" | .blocked _ => "waiting" | .sleeping => "sleeping" | .owe => "woken" | .dead => "dead"

def S.name (x : S) (t : Nat) : String := ((x.threads.toList.find? (·.2 = t)).map (·.1)).getD "?"

def S.why (x : S) (s : Sched.State) (a : Sched.Action) : String :=
  let who (l : List Nat) := " ".intercalate (l.map x.name)
  match a, s.owe with
  | .ready t _ m, u :: _ => if t = u then s!"timed out: {m} is wrong" else s!"{x.name u} is the next to become ready"
  | .ready t _ _, [] => s!"nobody woke it, it is {Sched.at' (s.pl t)}"
  | _, _ :: _ => s!"forgotten: {who s.owe}"
  | .prio t p, [] => match s.said with
    | [] => s!"the priority of {x.name t} is right, {s.prio t}, not {p}"
    | (u, q) :: _ => s!"it is {x.name u} that gets the priority {q}"
  | .pick now r, [] =>
    if s.said ≠ [] then s!"the priority of {who (s.said.map (·.1))} should have changed"
    else if s.run ≠ none then "somebody runs already"
    else if s.looked = false ∧ s.slp ≠ [] then "did not look who has slept enough"
    else if s.slp ≠ [] ∧ s.armed ≠ Sched.head s then s!"the timer is set to {s.armed}, right is {Sched.head s}"
    else s!"right is {((Sched.choose s now).map x.name).getD "nobody"}, not {(r.map x.name).getD "nobody"}"
  | .stay _, [] => "somebody else should run"
  | .give _, [] => "nobody else should run"
  | .ask _ r, [] => s!"{r} is the wrong answer"
  | .abort _, [] => "it waits for a mutex"
  | .exit, [] => "ends with a mutex"
  | _, [] => if s.said ≠ [] then s!"the priority of {who (s.said.map (·.1))} should have changed" else "the model does not allow it"

/-- The real state of the code (runq.h, look_...), between two steps: a line each for what it has in its queues and threads. -/
def S.look (x : S) (l : List String) : R S := do
  let num (w : String) : R Nat := match w.toNat? with | some n => .ok n | none => .error s!"not a number: {w}"
  let some s := x.s | throw "before boot"
  let thread (w : String) : R Nat := match x.threads[w]? with | some t => .ok t | none => .error s!"the model does not know {w}"
  let queue (w : String) : R Nat := match x.queues[w]? with | some q => .ok q | none => .error s!"the model does not know {w}"
  let same {α} [BEq α] [Repr α] (what : String) (code model : α) : R Unit :=
    if code == model then .ok () else .error s!"in the code {what} is {reprStr code}, right is {reprStr model}"
  let list (k : Nat) := if k = Sched.levels then s.slp else s.ready k
  if s.owe ≠ [] ∨ s.said ≠ [] then throw "in the middle of a step"
  match l with
  | ["is", t, n] =>
    let t ← thread t; let n ← num n
    same "the place" (match n % 16 with | 0 => "ready" | 1 => "waiting" | 2 => "sleeping" | 9 => "running" | _ => "?") (Sched.at' (s.pl t))
    same "the priority" (n / 16 % 16) (s.prio t); same "the base priority" (n / 256 % 16) (s.base t)
    same "hog" (n / 4096 % 2 = 1 : Bool) (s.hog t); same "timed out" (n / 65536 % 2 = 1 : Bool) (s.tmo t)
  | ["until", t, w] => same "the deadline" (some (← num w)) (s.wake (← thread t))
  | ["in", t, i, q] => same "the place in the queue" (some (← thread t)) ((s.wait (← queue q))[← num i]?)
  | ["for", t, m] =>
    let t ← thread t
    same "the wait for a mutex" (m != "-") (s.lock t)
    if m ≠ "-" then same "in the queue" true ((s.wait (← queue m)).contains t)
  | ["owns", t, d, m] => let m ← queue m; same "the owner" (some (← thread t)) (s.owner m); same "the depth" (← num d) (s.depth m)
  | ["holds", t, n] => same "the number of mutexes" (← num n) (s.held (← thread t)).length
  | ["threads", n] => same "the number of threads" (← num n) ((List.range x.threads.size).filter fun t => s.pl t ≠ .none ∧ s.pl t ≠ .dead).length
  | ["queue", k, n] => same s!"the length of queue {k}" (← num n) (list (← num k)).length
  | ["place", t, k, i] => same s!"queue {k} at {i}" (some (← thread t)) ((list (← num k))[← num i]?)
  | _ => throw s!"unknown: {l}"
  return x

def schedLine (x : S) (l : List String) : R S := do
  let num (w : String) : R Nat := match w.toNat? with | some n => .ok n | none => .error s!"not a number: {w}"
  let date (w : String) : R (Option Nat) := if w = "-" then pure none else return some (← num w)
  let thread (x : S) (w : String) : S × Nat :=
    match x.threads[w]? with | some t => (x, t) | none => let t := x.threads.size; ({ x with threads := x.threads.insert w t }, t)
  let queue (x : S) (w : String) : S × Nat :=
    match x.queues[w]? with | some q => (x, q) | none => let q := x.queues.size; ({ x with queues := x.queues.insert w q }, q)
  let go (x : S) (a : Sched.Action) : R S :=
    match x.s with
    | none => .error "before boot"
    | some s => match Sched.step Sched.today s a with | some s' => .ok { x with s := some s' } | none => .error (x.why s a)
  match l with
  | ["boot", t, p] => let (x, _) := thread x t; pure { x with s := some (Sched.init (← num p)) }
  | ["new", t, p] => let (x, t) := thread x t; go x (.new t (← num p))
  | ["ready", t, at', m] => let (x, t) := thread x t; go x (.ready t (← num at') (m = "1"))
  | ["block", q, d] => let (x, q) := queue x q; go x (.block q (← date d))
  | ["sleep", d] => go x (.sleep (← num d))
  | ["exit"] => go x .exit
  | ["one", q] => let (x, q) := queue x q; go x (.one q)
  | ["all", q] => let (x, q) := queue x q; go x (.all q)
  | ["abort", t] => let (x, t) := thread x t; go x (.abort t)
  | ["late", n] => go x (.late (← num n))
  | ["give", n] => go x (.give (← num n))
  | ["stay", n] => go x (.stay (← num n))
  | ["ask", n, r] => go x (.ask (← num n) (r = "1"))
  | ["kick"] => go x .kick
  | ["prio", t, p] => let (x, t) := thread x t; go x (.prio t (← num p))
  | ["base", t, p] => let (x, t) := thread x t; go x (.base t (← num p))
  | ["take", q] => let (x, q) := queue x q; go x (.take q)
  | ["again", q] => let (x, q) := queue x q; go x (.again q)
  | ["busy", q] => let (x, q) := queue x q; go x (.busy q)
  | ["wait", q] => let (x, q) := queue x q; go x (.wait q)
  | ["unlock", q] => let (x, q) := queue x q; go x (.unlock q)
  | ["hog", b] => go x (.hog (b = "1"))
  | ["pick", n, "-"] => go x (.pick (← num n) none)
  | ["pick", n, t] => let (x, t) := thread x t; go x (.pick (← num n) (some t))
  | ["arm", d] => go x (.arm (← date d))
  | ["fired"] => go x .fired
  | "is" :: _ | "until" :: _ | "in" :: _ | "for" :: _ | "owns" :: _ | "holds" :: _ | "threads" :: _ | "queue" :: _ | "place" :: _ => x.look l
  | _ => throw s!"unknown: {l}"

def tidyS (x : S) : S :=
  match x.s with
  | none => x
  | some s =>
    let n := x.threads.size
    let pl := tab n s.pl; let prio := tab n s.prio; let hog := tab n s.hog; let since := tab n s.since; let wake := tab n s.wake
    let base := tab n s.base; let held := tab n s.held; let lock := tab n s.lock
    let owner := tab x.queues.size s.owner; let depth := tab x.queues.size s.depth
    let tmo := tab n s.tmo; let ready := tab 4 s.ready; let wait := tab x.queues.size s.wait
    { x with s := some { s with pl := at' pl .none, prio := at' prio 0, hog := at' hog false, since := at' since 0, wake := at' wake none,
                                tmo := at' tmo false, ready := at' ready [], wait := at' wait [],
                                base := at' base 0, held := at' held [], lock := at' lock false, owner := at' owner none, depth := at' depth 0 } }

/-- Somebody woken and then forgotten in the last line of all -/
def S.last (x : S) : R Unit :=
  match x.s with
  | some s => if s.owe = [] then .ok () else .error s!"forgotten: {" ".intercalate (s.owe.map x.name)}"
  | none => .error "no boot"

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
  | ["sched", f] =>
    let mut rc := 0
    let mut part := #[]
    for l in (← IO.FS.lines f).push "--" do
      if l ≠ "--" then part := part.push l
      else
        rc := max rc (← Replay.play part ({} : Replay.S) Replay.schedLine Replay.tidyS Replay.S.last)
        part := #[]
    return rc
  | _ => IO.eprintln "Replay.lean side N FILE | groups FILE | queue FILE | sched FILE"; return 2
