import WaitResults
/-!
# 待ち行列と締め切り: まずい設計の失敗例

仕事: 0 と 1 はページの JS、2 は構文解析、3〜5 は `Worker`、6 と 7 はコンパイル。
猶予は `Worker` が 1、コンパイルが 4。確認点は 2 以内、構文解析は 3 以内。
-/
namespace Wait

def kinds : Nat → Kind := fun t => if t < 2 then .page else if t = 2 then .parse else if t < 6 then .worker else .compile
def good : Cfg := { nc := 3, nt := 8, kind := kinds, grace := fun t => if t < 6 then 1 else 4,
                    quota := fun g => if g = 2 then 1 else 2, P := 2, L := 3 }
theorem good_good : Good good := ⟨rfl, rfl, rfl, rfl, rfl, rfl⟩
theorem good_quota : good.quota 1 + good.quota 2 ≤ good.nc := by decide

def holds (s : Option State) (p : State → Bool) : Bool := match s with | some s => p s | none => false
/-- ページの JS がコア c, d で確認点を通りながら、時刻が 2 進む -/
def beat (c d : Nat) : List Action := [.tick, .check c, .check d, .tick, .check c, .check d]
/-- ページの JS 2 つと `Worker` で満員 -/
def full : List Action := [.submit 0, .submit 1, .offer 0, .offer 1, .submit 3]

/-- モデルが空回りしていないこと: 満員のところへコンパイルが来て、締め切りでページの JS が 1 つだけコアを返し、
    コンパイルが始まる。ページの JS はコア 0 で続き、コンパイルの後にまた移れる -/
theorem good_run :
    holds (run good (init 3) (full ++ [.submit 6] ++ [.tick, .check 2, .check 1, .tick, .check 2, .check 1, .tick, .check 2, .check 1, .tick,
        .check 2, .check 1]))
      (fun s => s.now == 4 && s.st 6 == .running && s.st 0 == .home && s.st 1 == .running && s.st 3 == .running &&
        (step good s (.offer 0)).isNone &&
        holds ((step good s (.finish 2)).bind fun s => step good s (.offer 0)) fun s => s.st 0 == .running) = true := by decide

/-- 1. 締め切りではなく猶予の短さで選ぶ: 締め切りを過ぎたコンパイルを、後から来た `Worker` が追い越す -/
theorem bad_relative :
    let k := { good with relative := true, P := 9 }
    holds (run k (init 3) (full ++ [.submit 6, .tick, .tick, .tick, .tick, .tick, .submit 4, .finish 2]))
      (fun s => s.st 6 == .waiting && s.st 4 == .running && decide (s.due 6 < s.due 4)) = true := by decide

/-- 2. 締め切りを過ぎても返却を求めない: ページの JS が動き続ける限り、コンパイルは始まらない -/
theorem bad_noAsk :
    let k := { good with noAsk := true }
    holds (run k (init 3) (full ++ [.submit 6] ++ beat 2 1 ++ beat 2 1 ++ beat 2 1 ++ beat 2 1 ++ beat 2 1))
      (fun s => s.st 6 == .waiting && decide (s.due 6 + max k.P k.L < s.now)) = true := by decide

/-- 3. 空いたワーカーが行列を見ずに眠る: コアが空いているのに、コンパイルが待ち続ける -/
theorem bad_noFill :
    let k := { good with noFill := true }
    holds (run k (init 3) (full ++ [.submit 6, .finish 0]))
      (fun s => s.st 6 == .waiting && s.core 0 == none && decide (fits k s 6)) = true := by decide

/-- 4. `Worker` に 3 コアを許す: 誰も返せず、コンパイルは締め切りの後も始まらない -/
theorem bad_workers :
    let k := { good with quota := fun g => if g = 2 then 1 else 3 }
    holds (run k (init 3) ([.submit 3, .submit 4, .submit 5, .submit 6] ++ List.replicate 12 .tick))
      (fun s => s.st 6 == .waiting && decide (s.due 6 + max k.P k.L < s.now) &&
        (List.range 3).all fun c => (step k s (.check c)).isNone) = true := by decide

/-- 5. 自分の組の枠がなくて待つ仕事のためにも返却を求める: ページの JS がコアを返しても、2 つ目のコンパイルは始まらない -/
theorem bad_blindAsk :
    let k := { good with blindAsk := true, P := 9 }
    let s := run k (init 3) [.submit 0, .offer 0, .submit 6, .submit 7, .tick, .tick, .tick, .tick, .tick]
    (holds s (fun s => s.st 0 == .running) && holds (s.bind fun s => step k s (.check 2))
      (fun s => s.st 0 == .home && s.st 7 == .waiting && s.core 2 == none)) = true := by decide

/-- 6. コンパイルも電源管理の上限を守る: 電池が少ないと、誰もコアを使っていなくても始まらない -/
theorem bad_underLimit :
    let k := { good with underLimit := true }
    holds (run k (init 0) ([.submit 6] ++ List.replicate 12 .tick))
      (fun s => s.st 6 == .waiting && decide (s.due 6 + max k.P k.L < s.now) && busy k s == 0) = true := by decide
/-- 7. 電源管理が上限を下げても返却を求めない: ページの JS は動き続け、コアは減らない -/
theorem bad_noCut :
    let k := { good with noCut := true }
    holds (run k (init 3) ([.submit 0, .submit 1, .offer 0, .offer 1, .setLimit 0] ++ beat 2 1 ++ beat 2 1 ++ beat 2 1 ++ beat 2 1))
      (fun s => busy k s == 2 && s.limit == 0 && decide (k.P < s.now)) = true := by decide
theorem good_cut :
    holds (run good (init 3) [.submit 0, .submit 1, .offer 0, .offer 1, .setLimit 0, .tick, .check 2, .check 1])
      (fun s => busy good s == 0 && s.st 0 == .home && s.st 1 == .home) = true := by decide

/-- 正しい設計なら、締め切りで始まる -/
theorem good_limit_zero :
    holds (run good (init 0) ([.submit 6] ++ List.replicate 4 .tick)) (fun s => s.st 6 == .running) = true := by decide

end Wait
