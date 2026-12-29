import Safety
/-!
# ワーカーコアの待ち行列と締め切り: モデル

`Model` は「どの順に渡しても壊れない」ことを扱う。ここでは「いつ、誰に渡すか」を決める。

* **待つ仕事** (`Worker`、コンパイル): コアがなければ待ち行列に並ぶ。締め切り = 頼んだ時刻 + 猶予。
* **あれば使う仕事** (ページの JS と描画、画像、ELF アプリ、構文解析): 並ばない。コアがなければコア 0 で進む (`home`)。
  構文解析の他は、途中で返せる。モデルではこれらをみな `page` と呼ぶ。

1 つの Action は、ロックを持って行う 1 回の処理にあたる。コアや枠が空く処理は、終わる前に
`fill` で待ち行列を見る。空いたワーカーが自分で行い、コア 0 を待たない。
時刻は整数で進む。ページの JS は `P` 以内に確認点へ来て、構文解析は `L` 以内に終わるとする。
どちらも実機で測る値で、ここでは仮定である。タイマーと切り替えの遅れは含まない。
短い並列計算 (`cz_parallel_for`) は 1 項目 5 ms 以下の遅れとして別に数える。
-/
namespace Wait
open Groups (cnt upd cnt_one cnt_congr cnt_lt cnt_pos)

inductive Kind | page | parse | worker | compile
  deriving DecidableEq, Repr
/-- あれば使う仕事 -/
def Kind.opp : Kind → Bool
  | .page | .parse => true
  | _ => false
def Kind.grp : Kind → Nat
  | .page | .parse => 0
  | .worker => 1
  | .compile => 2

inductive TS | new | waiting | running | home | done
  deriving DecidableEq, Repr

structure Cfg where
  nc : Nat                    -- ワーカーの数
  nt : Nat
  kind : Nat → Kind
  grace : Nat → Nat           -- 猶予
  quota : Nat → Nat           -- 組ごとのコアの上限 (0: Web、1: Worker、2: コンパイル)
  P : Nat
  L : Nat
  -- 以下は「まずい設計」のスイッチ。正しい設計ではすべて false
  relative : Bool := false    -- 締め切りではなく猶予の短さで選ぶ
  noAsk : Bool := false       -- ページの JS に返却を求めない
  noFill : Bool := false      -- 空いたワーカーが行列を見ずに眠る
  blindAsk : Bool := false    -- 自分の組の枠がなくて待つ仕事のためにも返却を求める
  underLimit : Bool := false  -- コンパイルも電源管理の上限を超えない
  noCut : Bool := false       -- 電源管理が上限を下げても、動いているものに返却を求めない

structure Good (k : Cfg) : Prop where
  a : k.relative = false
  b : k.noAsk = false
  c : k.noFill = false
  d : k.blindAsk = false
  e : k.underLimit = false
  f : k.noCut = false

structure State where
  now : Nat
  core : Nat → Option Nat
  st : Nat → TS
  due : Nat → Nat             -- 締め切り (絶対時刻)
  stamp : Nat → Nat           -- コアごと: 仕事を始めたか、最後に確認点へ来た時刻
  opened : Nat → Nat          -- 組ごと: 埋まっていた枠が最後に空いた時刻 (証明のためだけの値)
  limit : Nat                 -- 電源管理が許すワーカーの数

def init (limit : Nat) : State :=
  { now := 0, core := fun _ => none, st := fun _ => .new, due := fun _ => 0, stamp := fun _ => 0, opened := fun _ => 0, limit }

def Cfg.g (k : Cfg) (t : Nat) : Nat := (k.kind t).grp
def Cfg.bound (k : Cfg) (t : Nat) : Nat := match k.kind t with | .page => k.P | _ => k.L

def inGrp (k : Cfg) (s : State) (g c : Nat) : Bool := match s.core c with | some t => decide (k.g t = g) | none => false
def used (k : Cfg) (s : State) (g : Nat) : Nat := cnt k.nc (inGrp k s g)
def busy (k : Cfg) (s : State) : Nat := cnt k.nc fun c => (s.core c).isSome

