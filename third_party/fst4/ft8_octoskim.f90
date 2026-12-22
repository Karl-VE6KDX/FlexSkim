! SPDX-License-Identifier: GPL-3.0-or-later
! OctoSkim: C entry points to WSJT-X's FT8 and FT4 decoders (lib/ft8_decode.f90, lib/ft4_decode.f90, unchanged).
! Not reentrant (the decoders keep state in SAVEd variables and packjt77's callsign hash table): callers serialise.
!
! FT8 is run the way WSJT-X's jt9 runs it on a file: passes at 41 and 47 half-symbols (the "early" decodes, which are
! then subtracted), then the full period. The a7 decodes (a station's next message, tried from what it sent last
! period) come from tables in module ft8_a7; OctoSkim decodes several bands with one decoder, so each band keeps its
! own copy of those tables (ctx), swapped in for its decode.
module ft8_octoskim
  use, intrinsic :: iso_c_binding
  use ft8_decode, only: ft8_decoder
  use ft4_decode, only: ft4_decoder
  use ft8_a7, only: MAXDEC, dt0, f0, msg0, ndec, jseq
  implicit none
  integer, parameter :: MAXRES = 200, NCTX = 40
  type(ft8_decoder) :: dec8
  type(ft4_decoder) :: dec4
  integer :: nres = 0
  integer :: r_snr(MAXRES), r_nap(MAXRES)
  real :: r_dt(MAXRES), r_freq(MAXRES), r_qual(MAXRES)
  character(len=37) :: r_msg(MAXRES)
  real, save :: c_dt0(MAXDEC,0:1,0:1,NCTX), c_f0(MAXDEC,0:1,0:1,NCTX)
  character*37, save :: c_msg0(MAXDEC,0:1,0:1,NCTX)
  integer, save :: c_ndec(0:1,0:1,NCTX) = 0, c_jseq(NCTX) = 0
  logical, save :: c_init(NCTX) = .false.
