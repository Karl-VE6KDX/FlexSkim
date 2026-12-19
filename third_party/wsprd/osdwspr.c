/*
 osdwspr.c: ordered-statistics decoder for WSPR's K=32, r=1/2 convolutional code (50 message bits, 162 symbols).

 C translation of osdwspr.f90 and indexx.f90 from WSJT-X 2.7.0 (lib/wsprd), by Steven Franke, K9AN and Joe Taylor,
 K1JT. Translated for FlexSkim; the logic, constants and order of operations are kept exactly, with 1-based arrays
 so it reads line by line against the Fortran. The Fortran's SAVE/COMMON state (the generator matrix and the
 "boxes" used by the second pre-processing rule) lives in a per-call context here, so it is reentrant.

 License: GNU GPL v3 or later (as WSJT-X).
*/
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include "osdwspr.h"

#define N 162
#define K 50
#define L 32
#define NBOX 525001
#define NIDX 4001

static pthread_mutex_t gen_lk = PTHREAD_MUTEX_INITIALIZER;
static const signed char gg[64] = {1,1,0,1,0,1,0,0,1,0,0,0,1,1,0,0,1,0,1,0,0,1,0,1,1,1,0,1,1,0,0,0,
                                   0,1,0,0,0,0,0,0,1,0,0,1,1,1,1,0,0,0,1,0,0,1,0,0,1,0,1,1,1,1,1,1};

struct boxes {
    int indexes[NIDX][3]; /* indexes(4000,2), 1-based */
    int fp[NBOX];         /* fp(0:525000) */
    int np[NIDX];         /* np(4000) */
    int lastpat, inext;
};

/* indexx.f90 (Numerical Recipes): indx(1..n) such that arr(indx(j)) ascends. arr and indx are 1-based. */
static void indexx(const float *arr, int n, int *indx) {
    enum { M = 7, NSTACK = 50 };
    int i, indxt, ir, itemp, j, jstack, k, l, istack[NSTACK + 1];
    float a;
    for (j = 1; j <= n; j++) indx[j] = j;
    jstack = 0;
    l = 1;
    ir = n;
    for (;;) {
        if (ir - l < M) {
            for (j = l + 1; j <= ir; j++) {
                indxt = indx[j];
                a = arr[indxt];
                for (i = j - 1; i >= 1; i--) {
                    if (arr[indx[i]] <= a) goto two;
                    indx[i + 1] = indx[i];
                }
                i = 0;
            two:
                indx[i + 1] = indxt;
            }
            if (jstack == 0) return;
            ir = istack[jstack];
            l = istack[jstack - 1];
            jstack -= 2;
        } else {
            k = (l + ir) / 2;
            itemp = indx[k]; indx[k] = indx[l + 1]; indx[l + 1] = itemp;
            if (arr[indx[l + 1]] > arr[indx[ir]]) { itemp = indx[l + 1]; indx[l + 1] = indx[ir]; indx[ir] = itemp; }
            if (arr[indx[l]] > arr[indx[ir]]) { itemp = indx[l]; indx[l] = indx[ir]; indx[ir] = itemp; }
            if (arr[indx[l + 1]] > arr[indx[l]]) { itemp = indx[l + 1]; indx[l + 1] = indx[l]; indx[l] = itemp; }
            i = l + 1;
            j = ir;
            indxt = indx[l];
            a = arr[indxt];
            for (;;) {
                do i++; while (arr[indx[i]] < a);
                do j--; while (arr[indx[j]] > a);
                if (j < i) break;
                itemp = indx[i]; indx[i] = indx[j]; indx[j] = itemp;
            }
            indx[l] = indx[j];
            indx[j] = indxt;
            jstack += 2;
            if (jstack > NSTACK) return; /* 'NSTACK too small in indexx' cannot happen for n=162 */
            if (ir - i + 1 >= j - l) {
                istack[jstack] = ir;
                istack[jstack - 1] = i;
                ir = j - 1;
            } else {
                istack[jstack] = j - 1;
                istack[jstack - 1] = l;
                l = i;
            }
        }
    }
}

/* codeword = XOR of the columns g2(1:N,i) for which me(i)=1. g2 is g2[1..N][1..K]. */
static void mrbencode(const signed char *me, signed char *codeword, signed char g2[N + 1][K + 1]) {
    memset(codeword, 0, N + 1);
    for (int i = 1; i <= K; i++)
        if (me[i] == 1)
            for (int r = 1; r <= N; r++) codeword[r] ^= g2[r][i];
}