/-- 締め切りを過ぎたコンパイルだけは、電源管理の上限を超えて 1 コア使える -/
def lim (k : Cfg) (s : State) (t : Nat) : Nat :=
  if k.kind t = .compile ∧ s.due t ≤ s.now ∧ k.underLimit = false then k.nc else s.limit
def hasRoom (k : Cfg) (s : State) (t : Nat) : Prop := used k s (k.g t) < k.quota (k.g t)
instance (k : Cfg) (s : State) (t : Nat) : Decidable (hasRoom k s t) := by unfold hasRoom; infer_instance
def fits (k : Cfg) (s : State) (t : Nat) : Prop := hasRoom k s t ∧ busy k s < lim k s t
instance (k : Cfg) (s : State) (t : Nat) : Decidable (fits k s t) := by unfold fits; infer_instance
def ready (k : Cfg) (s : State) (t : Nat) : Bool := decide (s.st t = .waiting ∧ fits k s t)

/-- p を満たすもののうち key が最小のもの。同点なら番号の小さいもの -/
def best (p : Nat → Bool) (key : Nat → Nat) : Nat → Option Nat
  | 0 => none
  | n+1 => match best p key n with
    | some u => if p n = true ∧ key n < key u then some n else some u
    | none => if p n = true then some n else none

/-- 空いているコア (番号の大きい方から: `cz_parallel_for` は小さい方から使う) -/
def top (s : State) : Nat → Option Nat
  | 0 => none
  | n+1 => if s.core n = none then some n else top s n

def next (k : Cfg) (s : State) : Option Nat := best (ready k s) (if k.relative then k.grace else s.due) k.nt

def put (s : State) (c t : Nat) : State :=
  { s with core := upd s.core c (some t), st := upd s.st t .running, stamp := upd s.stamp c s.now }

/-- 空きがあり、始められる仕事が待っている限り、締め切りの早い順に渡す -/
def fill (k : Cfg) : Nat → State → State
  | 0, s => s
  | n+1, s => match next k s, top s k.nc with
    | some t, some c => fill k n (put s c t)
    | _, _ => s

/-- コア c の仕事 t が離れる -/
def leave (k : Cfg) (s : State) (c t : Nat) (v : TS) : State :=
  { s with core := upd s.core c none, st := upd s.st t v,
           opened := if hasRoom k s t then s.opened else upd s.opened (k.g t) s.now }

def released (k : Cfg) (s : State) : State := if k.noFill then s else fill k k.nc s

/-- ページの JS は返すべきか: 上限より多くのコアが使われているか、自分の組に枠があるのに、締め切りを過ぎて待つ仕事がある -/
def asked (k : Cfg) (s : State) : Prop :=
  k.noAsk = false ∧ ((k.noCut = false ∧ s.limit < busy k s) ∨ ∃ u, u < k.nt ∧ s.st u = .waiting ∧ (k.blindAsk = true ∨ hasRoom k s u) ∧ s.due u ≤ s.now)
instance decEx (n : Nat) (p : Nat → Prop) [DecidablePred p] : Decidable (∃ u, u < n ∧ p u) :=
  decidable_of_iff (∃ u ∈ List.range n, p u) (by simp)
instance (k : Cfg) (s : State) : Decidable (asked k s) := by unfold asked; infer_instance

/-- 時刻が進めるのは、確認点に来る約束と、終わる約束が守られている間だけ -/
def onTime (k : Cfg) (s : State) (c : Nat) : Bool :=
  match s.core c with
  | some t => !(k.kind t).opp || decide (s.now < s.stamp c + k.bound t)
  | none => true

inductive Action
  | submit (t : Nat)
  | offer (t : Nat)           -- コア 0 で進む仕事が、確認点で空きコアへ移ろうとする
  | check (c : Nat)           -- コア c のページの JS が確認点に来た
  | away (c : Nat)            -- ページの JS が DOM の操作などで自分から離れた
  | finish (c : Nat)
  | cancel (t : Nat)          -- 始まっていない仕事をやめる
  | setLimit (n : Nat)
  | tick
  deriving Repr

