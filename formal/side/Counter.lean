import Model
namespace Groups
/-! まずい設計の反例。どれも具体的な手順を実行し、性質が破れることを計算で確かめる。 -/

def holds (o : Option State) (p : State → Bool) : Bool := match o with | some s => p s | none => false

/-- ワーカー 3、全タスクが譲れて、全部グループ 1 -/
def page : Cfg := { nc := 3, nt := 4, grp := fun _ => 1, quota := fun _ => 2, slots := fun _ => 2, yieldable := fun _ => true }

/-- 1. 作業メモリを物理コア番号で選ぶ: 中断した仕事のメモリを別の仕事が使う -/
theorem bad_slotByCore :
    holds (run { page with slotByCore := true } (init 3)
      [.submit 0, .submit 1, .dispatch 0 0 0, .yield 0, .dispatch 0 1 0])
      (fun s => s.slot 0 == some 0 && s.slot 1 == some 0 && (s.st 0).live && (s.st 1).live) = true := by decide

/-- 同じ手順でも、正しい設計では同じ作業メモリ 0 を取れない -/
theorem good_slot :
    (run page (init 3) [.submit 0, .submit 1, .dispatch 0 0 0, .yield 0, .dispatch 0 1 0]).isNone = true := by decide

/-- 2. 眠る直前の出来事を見ない: 知らせが来ているのに眠る -/
theorem bad_ignoreDue :
    holds (run { page with ignoreDue := true } (init 3) [.submit 0, .dispatch 0 0 0, .event 0, .park 0])
      (fun s => s.st 0 == .waitEvent && s.due 0) = true := by decide

/-- 3. 返事を待つ仕事を中止で捨てる: 返したメモリをコア 0 がまだ読む -/
theorem bad_dropServing :
    holds (run { page with dropServing := true } (init 3)
      [.submit 0, .dispatch 0 0 0, .request 0, .cancel 1, .drop 0, .free 1])
      (fun s => s.freed 1 && s.serving 0) = true := by decide

/-- 4. 作業メモリが足りない: 1 つしかなく、持ち主が眠っていると、次の仕事はどのコアでも始められない -/
def oneSlot : Cfg := { page with slots := fun _ => 1 }
theorem bad_oneSlot :
    holds (run oneSlot (init 3) [.submit 0, .submit 1, .dispatch 0 0 0, .park 0])
      (fun s => s.st 1 == .ready && decide (busy oneSlot s = 0) &&
        (List.range 3).all fun c => (List.range 1).all fun j => (step oneSlot s (.dispatch c 1 j)).isNone) = true := by decide

/-- 5. JS 1 と構文解析 2 にワーカー 3 つを全部渡す: カーネル (タスク 3) が頼んでも空かず、解析は譲れない -/
def greedy : Cfg := { page with grp := (fun t => if t = 3 then 0 else 1), quota := (fun _ => 3), slots := (fun _ => 4),
                                yieldable := (fun t => t == 0) }
theorem bad_greedy :
    holds (run greedy (init 3) [.submit 0, .submit 1, .submit 2, .submit 3,
        .dispatch 0 0 0, .dispatch 1 1 1, .dispatch 2 2 2, .setHold 1])
      (fun s => s.st 3 == .ready && (List.range 3).all (fun c => (step greedy s (.dispatch c 3 0)).isNone) &&
        (step greedy s (.yield 1)).isNone && (step greedy s (.yield 2)).isNone) = true := by decide

/-- モデルが空回りしていないこと: 中断した JS が別のコアで再開し、依頼と返事を経て終わり、返却まで進む -/
theorem good_run :
    holds (run page (init 3) [.submit 0, .dispatch 0 0 1, .yield 0, .dispatch 2 0 0, .request 2, .cancel 1,
        .reply 0, .drop 0, .free 1])
      (fun s => s.freed 1 && s.st 0 == .done && !s.serving 0) = true := by decide
end Groups
