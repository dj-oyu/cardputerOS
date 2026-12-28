# QPU DSP experiments

`apps/qpu_lab/dsp.c` exports the eight entries in `cz_qpu_dsp`. Each lane
operates on its own window of up to nine FP32 samples in ra0 through ra8.
The emitted programs return one scalar in r0. All loops unroll at assembly
time. No kernel shares state across lanes or calls.

| Command | Per-lane calculation | CPU cross-check |
|---|---|---|
| `qpulab fftpower` | Power of the upper radix-2 butterfly output, squared magnitude of A + W B. The first three complex pairs are A, B and W, real part first. | Complex arithmetic in double precision. The test allows non-unit W. |
| `qpulab fir9` | Nine-tap binomial low-pass filter with symmetric pairs folded before weighting. | Eight rounds of adjacent pair averaging. |
| `qpulab biquad` | Last output after nine samples, zero initial state, two poles at 0.5, unity DC gain. | Direct convolution with the impulse response. |
| `qpulab goertzel` | Unnormalised power of bin 1 of a six-point DFT. | Direct real and imaginary DFT sums. |
| `qpulab cubic` | Four-point Catmull–Rom resampling between samples 1 and 2. Sample 4 maps from [-1,1] to phase [0,1]. | Hermite basis functions. |
| `qpulab haar` | Detail energy of four consecutive Haar pairs from the first eight samples. | Sum of squared normalised differences. |
| `qpulab autocorr` | Mean of eight adjacent products, lag one, without mean subtraction. | Serial double-precision sum. |
| `qpulab deglitch` | Five-sample median using alternating A/B register banks. | Count neighbours above and below each candidate, including tied medians. |

Useful checks include a centre impulse for `fir9` (70/256), six identical
samples for `goertzel` (zero), and phase endpoints for `cubic` (samples
1 and 2). Check every SIMD lane against the CPU function. These are small
arithmetic experiments. No audio driver, persistent filter state or full
FFT pipeline is involved. Real QPU execution remains unverified.
