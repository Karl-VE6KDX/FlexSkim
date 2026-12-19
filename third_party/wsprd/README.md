# wsprd (from WSJT-X)

The WSPR decoder from WSJT-X 2.7.0, `lib/wsprd/` (Joe Taylor K1JT, Steven Franke K9AN and the WSJT
Development Group; GPL-3.0, see LICENSE). Its decoder files are identical in WSJT-X 3.0.1.
Source: https://sourceforge.net/projects/wsjt/files/wsjtx-2.7.0/wsjtx-2.7.0.tgz

Unmodified: fano.c/h, jelinek.c/h, nhash.c/h, tab.c, metric_tables.c, wsprd_utils.c/h, wsprsim_utils.c/h.

Changed for FlexSkim:
- `wsprd.c`: `main()` became `wsprd_run()` (wsprd.h), which decodes a buffer of 12 kHz audio and returns the
  results. Options map to wsprd's command line: WSJT-X "Normal" is `-C 500 -o 4`, "Deep" adds `-d`. The
  decoding steps are unchanged; see the note at the top of the file for the plumbing changes.
- `osdwspr.c/h`: C translation of `osdwspr.f90` and `../indexx.f90` (WSJT-X has them in Fortran), so no
  Fortran compiler is needed. Checked: wsprd built with this C file gives output identical to wsprd built
  with the Fortran on 29 recorded 40 m slots (232 decodes).

Thread-safe since FlexSkim 0.25.0: FFTW plans are made per call under wsprd_fftw_lock() (FFTW's planner isn't
thread-safe), the static demodulator caches became locals, and the shared callsign hash table has its own lock.
src/decoder_wspr.c runs one band per decoder thread.
Previously FlexSkim used Guenael Jouchet's rtlsdr-wsprd copy, an older form of the same decoder without
block demodulation or OSD.
