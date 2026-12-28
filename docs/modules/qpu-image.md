# QPU image kernels

`apps/qpu_lab/image.c` registers eight arithmetic tests in `cz_qpu_image`.
Each lane receives nine signed floats in [−1, 1] through ra0…ra8 and
returns one float in r0. The first six cases treat the inputs as one
row-major 3×3 patch per lane. The last two consume a single colour triplet.
The runner supplies the inputs. These tests omit texture fetch, image
boundaries and channel packing.

| Device command | Quantity checked against the scalar reference |
|---|---|
| `qpulab sobel` | Squared Sobel gradient (Gx² + Gy²) / 128 |
| `qpulab median` | Fifth smallest sample, including duplicates |
| `qpulab sharpen` | Five times the centre minus its four axial neighbours, clipped to [−1, 1] |
| `qpulab gauss` | Separable [1, 2, 1] blur in both directions, divided by 16 |
| `qpulab morph` | Morphological gradient (maximum − minimum) / 2 |
| `qpulab variance` | Population variance. The QPU clamps negative roundoff in E[x²] − E[x]² to zero. The CPU sums squared deviations. |
| `qpulab luma` | Full-range signed RGB luma using weights 0.299, 0.587, 0.114 |
| `qpulab yuvred` | Red component of full-range signed Y′CbCr, clipped Y′ + 1.402 Cr. Y′ and Cr are centred at zero. |

For a patch with a lone +1 surrounded by zeroes, the expected results in
table order are 0, 0, 1, ¼, ½ and 8/81. The median emitter retains only
the five smallest samples using compare-exchanges. Its scalar reference
sorts all nine. All emitters use straight-line ALU instructions without
cross-lane operations. Hardware validation is pending.
