# RNNoise

Upstream C library and embedded model from
https://github.com/xiph/rnnoise/tree/v0.1.1, commit
`6cbfd53eb348a8d394e0757b4025c6ded34eb2b6` (tag `v0.1.1`).

Only the library sources, public header, and upstream notices are vendored.
NTPods builds this BSD-licensed library statically. See `COPYING` and `AUTHORS`.
The host adapter performs actual 64 kHz → 48 kHz → 64 kHz resampling; the
RNNoise library itself processes 480-sample mono frames at 48 kHz.

Local changes in `denoise.c`, `kiss_fft.c` and `include/rnnoise.h`: add allocation-free
`rnnoise_reset`, check allocation failures in state construction, and initialize
the shared FFT tables at construction instead of the first audio callback;
check FFT allocation failures and safely initialize cleanup fields.
The neural model and audio-processing algorithms are unchanged.
`common.h`, `pitch.c`, and `celt_lpc.c` replace five C variable-length scratch
arrays with equivalent stack allocations when building with MSVC.