def step (k : Cfg) (s : State) : Action → Option State
  | .submit t =>
    if t < k.nt ∧ s.st t = .new then
      if (k.kind t).opp then some { s with st := upd s.st t .home }
      else some (fill k k.nc { s with st := upd s.st t .waiting, due := upd s.due t (s.now + k.grace t) })
    else none
  | .offer t =>
    if t < k.nt ∧ (k.kind t).opp = true ∧ s.st t = .home ∧ fits k s t then (top s k.nc).map fun c => put s c t else none
  | .check c =>
    match s.core c with
    | some t => if k.kind t = .page then
        if asked k s then some (released k (leave k s c t .home)) else some { s with stamp := upd s.stamp c s.now }
      else none
    | none => none
  | .away c =>
    match s.core c with
    | some t => if k.kind t = .page then some (released k (leave k s c t .home)) else none
    | none => none
  | .finish c =>
    match s.core c with
    | some t => some (released k (leave k s c t .done))
    | none => none
  | .cancel t => if s.st t = .waiting ∨ s.st t = .home then some { s with st := upd s.st t .done } else none
  | .setLimit n => if n ≤ k.nc then some (fill k k.nc { s with limit := n }) else none
  | .tick => if (List.range k.nc).all (onTime k s) then some (fill k k.nc { s with now := s.now + 1 }) else none

