# Windows build dependencies

- `include/fftw3.h` and `bin/libfftw3f-3.dll`: FFTW 3 (single precision), GPL-2+, by Matteo Frigo and the
  Massachusetts Institute of Technology. Copyright details in `FFTW-COPYRIGHT.txt`. The DLL is the 64-bit
  Windows build shipped in the pyFFTW 0.15.1 wheel on PyPI (pyfftw-0.15.1-cp312-cp312-win_amd64.whl); it depends
  only on KERNEL32.dll and msvcrt.dll. FFTW source: https://www.fftw.org/
