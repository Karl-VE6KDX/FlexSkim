/* wsprd.h: FlexSkim's library interface to WSJT-X's wsprd (GPL v3). See wsprd.c. */
#ifndef WSPRD_LIB_H
#define WSPRD_LIB_H
#include <stddef.h>

#define WSPRD_MAX_RESULTS 100

struct wsprd_opts {
    int maxcycles;      /* -C: Fano cycles per bit (WSJT-X: 500) */
    int osd_depth;      /* -o: OSD depth 0..5, -1 = off (WSJT-X: 4) */
    int deep;           /* -d: more candidates (WSJT-X "Deep") */
    int no_block;       /* -B: no block demodulation (old method) */
    int quick;          /* -q */
    const char *data_dir; /* where hashtable.txt is kept */
};

struct wsprd_result {
    float snr, dt, drift, sync;
    double freq_hz;     /* audio frequency, Hz (1400..1600) */
    int osd, ipass, nhardmin;
    char message[23];   /* "CALL GRID dBm", "<CALL> GRID6 dBm", "CALL/P dBm" */
};

/* Decodes one WSPR-2 slot of 12 kHz real audio starting at the slot boundary, scaled to |x| < 1.
   Returns the number of results (frequency order). Thread-safe: several bands may decode at once. */
/* FFTW's planner isn't thread-safe: hold this lock around every fftwf_plan_* / fftwf_destroy_plan in the program. */
void wsprd_fftw_lock(void);
void wsprd_fftw_unlock(void);
int wsprd_run(const float *audio, size_t naudio, const struct wsprd_opts *opt, struct wsprd_result *out, int maxout);
#endif
