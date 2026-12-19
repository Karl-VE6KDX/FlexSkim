! SPDX-License-Identifier: GPL-3.0-or-later
! OctoSkim: C entry point to WSJT-X's FST4/FST4W decoder (lib/fst4_decode.f90, unchanged).
! Not reentrant (the decoder keeps state in SAVEd variables and packjt77's callsign hash table): callers serialise.
module fst4_octoskim
  use, intrinsic :: iso_c_binding
  use fst4_decode
  implicit none
  integer, parameter :: MAXRES = 100
  type(fst4_decoder) :: dec
  integer :: nres = 0
  integer :: r_snr(MAXRES)
  real :: r_dt(MAXRES), r_freq(MAXRES), r_sync(MAXRES)
  integer :: r_nap(MAXRES)
  character(len=37) :: r_msg(MAXRES)
  integer*2, allocatable :: iwave(:)
contains
  subroutine got(this,nutc,sync,nsnr,dt,freq,decoded,nap,qual,ntrperiod,fmid,w50)
    class(fst4_decoder), intent(inout) :: this
    integer, intent(in) :: nutc, nsnr, nap, ntrperiod
    real, intent(in) :: sync, dt, freq, qual, fmid, w50
    character(len=37), intent(in) :: decoded
    if(nres.ge.MAXRES) return
    nres=nres+1
    r_snr(nres)=nsnr; r_dt(nres)=dt; r_freq(nres)=freq; r_sync(nres)=sync; r_nap(nres)=nap
    r_msg(nres)=decoded
    if(nap.ne.0 .and. qual.lt.0.17) r_msg(nres)(37:37)='?'   ! as WSJT-X marks doubtful AP decodes
  end subroutine got

  ! audio: npts 16-bit samples at 12 kHz starting at the slot boundary (WSJT-X's id2).
  ! Returns the number of decodes; fetch each with fs_fst4_result.
  integer(c_int) function fs_fst4_decode(audio,npts,nutc,ntrperiod,iwspr,nfa,nfb,nfqso,ntol,ndepth,nb, &
       mycall,datadir) bind(C,name='fs_fst4_decode')
    use prog_args, only: data_dir
    integer(c_short), intent(in) :: audio(*)
    integer(c_int), value :: npts,nutc,ntrperiod,iwspr,nfa,nfb,nfqso,ntol,ndepth,nb
    character(kind=c_char), intent(in) :: mycall(*), datadir(*)
    character(len=12) :: mc, hc
    integer :: i, n, nexp
    complex :: dummy(1)
    if(.not.allocated(iwave)) allocate(iwave(30*60*12000))
    n=min(npts,30*60*12000)
    iwave=0
    iwave(1:n)=audio(1:n)
    mc=' '
    do i=1,12
       if(mycall(i).eq.c_null_char) exit
       mc(i:i)=mycall(i)
    enddo
    data_dir=' '
    do i=1,500
       if(datadir(i).eq.c_null_char) exit
       data_dir(i:i)=datadir(i)
    enddo
    hc=' '
    nres=0
    nexp=256*(nb+3)        ! noise blanker setting, as WSJT-X's NB box (0 = off)
    call dec%decode(got,iwave,nutc,0,nfa,nfb,nfqso,ndepth,ntrperiod,nexp,ntol,0.0, &
         .false.,.false.,mc,hc,iwspr,.false.)
    fs_fst4_decode=nres
    ! four2a keeps a plan per array address; the decoder's arrays are allocated anew each call, so free the plans
    ! (WSJT-X frees them only at exit, and four2a stops the program after 2100).
    call four2a(dummy,-1,1,1,1)
  end function fs_fst4_decode

  subroutine fs_fst4_result(i,snr,dt,freq,sync,nap,msg) bind(C,name='fs_fst4_result')
    integer(c_int), value :: i
    integer(c_int), intent(out) :: snr, nap
    real(c_float), intent(out) :: dt, freq, sync
    character(kind=c_char), intent(out) :: msg(38)
    integer :: k
    snr=r_snr(i); dt=r_dt(i); freq=r_freq(i); sync=r_sync(i); nap=r_nap(i)
    do k=1,37
       msg(k)=r_msg(i)(k:k)
    enddo
    msg(38)=c_null_char
  end subroutine fs_fst4_result
end module fst4_octoskim