static void nextpat(signed char *mi, int k, int iorder, int *iflag) {
    signed char ms[K + 1];
    int ind = -1;
    for (int i = 1; i <= k - 1; i++)
        if (mi[i] == 0 && mi[i + 1] == 1) ind = i;
    if (ind < 0) {
        *iflag = ind;
        return;
    }
    memset(ms, 0, sizeof(ms));
    for (int i = 1; i <= ind - 1; i++) ms[i] = mi[i];
    ms[ind] = 1;
    ms[ind + 1] = 0;
    if (ind + 1 < k) {
        int s = 0;
        for (int i = 1; i <= k; i++) s += ms[i];
        const int nz = iorder - s;
        for (int i = k - nz + 1; i <= k; i++) ms[i] = 1;
    }
    for (int i = 1; i <= k; i++) mi[i] = ms[i];
    for (int i = 1; i <= k; i++)
        if (mi[i] == 1) {
            *iflag = i;
            break;
        }
}

static void boxit(struct boxes *b, int *reset, const signed char *e2, int ntau, int npindex, int i1, int i2) {
    if (*reset) {
        for (int i = 0; i < NBOX; i++) b->fp[i] = -1;
        for (int i = 0; i < NIDX; i++) b->np[i] = -1, b->indexes[i][1] = b->indexes[i][2] = -1;
        *reset = 0;
    }
    b->indexes[npindex][1] = i1;
    b->indexes[npindex][2] = i2;
    int ipat = 0;
    for (int i = 1; i <= ntau; i++)
        if (e2[i] == 1) ipat += 1 << (ntau - i);
    int ip = b->fp[ipat];
    if (ip == -1) {
        b->fp[ipat] = npindex;
    } else {
        while (b->np[ip] != -1) ip = b->np[ip];
        b->np[ip] = npindex;
    }
}

static void fetchit(struct boxes *b, int *reset, const signed char *e2, int ntau, int *i1, int *i2) {
    if (*reset) {
        b->lastpat = -1;
        *reset = 0;
    }
    int ipat = 0;
    for (int i = 1; i <= ntau; i++)
        if (e2[i] == 1) ipat += 1 << (ntau - i);
    const int index = b->fp[ipat];
    if (b->lastpat != ipat && index > 0) {
        *i1 = b->indexes[index][1];
        *i2 = b->indexes[index][2];
        b->inext = b->np[index];
    } else if (b->lastpat == ipat && b->inext > 0) {
        *i1 = b->indexes[b->inext][1];
        *i2 = b->indexes[b->inext][2];
        b->inext = b->np[b->inext];
    } else {
        *i1 = -1;
        *i2 = -1;
        b->inext = -1;
    }
    b->lastpat = ipat;
}

