# QPU math experiments

Run `qpulab NAME` with a name below. The eight entries in
`apps/qpu_lab/math_ops.c` pair a straight-line QPU program with a scalar C
reference. Each of 16 lanes independently takes up to nine floats in [−1, 1] in
registers ra0 through ra8 and produces one float in accumulator r0. Indices
below are zero-based. All loops in the emitters run while building the program.

| Name | Per-lane operation | Useful check |
|---|---|---|
| `vadd` | Add inputs 0 and 1 | Opposite values give zero. |
| `dot4` | Dot product of inputs 0–3 and 4–7 | Two all-ones vectors give 4. |
| `det3` | Determinant of the row-major 3×3 input | Swapping two rows of the identity gives −1. |
| `relu` | Four-input dense neuron with weights 4–7, bias 8 and ReLU | Negative pre-activation gives zero. |
| `verlet` | Position Verlet step using current and previous positions, acceleration and a time step of 1/8 | A stationary particle under unit acceleration moves 1/64. |
| `invlen` | Reciprocal length of the homogeneous point (x₀, x₁, x₂, 1) | Three ones give 0.5. |
| `softsign` | Divide input 0 by one plus its absolute value | ±1 maps to ±0.5. |
| `bezier` | Cubic Bézier interpolation of inputs 0–3 at t = (x₄ + 1)/2 | Inputs −1 and 1 for x₄ select the first and last control points. |

The dot product stages weights in register file B. The determinant expands
by cofactors and the C reference sums the six signed products directly.
The cubic uses de Casteljau interpolation against a Bernstein polynomial
reference. The two SFU cases keep their arguments at least one, and the
assembler schedules the delay before reading r4. Compare with a floating-point
tolerance because arithmetic order and SFU approximation affect rounding.

Hardware accuracy and throughput remain unverified. These kernels measure
independent lane arithmetic and do not implement a cross-lane reduction.
