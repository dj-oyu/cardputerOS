import Join
import DomCounter
namespace Join
variable {S : Dom.Sys}
theorem Good.dom {k : Cfg} (G : Good k) : Dom.Good k.dom := ⟨rfl, rfl, rfl, G.b⟩

section
variable {k : Cfg} (G : Good k) {o : Dom.Op S} {s : State S} (r : Reach S k o s)
include G r

/-- 1. 結合した設計のどの状態も、DOM の手順のモデルで起こりうる状態。Dom の結果は全部そのまま使える -/
theorem refines : Dom.Reach S k.dom (abs s) := (inv_reach G r).dr

/-- 2. 列、JS のメモリ、解放、別のコアでの再開のどれにも競合がない -/
theorem race_free : s.w.race = false ∧ s.race = false :=
  ⟨Weak.race_free (k := k.weak) rfl rfl (inv_reach G r).wr, (inv_reach G r).rc⟩

/-- 3. 弱いメモリとグループの上でも、答えは 1 スレッドで順に行ったときと同じ -/
theorem read_your_writes (L : Dom.Lawful S) (e : s.e.page = s.e.ep) {x : S.X} (h : s.e.phase = .replied) (b : s.e.box = some x) :
    Dom.jsOf s.e.log = s.e.issued ∧ (Dom.serial S.d0 s.e.log).2 = s.e.told ++ [x] :=
  Dom.read_your_writes L G.dom (refines G r) e h b

/-- 4. 返した後: JS はどのコアでも動いておらず、二度と動かず、コア 0 も読まない -/
theorem free_safe (L : Dom.Lawful S) (h : s.e.freed = true) :
    (∀ c, s.g.core c ≠ some s.e.page) ∧ s.e.reading = false ∧ step k s .begin = none ∧
    ∀ c j, Groups.step k.gk s.g (.dispatch c s.e.page j) = none := by
  have I := inv_reach G r
  have f := I.fr h
  have GI := Groups.inv_reach G.g I.gr
  have hd := GI.dead _ f
  have hl := hd.2 s.e.page rfl
  have hf := Dom.inv_reach L G.dom I.dr
  have hx := hf.fr h
  refine ⟨fun c hc => ?_, hx.2, ?_, fun c j => ?_⟩
  · have := (GI.occ c _ hc).2.2; simp [this, Groups.TS.live] at hl
  · have : s.e.live = false := hx.1
    simp [step, this]
  · simp only [Groups.step, Groups.canDispatch]
    rw [ite_eq_right]
    intro hg; have := hg.2.2.2.1; simp [this, Groups.TS.live] at hl

/-- 5. 返事は、眠っている JS に必ず見えている: 返事が来たまま眠り続けることはない -/
theorem no_sleep_on_reply (h : s.g.st s.e.page = .waitEvent) : s.e.phase ≠ .replied := ((inv_reach G r).s2 h).2.1

/-- 6. 互いに待つことはない: JS が返事を待って眠っているなら、列には必ずコア 0 の仕事がある -/
theorem no_deadlock (L : Dom.Lawful S) (hN : 0 < k.N) (h : s.g.st s.e.page = .waitEvent) (hw : s.e.phase = .wait)
    (hl : s.e.live = true) : s.w.rd < s.w.wr := by
  have I := inv_reach G r
  have D := Dom.inv_reach L G.dom I.dr
  have e : s.e.page = s.e.ep := by
    rcases Nat.lt_or_ge s.e.page s.e.ep with h | h
    · have := (D.old h).1; simp [abs, hl] at this
    · have := D.le; simp [abs] at this; omega
  rcases (I.s2 h).2.2 with h0 | h0
  · cases D.talk e with
    | idle _ h' => simp [abs, hw] at h'
    | replied _ h' => simp [abs, hw] at h'
    | wait ws o' _ p =>
      have := congrArg List.length p
      simp [Dom.pend, abs, h0, q_len] at this; omega
  · omega