void osdwspr(const float *ss0, const unsigned char *apmask0, int ndeep, unsigned char *cw0, int *nhardmin, float *dmin) {
    static signed char gen[K + 1][N + 1]; /* constant once filled; filled under a once-flag below */
    static int gen_ready = 0;
    signed char (*genmrb)[N + 1] = calloc(K + 1, sizeof(*genmrb));
    signed char (*g2)[K + 1] = calloc(N + 1, sizeof(*g2));
    struct boxes *bx = NULL;
    signed char temp[K + 1], m0[K + 1], me[K + 1], mi[K + 1], misub[K + 1];
    signed char e2sub[N - K + 1], e2[N - K + 1], ui[N - K + 1], r2pat[N - K + 1];
    signed char apmaskr[N + 1], cw[N + 1], ce[N + 1], c0[N + 1], hdec[N + 1], tmpc[N + 1];
    int indices[N + 1], nxor[N + 1], indx[N + 1];
    float rx[N + 1], absrx[N + 1], tmpf[N + 1];
    int i, id, icol, ii, itmp, iorder, iflag, iend, n1, nd1Kpt, ntotal, nrejected;
    int nord = 0, npre1 = 0, npre2 = 0, nt = 0, ntheta = 0, ntau = 0;
    float d1, dd;

    pthread_mutex_lock(&gen_lk); /* fill the generator matrix once; the lock also orders the reads after it */
    if (!gen_ready) {
        memset(gen, 0, sizeof(gen));
        for (i = 1; i <= 2 * L; i++) gen[1][i] = gg[i - 1];
        for (i = 2; i <= K; i++)
            for (int j = 1; j <= N; j++) gen[i][j] = gen[i - 1][((j - 1 - 2) % N + N) % N + 1]; /* cshift(,-2) */
        gen_ready = 1;
    }
    pthread_mutex_unlock(&gen_lk);

    for (i = 1; i <= N; i++) {
        rx[i] = ss0[i - 1] / 127.0f;
        apmaskr[i] = (signed char) apmask0[i - 1];
        hdec[i] = rx[i] >= 0 ? 1 : 0;
        absrx[i] = rx[i] < 0 ? -rx[i] : rx[i];
    }
    indexx(absrx, N, indx);

    for (i = 1; i <= N; i++) {
        for (int r = 1; r <= K; r++) genmrb[r][i] = gen[r][indx[N + 1 - i]];
        indices[i] = indx[N + 1 - i];
    }

    for (id = 1; id <= K; id++) {
        for (icol = id; icol <= K + 20; icol++) {
            if (genmrb[id][icol] == 1) {
                if (icol != id) {
                    for (int r = 1; r <= K; r++) temp[r] = genmrb[r][id];
                    for (int r = 1; r <= K; r++) genmrb[r][id] = genmrb[r][icol];
                    for (int r = 1; r <= K; r++) genmrb[r][icol] = temp[r];
                    itmp = indices[id];
                    indices[id] = indices[icol];
                    indices[icol] = itmp;
                }
                for (ii = 1; ii <= K; ii++)
                    if (ii != id && genmrb[ii][id] == 1)
                        for (int c = 1; c <= N; c++) genmrb[ii][c] ^= genmrb[id][c];
                break;
            }
        }
    }

    for (int r = 1; r <= N; r++)
        for (int c = 1; c <= K; c++) g2[r][c] = genmrb[c][r];

    for (i = 1; i <= N; i++) tmpc[i] = hdec[indices[i]];
    memcpy(hdec, tmpc, sizeof(hdec));
    for (i = 1; i <= K; i++) m0[i] = hdec[i];
    for (i = 1; i <= N; i++) tmpf[i] = absrx[indices[i]];
    memcpy(absrx, tmpf, sizeof(absrx));
    for (i = 1; i <= N; i++) tmpf[i] = rx[indices[i]];
    memcpy(rx, tmpf, sizeof(rx));
    for (i = 1; i <= N; i++) tmpc[i] = apmaskr[indices[i]];
    memcpy(apmaskr, tmpc, sizeof(apmaskr));

    mrbencode(m0, c0, g2);
    *nhardmin = 0;
    *dmin = 0.0f;
    for (i = 1; i <= N; i++) {
        nxor[i] = c0[i] ^ hdec[i];
        *nhardmin += nxor[i];
        *dmin += nxor[i] * absrx[i];
    }
    memcpy(cw, c0, sizeof(cw));
    ntotal = 0;
    nrejected = 0;

    if (ndeep <= 0) goto done;
    if (ndeep > 5) ndeep = 5;
    if (ndeep == 1) { nord = 1; npre1 = 0; npre2 = 0; nt = 66; ntheta = 16; }
    else if (ndeep == 2) { nord = 1; npre1 = 1; npre2 = 0; nt = 66; ntheta = 22; ntau = 16; }
    else if (ndeep == 3) { nord = 1; npre1 = 1; npre2 = 1; nt = 66; ntheta = 22; ntau = 16; }
    else if (ndeep == 4) { nord = 2; npre1 = 1; npre2 = 1; nt = 66; ntheta = 22; ntau = 16; }
    else { nord = 3; npre1 = 1; npre2 = 1; nt = 66; ntheta = 22; ntau = 16; }

    for (iorder = 1; iorder <= nord; iorder++) {
        for (i = 1; i <= K - iorder; i++) misub[i] = 0;
        for (i = K - iorder + 1; i <= K; i++) misub[i] = 1;
        iflag = K - iorder + 1;
        while (iflag >= 0) {
            iend = (iorder == nord && npre1 == 0) ? iflag : 1;
            d1 = 0.0f;
            for (n1 = iflag; n1 >= iend; n1--) {
                memcpy(mi, misub, sizeof(mi));
                mi[n1] = 1;
                int ap = 0;
                for (i = 1; i <= K; i++) ap |= (apmaskr[i] & mi[i]) == 1;
                if (ap) continue;
                ntotal++;
                for (i = 1; i <= K; i++) me[i] = m0[i] ^ mi[i];
                if (n1 == iflag) {
                    mrbencode(me, ce, g2);
                    for (i = 1; i <= N - K; i++) e2sub[i] = e2[i] = ce[K + i] ^ hdec[K + i];
                    nd1Kpt = 1;
                    for (i = 1; i <= nt; i++) nd1Kpt += e2sub[i];
                    d1 = 0.0f;
                    for (i = 1; i <= K; i++) d1 += (me[i] ^ hdec[i]) * absrx[i];
                } else {
                    for (i = 1; i <= N - K; i++) e2[i] = e2sub[i] ^ g2[K + i][n1];
                    nd1Kpt = 2;
                    for (i = 1; i <= nt; i++) nd1Kpt += e2[i];
                }
                if (nd1Kpt <= ntheta) {
                    mrbencode(me, ce, g2);
                    for (i = 1; i <= N; i++) nxor[i] = ce[i] ^ hdec[i];
                    if (n1 == iflag) {
                        dd = d1;
                        for (i = 1; i <= N - K; i++) dd += e2sub[i] * absrx[K + i];
                    } else {
                        dd = d1 + (ce[n1] ^ hdec[n1]) * absrx[n1];
                        for (i = 1; i <= N - K; i++) dd += e2[i] * absrx[K + i];
                    }
                    if (dd < *dmin) {
                        *dmin = dd;
                        memcpy(cw, ce, sizeof(cw));
                        *nhardmin = 0;
                        for (i = 1; i <= N; i++) *nhardmin += nxor[i];
                    }
                } else {
                    nrejected++;
                }
            }
            nextpat(misub, K, iorder, &iflag);
        }
    }

    if (npre2 == 1) {
        bx = malloc(sizeof(*bx));
        if (!bx) goto done;
        int reset = 1;
        ntotal = 0;
        for (int i1 = K; i1 >= 1; i1--)
            for (int i2 = i1 - 1; i2 >= 1; i2--) {
                ntotal++;
                for (i = 1; i <= ntau; i++) mi[i] = g2[K + i][i1] ^ g2[K + i][i2];
                boxit(bx, &reset, mi, ntau, ntotal, i1, i2);
            }
        reset = 1;
        for (i = 1; i <= K - nord; i++) misub[i] = 0;
        for (i = K - nord + 1; i <= K; i++) misub[i] = 1;
        iflag = K - nord + 1;
        while (iflag >= 0) {
            for (i = 1; i <= K; i++) me[i] = m0[i] ^ misub[i];
            mrbencode(me, ce, g2);
            for (i = 1; i <= N - K; i++) e2sub[i] = ce[K + i] ^ hdec[K + i];
            for (int i2 = 0; i2 <= ntau; i2++) {
                memset(ui, 0, sizeof(ui));
                if (i2 > 0) ui[i2] = 1;
                for (i = 1; i <= N - K; i++) r2pat[i] = e2sub[i] ^ ui[i];
                for (;;) { /* label 778 */
                    int in1, in2;
                    fetchit(bx, &reset, r2pat, ntau, &in1, &in2);
                    if (!(in1 > 0 && in2 > 0)) break;
                    memcpy(mi, misub, sizeof(mi));
                    mi[in1] = 1;
                    mi[in2] = 1;
                    int s = 0, ap = 0;
                    for (i = 1; i <= K; i++) s += mi[i], ap |= (apmaskr[i] & mi[i]) == 1;
                    if (s < nord + npre1 + npre2 || ap) break; /* Fortran 'cycle': next i2 */
                    for (i = 1; i <= K; i++) me[i] = m0[i] ^ mi[i];
                    mrbencode(me, ce, g2);
                    dd = 0.0f;
                    for (i = 1; i <= N; i++) nxor[i] = ce[i] ^ hdec[i], dd += nxor[i] * absrx[i];
                    if (dd < *dmin) {
                        *dmin = dd;
                        memcpy(cw, ce, sizeof(cw));
                        *nhardmin = 0;
                        for (i = 1; i <= N; i++) *nhardmin += nxor[i];
                    }
                }
            }
            nextpat(misub, K, nord, &iflag);
        }
    }

done:
    (void) ntotal;
    (void) nrejected;
    for (i = 1; i <= N; i++) cw0[indices[i] - 1] = (unsigned char) cw[i]; /* cw(indices)=cw */
    free(bx);
    free(genmrb);
    free(g2);
}
