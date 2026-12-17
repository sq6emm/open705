/* open705 diagnostic firmware - the audio link helpers (main/probes/audio_common/aud.c, unchanged) compiled
 * into this image by inclusion; t_dsp.c uses aud_clock_check() only (the rest is dropped by the linker).
 * A file of its own: its static rmw16() collides with the one of main/probes/dsp_common/dspfpga.h. */
#include "../probes/audio_common/aud.c"
