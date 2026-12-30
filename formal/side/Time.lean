/-
時間の上限 

単位は任意 (µs など)。値は仮定であり、測っていない。
コア 0 は 1 回りごとに、アプリの仕事を行い、続けて JS の依頼を最大 B 個行う。
-/
namespace Time

/-- m 個の依頼が全部済むまでの時間。app i: i 回り目のアプリの仕事、cost j: j 番目の依頼 -/
def sum (f : Nat → Nat) (s : Nat) : Nat → Nat | 0 => 0 | n+1 => f s + sum f (s+1) n
def finish (B : Nat) (app cost : Nat → Nat) : Nat → Nat → Nat → Nat → Nat
  | 0, _, _, _ => 0
  | fuel+1, i, j, m => if m = 0 then 0 else app i + sum cost j (min m B) + finish B app cost fuel (i+1) (j + min m B) (m - min m B)

theorem sum_le {f : Nat → Nat} {c : Nat} (h : ∀ i, f i ≤ c) (s n : Nat) : sum f s n ≤ n * c := by
  induction n generalizing s with
  | zero => simp [sum]
  | succ n ih => simp only [sum, Nat.succ_mul]; have := ih (s+1); have := h s; omega

/-- 1. 待ち時間の上限: 前に m-1 個たまっていても、m 個の費用 + 回り数 × アプリの仕事 -/
theorem latency {B a c : Nat} (hB : 0 < B) {app cost : Nat → Nat} (ha : ∀ i, app i ≤ a) (hc : ∀ j, cost j ≤ c)
    (fuel i j m : Nat) : finish B app cost fuel i j m ≤ m * c + ((m + B - 1) / B) * a := by
  induction fuel generalizing i j m with
  | zero => simp [finish]
  | succ fuel ih =>
    simp only [finish]; split
    · simp
    · rename_i hm
      have h1 := ih (i+1) (j + min m B) (m - min m B)
      have h2 := sum_le hc j (min m B)
      have h3 := ha i
      by_cases hle : m ≤ B
      · have e : min m B = m := by omega
        rw [e] at h1 h2 ⊢
        have z : (m - m + B - 1) / B = 0 := Nat.div_eq_of_lt (by omega)
        rw [z] at h1
        have q : 1 ≤ (m + B - 1) / B := (Nat.le_div_iff_mul_le hB).2 (by omega)
        have := Nat.mul_le_mul_right a q
        simp only [Nat.sub_self, Nat.zero_mul, Nat.add_zero] at h1 ⊢; omega
      · have e : min m B = B := by omega
        rw [e] at h1 h2 ⊢
        have q : (m + B - 1) / B = (m - B + B - 1) / B + 1 := by
          rw [show m + B - 1 = (m - B + B - 1) + B by omega, Nat.add_div_right _ hB]
        have r : m * c = B * c + (m - B) * c := by rw [← Nat.add_mul]; congr 1; omega
        rw [q, r, Nat.succ_mul]; omega

/-- 2. アプリの側: 1 回りで JS に取られる時間は B 個分まで。個数を限らないと上限がない -/
theorem app_delay {c : Nat} {cost : Nat → Nat} (hc : ∀ j, cost j ≤ c) (B j m : Nat) : sum cost j (min m B) ≤ B * c :=
  Nat.le_trans (sum_le hc _ _) (Nat.mul_le_mul_right c (by omega))

/-- 3. 書き込み n 個: 1 つずつ待てば往復 n 回、まとめれば 1 回。減るのは (n-1) 回分の往復だけ -/
def oneByOne (rt c n : Nat) : Nat := n * (rt + c)
def batched (rt c n : Nat) : Nat := rt + n * c
theorem batch_gain (rt c n : Nat) (h : 0 < n) : oneByOne rt c n = batched rt c n + (n - 1) * rt := by
  obtain ⟨m, rfl⟩ : ∃ m, n = m + 1 := ⟨n - 1, by omega⟩
  simp [oneByOne, batched, Nat.mul_add, Nat.add_mul]; omega

/-- 4. 採否の条件: コア 0 の外へ出す計算 js、往復 q 回。描画 r と重ねられる理想でも、
    往復の合計が min(js, r) を超えるなら、今の交代方式 (js + r) より遅い -/
def side (js r q rt : Nat) : Nat := max js r + q * rt
theorem worth (js r q rt : Nat) : side js r q rt < js + r ↔ q * rt < min js r := by unfold side; omega
end Time
#print axioms Time.latency
#print axioms Time.worth