/-- 7. 列に仕事があれば、コア 0 は 3 手で 1 つ済ませ、JS は眠っていない状態になる -/
theorem round (hw : s.w.rd < s.w.wr) (hl : s.e.live = true) (hr : s.e.reading = false) :
    ∃ s', run k s [.seeWr s.w.wr, .begin, .apply] = some s' ∧ s'.w.rd = s.w.rd + 1 ∧ s'.g.st s'.e.page ≠ .waitEvent := by
  have I := inv_reach G r
  have W := Weak.inv_reach (k := k.weak) rfl rfl I.wr
  have o3 := W.o3
  have h : ∃ s', run k s [.seeWr s.w.wr, .begin, .apply] = some s' ∧ s'.w.rd = s.w.rd + 1 := by
    simp [run, step, Weak.step, hw, hl, hr, o3, Dom.step]
  obtain ⟨s', h1, h2⟩ := h
  refine ⟨s', h1, h2, ?_⟩
  intro ha
  -- 眠っているなら確認した位置は最新のはずだが、JS は眠ったままその位置を確認できない
  simp only [run, Option.bind_eq_some_iff] at h1
  obtain ⟨a, ha1, b, hb1, c, hc1, hd⟩ := h1
  simp at hd; subst hd
  have rb := (r.step ha1).step hb1
  have rc := rb.step hc1
  have x1 := (inv_reach G rc).s2 ha
  simp only [step] at hc1; split at hc1
  case h_2 => simp at hc1
  rename_i v hv
  simp only [Option.bind_eq_some_iff, Option.map_eq_some_iff] at hc1
  obtain ⟨w, hw', e, he, rfl⟩ := hc1
  simp only [Dom.step] at he; split at he <;> simp at he
  simp only [← he, poke] at ha
  cases hs : Groups.step k.gk b.g (.event b.e.page) with
  | none =>
    simp only [hs, Option.getD_none] at ha
    simp [Groups.step, ha, Groups.TS.live] at hs
  | some g =>
    simp only [hs, Option.getD_some] at ha
    simp only [Groups.step] at hs; split at hs <;> try simp at hs
    split at hs <;> simp at hs <;> subst hs <;> simp [Groups.upd] at ha; contradiction
end

/-! ## 空回りしていないことと、まずい設計 -/
def gk : Groups.Cfg := { nc := 3, nt := 4, grp := fun t => t + 1, quota := fun _ => 1, slots := fun _ => 1, yieldable := fun _ => true }
def K : Cfg := { N := 2, gk, limit := 3 }
abbrev T := Dom.toy false
def go : List (Act T) := [.g (.submit 0), .g (.dispatch 1 0 0)]
/-- 書き込み 1 つと問い合わせ 1 つ。返事を待って眠り、別のコアで起きて受け取り、終わって返し、次のページの JS を始める -/
def life : List (Act T) := go ++ [.issue (.put 7), .ask (.r ()), .fill, .publish, .fill, .publish, .look, .park 1,
  .seeWr 2, .begin, .apply, .begin, .apply, .g (.dispatch 2 0 0), .take, .g (.finish 2),
  .halt, .open, .g (.cancel 1), .free, .start, .g (.submit 1), .g (.dispatch 0 1 0), .issue (.put 5)]
def ok (o : Option (State T)) (p : State T → Bool) : Bool := match o with | some s => p s | none => false
def i0 (k : Cfg) : State T := init T k (.r ())
theorem good_life : ok (run K (i0 K) life) (fun s => !s.race && !s.w.race && s.e.page == 1 && s.e.live) = true := by decide
/-- 終わりを知らせる順序付けがない: 解放が、JS の最後の書き込みと競合する -/
def K1 : Cfg := { K with syncLock := false }
theorem bad_lock : ok (run K1 (i0 K1) (go ++ [.issue (.put 7), .g (.finish 1), .halt, .g (.cancel 1), .free])) (fun s => s.race) = true := by decide
/-- コア 0 が列を読んでいる間に返す -/
def K2 : Cfg := { K with freeReading := true }
theorem bad_free_reading : ok (run K2 (i0 K2) (go ++ [.issue (.put 7), .fill, .publish, .seeWr 1, .begin, .g (.finish 1), .halt, .g (.cancel 1), .free]))
    (fun s => s.e.freed && s.e.reading) = true := by decide
/-- 起こされた後に確認し直さず、また眠る: 返事が来ているのに眠り続ける -/
def K3 : Cfg := { K with noLook := true }
theorem bad_no_look : ok (run K3 (i0 K3) (go ++ [.ask (.r ()), .fill, .publish, .seeWr 1, .begin, .apply, .park 1, .park 1]))
    (fun s => decide (s.g.st 0 = .waitEvent) && decide (s.e.phase = .replied)) = true := by decide
/-- 送る物を残したまま眠る: JS は返事を、コア 0 は依頼を待ち、どちらも動かない -/
theorem bad_deadlock : ok (run K3 (i0 K3) (go ++ [.ask (.r ()), .park 1]))
    (fun s => decide (s.g.st 0 = .waitEvent) && decide (s.e.phase = .wait) && s.w.rd == s.w.wr) = true := by decide
end Join
#print axioms Join.refines
#print axioms Join.race_free
#print axioms Join.read_your_writes
#print axioms Join.free_safe
#print axioms Join.no_sleep_on_reply
#print axioms Join.no_deadlock
#print axioms Join.round
