/* osdwspr.h: C translation of WSJT-X's osdwspr.f90 (GPL v3). See osdwspr.c. */
#ifndef OSDWSPR_H
#define OSDWSPR_H
/* ss: 162 soft symbols (symbol-128), apmask: 162 bytes (0 = free), ndeep 0..5.
   cw: 162 output code bits; nhardmin and dmin as in the Fortran. */
void osdwspr(const float *ss, const unsigned char *apmask, int ndeep, unsigned char *cw, int *nhardmin, float *dmin);
#endif