inductive Reach (k : Cfg) (n : Nat) : State → Prop
  | init : Reach k n (init n)
  | step {s s' a} : Reach k n s → step k s a = some s' → Reach k n s'

def run (k : Cfg) (s : State) : List Action → Option State
  | [] => some s
  | a :: as => (step k s a).bind fun s' => run k s' as

/-! ## 補題 -/

theorem best_some {p : Nat → Bool} {key : Nat → Nat} : ∀ {n t : Nat}, best p key n = some t →
    t < n ∧ p t = true ∧ ∀ u, u < n → p u = true → key t ≤ key u := by
  intro n
  induction n with
  | zero => intro t h; simp [best] at h
  | succ n ih =>
    intro t h
    simp only [best] at h
    split at h
    · rename_i u hu
      obtain ⟨h1, h2, h3⟩ := ih hu
      split at h <;> cases h
      · rename_i hn
        refine ⟨by omega, hn.1, fun v hv hp => ?_⟩
        by_cases e : v = n
        · subst e; omega
        · have := h3 v (by omega) hp; omega
      · rename_i hn
        refine ⟨by omega, h2, fun v hv hp => ?_⟩
        by_cases e : v = n
        · subst e
          have : ¬ key v < key t := fun x => hn ⟨hp, x⟩
          omega
        · exact h3 v (by omega) hp
    · rename_i hu
      split at h <;> cases h
      rename_i hn
      refine ⟨by omega, hn, fun v hv hp => ?_⟩
      by_cases e : v = n
      · subst e; omega
      · exfalso
        have key' : ∀ m, best p key m = none → ∀ v, v < m → p v = false := by
          intro m
          induction m with
          | zero => intro _ v hv; omega
          | succ m im =>
            intro h v hv
            simp only [best] at h
            split at h
            · split at h <;> cases h
            · rename_i hm
              split at h
              · cases h
              · rename_i hq
                by_cases e : v = m
                · subst e; simpa using hq
                · exact im hm v (by omega)
        have := key' _ hu v (by omega)
        simp [hp] at this

theorem best_none {p : Nat → Bool} {key : Nat → Nat} : ∀ {n : Nat}, best p key n = none → ∀ u, u < n → p u = false := by
  intro n
  induction n with
  | zero => intro _ u hu; omega
  | succ n ih =>
    intro h u hu
    simp only [best] at h
    split at h
    · split at h <;> cases h
    · rename_i hn
      split at h
      · cases h
      · rename_i hq
        by_cases e : u = n
        · subst e; simpa using hq
        · exact ih hn u (by omega)

theorem top_some {s : State} : ∀ {n c : Nat}, top s n = some c → c < n ∧ s.core c = none := by
  intro n
  induction n with
  | zero => intro c h; simp [top] at h
  | succ n ih =>
    intro c h
    simp only [top] at h
    split at h
    · cases h; exact ⟨by omega, by assumption⟩
    · have := ih h; exact ⟨by omega, this.2⟩

theorem top_none {s : State} : ∀ {n : Nat}, top s n = none → ∀ c, c < n → (s.core c).isSome = true := by
  intro n
  induction n with
  | zero => intro _ c hc; omega
  | succ n ih =>
    intro h c hc
    simp only [top] at h
    split at h
    · cases h
    · rename_i hn
      by_cases e : c = n
      · subst e; cases h' : s.core c <;> simp_all
      · exact ih h c (by omega)

theorem cnt_full {n : Nat} {p : Nat → Bool} (h : ∀ i, i < n → p i = true) : cnt n p = n := by
  have : ¬ cnt n p < n := fun x => by obtain ⟨i, hi, hp⟩ := cnt_lt x; simp [h i hi] at hp
  have le : ∀ m, cnt m p ≤ m := by
    intro m; induction m with
    | zero => simp [cnt]
    | succ m ih => simp only [cnt]; split <;> omega
  have := le n; omega

/-- 空いたコア c に t を渡すと、使用中が 1 増え、t の組だけ 1 増える -/
theorem busy_put (k : Cfg) {s : State} {c t : Nat} (hc : c < k.nc) (h : s.core c = none) : busy k (put s c t) = busy k s + 1 := by
  have := cnt_one (n := k.nc) (p := fun d => ((put s c t).core d).isSome) (q := fun d => (s.core d).isSome) c hc
    (by intro j hj; simp [put, upd, hj])
  simp [put, upd, h] at this
  simpa [busy, put, upd] using this
theorem used_put (k : Cfg) {s : State} {c t : Nat} (hc : c < k.nc) (h : s.core c = none) (g : Nat) :
    used k (put s c t) g = used k s g + if k.g t = g then 1 else 0 := by
  have := cnt_one (n := k.nc) (p := inGrp k (put s c t) g) (q := inGrp k s g) c hc
    (by intro j hj; simp [inGrp, put, upd, hj])
  have a : inGrp k (put s c t) g c = decide (k.g t = g) := by simp [inGrp, put, upd]
  have b : inGrp k s g c = false := by simp [inGrp, h]
  rw [a, b] at this
  simp only [decide_eq_true_eq] at this
  simpa [used] using this
theorem busy_leave (k : Cfg) {s : State} {c t : Nat} {v : TS} (hc : c < k.nc) (h : s.core c = some t) :
    busy k (leave k s c t v) + 1 = busy k s := by
  have := cnt_one (n := k.nc) (p := fun d => ((leave k s c t v).core d).isSome) (q := fun d => (s.core d).isSome) c hc
    (by intro j hj; simp [leave, upd, hj])
  simp [leave, upd, h] at this
  simpa [busy, leave, upd] using this
theorem used_leave (k : Cfg) {s : State} {c t : Nat} {v : TS} (hc : c < k.nc) (h : s.core c = some t) (g : Nat) :
    used k (leave k s c t v) g + (if k.g t = g then 1 else 0) = used k s g := by
  have := cnt_one (n := k.nc) (p := inGrp k (leave k s c t v) g) (q := inGrp k s g) c hc
    (by intro j hj; simp [inGrp, leave, upd, hj])
  have a : inGrp k (leave k s c t v) g c = false := by simp [inGrp, leave, upd]
  have b : inGrp k s g c = decide (k.g t = g) := by simp [inGrp, h]
  rw [a, b] at this
  simp only [decide_eq_true_eq] at this
  simpa [used] using this

end Wait