contains
  subroutine keep(sync,snr,dt,freq,decoded,nap,qual)
    real, intent(in) :: sync, dt, freq, qual
    integer, intent(in) :: snr, nap
    character(len=37), intent(in) :: decoded
    integer :: k
    if(nres.ge.MAXRES) return
    do k=1,nres
       if(r_msg(k).eq.decoded) return
    enddo
    nres=nres+1
    r_snr(nres)=snr; r_dt(nres)=dt; r_freq(nres)=freq; r_nap(nres)=nap; r_qual(nres)=qual
    r_msg(nres)=decoded
  end subroutine keep

  subroutine got8(this,sync,snr,dt,freq,decoded,nap,qual)
    class(ft8_decoder), intent(inout) :: this
    real, intent(in) :: sync, dt, freq, qual
    integer, intent(in) :: snr, nap
    character(len=37), intent(in) :: decoded
    call keep(sync,snr,dt,freq,decoded,nap,qual)
  end subroutine got8

  subroutine got4(this,sync,snr,dt,freq,decoded,nap,qual)
    class(ft4_decoder), intent(inout) :: this
    real, intent(in) :: sync, dt, freq, qual
    integer, intent(in) :: snr, nap
    character(len=37), intent(in) :: decoded
    call keep(sync,snr,dt,freq,decoded,nap,qual)
  end subroutine got4

  subroutine cstr(src,dst)
    character(kind=c_char), intent(in) :: src(*)
    character(len=12), intent(out) :: dst
    integer :: i
    dst=' '
    do i=1,12
       if(src(i).eq.c_null_char) exit
       dst(i:i)=src(i)
    enddo
  end subroutine cstr

  ! FT8: audio = 15 s of 16-bit samples at 12 kHz from the period start (180000; WSJT-X's id2). nutc = hhmmss.
  ! ctx 1..NCTX picks the band's a7 tables. apon: AP decoding (as WSJT-X's "Enable AP", with mycall).
  ! Returns the number of decodes; fetch each with fs_ftx_result.
  integer(c_int) function fs_ft8_decode(audio,ctx,nutc,nfa,nfb,nfqso,ndepth,apon,mycall,hiscall) &
       bind(C,name='fs_ft8_decode')
    integer(c_short), intent(in) :: audio(180000)
    integer(c_int), value :: ctx,nutc,nfa,nfb,nfqso,ndepth,apon
    character(kind=c_char), intent(in) :: mycall(*), hiscall(*)
    character(len=12) :: mc, hc
    character(len=6) :: hg
    integer*2, allocatable, save :: iwave(:)
    logical :: newdat, lap
    logical*1 :: ldisk
    integer :: k, nz, c
    if(.not.allocated(iwave)) allocate(iwave(180000))
    call cstr(mycall,mc)
    call cstr(hiscall,hc)
    hg=' '
    c=max(1,min(NCTX,ctx))
    if(.not.c_init(c)) then
       c_dt0(:,:,:,c)=0.; c_f0(:,:,:,c)=0.; c_msg0(:,:,:,c)=' '; c_ndec(:,:,c)=0; c_jseq(c)=0
       c_init(c)=.true.
    endif
    dt0=c_dt0(:,:,:,c); f0=c_f0(:,:,:,c); msg0=c_msg0(:,:,:,c); ndec=c_ndec(:,:,c); jseq=c_jseq(c)
    nres=0
    lap=apon.ne.0
    ldisk=.true.
    do k=1,3
       nz=41
       if(k.eq.2) nz=47
       if(k.eq.3) nz=50
       iwave=0
       iwave(1:nz*3456)=audio(1:nz*3456)
       newdat=.true.
       call dec8%decode(got8,iwave,0,nfqso,nfqso,newdat,nutc,nfa,nfb,nz,ndepth,0.0,0,.false.,lap, &
            .false.,.false.,75,mc,hc,hg,ldisk)
    enddo
    c_dt0(:,:,:,c)=dt0; c_f0(:,:,:,c)=f0; c_msg0(:,:,:,c)=msg0; c_ndec(:,:,c)=ndec; c_jseq(c)=jseq
    fs_ft8_decode=nres
  end function fs_ft8_decode

  ! FT4: audio = 72576 16-bit samples at 12 kHz from the 7.5 s period start (WSJT-X's id2 for FT4).
  integer(c_int) function fs_ft4_decode(audio,nfa,nfb,nfqso,ndepth,apon,mycall,hiscall) bind(C,name='fs_ft4_decode')
    integer(c_short), intent(in) :: audio(72576)
    integer(c_int), value :: nfa,nfb,nfqso,ndepth,apon
    character(kind=c_char), intent(in) :: mycall(*), hiscall(*)
    character(len=12) :: mc, hc
    integer*2, allocatable, save :: iwave(:)
    logical :: lcq
    if(.not.allocated(iwave)) allocate(iwave(72576))
    call cstr(mycall,mc)
    call cstr(hiscall,hc)
    iwave=audio(1:72576)
    nres=0
    lcq=apon.eq.0         ! no AP at all isn't an option in ft4_decode; "CQ only" is the least
    call dec4%decode(got4,iwave,0,nfqso,nfa,nfb,ndepth,lcq,0,mc,hc)
    fs_ft4_decode=nres
  end function fs_ft4_decode

  subroutine fs_ftx_result(i,snr,dt,freq,nap,qual,msg) bind(C,name='fs_ftx_result')
    integer(c_int), value :: i
    integer(c_int), intent(out) :: snr, nap
    real(c_float), intent(out) :: dt, freq, qual
    character(kind=c_char), intent(out) :: msg(38)
    integer :: k
    snr=r_snr(i); dt=r_dt(i); freq=r_freq(i); nap=r_nap(i); qual=r_qual(i)
    do k=1,37
       msg(k)=r_msg(i)(k:k)
    enddo
    msg(38)=c_null_char
  end subroutine fs_ftx_result
end module ft8_octoskim
