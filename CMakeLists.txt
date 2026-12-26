cmake_minimum_required(VERSION 3.16)
project(octoskim VERSION 0.38.1 LANGUAGES C)
if(WIN32)
    enable_language(RC)
endif()
# The one place the version is set. Bump it for every release; it shows on the web page, in the log, in WSPRnet
# reports and in the .deb package. See CHANGELOG.md.
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

find_package(Threads REQUIRED)

# wsprd needs single-precision FFTW (Debian/Ubuntu/Mint: sudo apt install libfftw3-dev).
# Windows builds use the copy in third_party/win64 (see its README).
if(WIN32)
    set(FFTW3_INCLUDE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/win64/include)
    set(FFTW3F_LIBRARY ${CMAKE_CURRENT_SOURCE_DIR}/third_party/win64/bin/libfftw3f-3.dll)
else()
    find_path(FFTW3_INCLUDE_DIR fftw3.h)
    find_library(FFTW3F_LIBRARY fftw3f)
endif()

add_library(octoskim_core STATIC
    src/flex_api.c
    src/vita49.c
    src/iq.c
    src/outfeed.c
    src/sched.c
    src/spots.c
    src/ring_buffer.c
    src/slot_timer.c
    src/resample.c
    src/wsprnet.c
    src/compare.c
    src/config.c
    src/json.c
    src/state.c
    src/httpd.c
    src/radio_status.c
    src/discovery.c
    src/cw_model.c
    src/scp.c
    src/dl.c
    src/dxcc.c
    src/dxlog.c
    src/ag.c
    src/cluster.c
    src/spotlist.c
    src/wf.c
    src/logring.c
    src/aprs.c
    ${CMAKE_CURRENT_BINARY_DIR}/cw_model_onnx.c
)
target_compile_definitions(octoskim_core PUBLIC OCTOSKIM_VERSION="${PROJECT_VERSION}")
target_include_directories(octoskim_core PUBLIC src)
target_compile_options(octoskim_core PRIVATE -Wall -Wextra)
target_link_libraries(octoskim_core PUBLIC Threads::Threads m)
# CW: the DeepCW model (third_party/deepcw, MIT) is compiled in; ONNX Runtime (third_party/onnxruntime, MIT) is loaded
# at run time, so OctoSkim still runs (WSPR only) without it.
target_include_directories(octoskim_core PRIVATE third_party/onnxruntime/include)
if(NOT WIN32)
    target_link_libraries(octoskim_core PUBLIC ${CMAKE_DL_LIBS})
endif()
add_custom_command(
    OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/cw_model_onnx.c
    COMMAND ${CMAKE_COMMAND} -DIN=${CMAKE_CURRENT_SOURCE_DIR}/third_party/deepcw/model_narrow.onnx
            -DOUT=${CMAKE_CURRENT_BINARY_DIR}/cw_model_onnx.c -DNAME=cw_model_onnx
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed.cmake
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/third_party/deepcw/model_narrow.onnx ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed.cmake
    COMMENT "Embedding the DeepCW model")

# WSPRnet upload needs libcurl on Linux (Debian/Ubuntu/Mint: sudo apt install libcurl4-openssl-dev). Optional.
# Windows uses its built-in WinINet instead.
if(WIN32)
    target_link_libraries(octoskim_core PUBLIC ws2_32 wininet shell32)
    # Windows 7 and later; gmtime_r and friends from MinGW's time.h
    target_compile_definitions(octoskim_core PUBLIC _WIN32_WINNT=0x0601 _POSIX_THREAD_SAFE_FUNCTIONS
        __USE_MINGW_ANSI_STDIO=1)  # C99 printf (%zu, %lld) instead of the old msvcrt one
    set(CURL_FOUND OFF)
else()
    find_package(CURL QUIET)
endif()
if(WIN32)
elseif(CURL_FOUND)
    target_compile_definitions(octoskim_core PRIVATE HAVE_CURL)
    target_link_libraries(octoskim_core PUBLIC CURL::libcurl)
else()
    message(WARNING "libcurl not found: WSPRnet upload disabled. Install it with: sudo apt install libcurl4-openssl-dev")
endif()

if(FFTW3_INCLUDE_DIR AND FFTW3F_LIBRARY)
    add_library(wsprd STATIC
        third_party/wsprd/wsprd.c
        third_party/wsprd/wsprd_utils.c
        third_party/wsprd/wsprsim_utils.c
        third_party/wsprd/fano.c
        third_party/wsprd/tab.c
        third_party/wsprd/nhash.c
        third_party/wsprd/jelinek.c
        third_party/wsprd/osdwspr.c
    )
    target_include_directories(wsprd PUBLIC third_party/wsprd ${FFTW3_INCLUDE_DIR})
    target_compile_options(wsprd PRIVATE -O3 -ffast-math -w)   # upstream code, keep its warnings out of our build
    target_link_libraries(wsprd PUBLIC ${FFTW3F_LIBRARY} m)
    # FT8/FT4 from the IQ streams: ft8_lib (third_party/ft8_lib, MIT, Kārlis Goba), decoder files only.
    add_library(ft8lib STATIC
        third_party/ft8_lib/ft8/constants.c
        third_party/ft8_lib/ft8/crc.c
        third_party/ft8_lib/ft8/decode.c
        third_party/ft8_lib/ft8/ldpc.c
        third_party/ft8_lib/ft8/message.c
        third_party/ft8_lib/ft8/text.c
        third_party/ft8_lib/common/monitor.c
        third_party/ft8_lib/fft/kiss_fft.c
        third_party/ft8_lib/fft/kiss_fftr.c
    )
    target_include_directories(ft8lib PUBLIC third_party/ft8_lib)
    target_compile_options(ft8lib PRIVATE -O3 -w)
    target_link_libraries(ft8lib PUBLIC m)
    target_sources(octoskim_core PRIVATE src/decoder_wspr.c src/cw.c src/ftx.c src/rtty.c)
    target_link_libraries(octoskim_core PUBLIC ft8lib)
    target_include_directories(octoskim_core PUBLIC ${FFTW3_INCLUDE_DIR})
    target_compile_definitions(octoskim_core PUBLIC HAVE_CW)
    target_link_libraries(octoskim_core PUBLIC wsprd)
    set(HAVE_WSPRD ON)
    # FST4 / FST4W (2200 m, 630 m) and, since 0.34.0, FT8 / FT4: WSJT-X 3.0.1's decoders, compiled from its own Fortran
    # (third_party/fst4) with small C entry points. Needs gfortran (Debian/Ubuntu/Mint: sudo apt install gfortran);
    # without it OctoSkim builds without FST4 and decodes FT8/FT4 with ft8_lib instead.
    include(CheckLanguage)
    check_language(Fortran)
    if(CMAKE_Fortran_COMPILER)
        enable_language(Fortran)
        if(WIN32)
            # The gfortran driver asks for libgcc_s (a DLL on MinGW); the exe is linked -static, so take it out.
            list(REMOVE_ITEM CMAKE_Fortran_IMPLICIT_LINK_LIBRARIES gcc_s)
        endif()
        set(F4 third_party/fst4/lib)
        add_library(fst4 STATIC
            ${F4}/prog_args.f90 ${F4}/timer_module.f90 ${F4}/fftw3mod.f90 ${F4}/crc.f90 ${F4}/packjt.f90
            ${F4}/77bit/packjt77.f90 ${F4}/four2a.f90 ${F4}/blanker.f90 ${F4}/polyfit.f90 ${F4}/chkcall.f90
            ${F4}/deg2grid.f90 ${F4}/determ.f90 ${F4}/fmtmsg.f90 ${F4}/ft2/gfsk_pulse.f90 ${F4}/grid2deg.f90
            ${F4}/indexx.f90 ${F4}/pctile.f90 ${F4}/shell.f90 ${F4}/platanh.f90
            ${F4}/fst4/decode240_101.f90 ${F4}/fst4/decode240_74.f90 ${F4}/fst4/bpdecode240_101.f90
            ${F4}/fst4/osd240_101.f90 ${F4}/fst4/fastosd240_74.f90 ${F4}/fst4/encode240_101.f90
            ${F4}/fst4/encode240_74.f90 ${F4}/fst4/get_crc24.f90 ${F4}/fst4/get_fst4_bitmetrics.f90
            ${F4}/fst4/get_fst4_bitmetrics2.f90 ${F4}/fst4/fst4_baseline.f90 ${F4}/fst4/gen_fst4wave.f90
            ${F4}/fst4/genfst4.f90 ${F4}/fst4_decode.f90 third_party/fst4/fst4_octoskim.f90
            # FT8 / FT4 (normalizebmet comes from ft8/ft8b.f90, the same code as WSJT-X's lib/normalizebmet.f90)
            ${F4}/db.f90 ${F4}/nuttal_window.f90 ${F4}/peakup.f90 ${F4}/smo121.f90 ${F4}/stdcall.f90 ${F4}/shmem.f90
            ${F4}/ft8/ft8_a7.f90 ${F4}/ft8/baseline.f90 ${F4}/ft8/decode174_91.f90 ${F4}/ft8/encode174_91.f90
            ${F4}/ft8/encode174_91_nocrc.f90 ${F4}/ft8/ft8_a8d.f90 ${F4}/ft8/ft8_downsample.f90 ${F4}/ft8/ft8apset.f90
            ${F4}/ft8/ft8b.f90 ${F4}/ft8/genft8.f90 ${F4}/ft8/gen_ft8wave.f90 ${F4}/ft8/get_crc14.f90
            ${F4}/ft8/get_spectrum_baseline.f90 ${F4}/ft8/osd174_91.f90 ${F4}/ft8/subtractft8.f90 ${F4}/ft8/sync8.f90
            ${F4}/ft8/sync8d.f90 ${F4}/ft8/twkfreq1.f90 ${F4}/ft8_decode.f90
            ${F4}/ft4/ft4_baseline.f90 ${F4}/ft4/ft4_downsample.f90 ${F4}/ft4/gen_ft4wave.f90 ${F4}/ft4/genft4.f90
            ${F4}/ft4/get_ft4_bitmetrics.f90 ${F4}/ft4/getcandidates4.f90 ${F4}/ft4/subtractft4.f90
            ${F4}/ft4/sync4d.f90 ${F4}/ft4_decode.f90
            third_party/fst4/ft8_octoskim.f90 third_party/fst4/crc14.c
        )
        set_target_properties(fst4 PROPERTIES Fortran_MODULE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/fst4mod)
        target_include_directories(fst4 PRIVATE ${F4} ${F4}/fst4 ${F4}/ft8 ${F4}/ft4 third_party/fst4/include)
        # WSJT-X's release flags, less -fbounds-check (an out-of-range index would stop all of OctoSkim)
        target_compile_options(fst4 PRIVATE $<$<COMPILE_LANGUAGE:Fortran>:-O3 -funroll-all-loops -fno-f2c -fno-second-underscore -w>)
        target_link_libraries(fst4 PUBLIC ${FFTW3F_LIBRARY} m)
        target_sources(octoskim_core PRIVATE src/decoder_fst4.c)
        target_link_libraries(octoskim_core PUBLIC fst4)
        target_compile_definitions(octoskim_core PUBLIC HAVE_FST4 HAVE_WSJTX_FTX)
        message(STATUS "FST4/FST4W and WSJT-X FT8/FT4 decoders: on (${CMAKE_Fortran_COMPILER})")
    else()
        message(WARNING "No Fortran compiler: building without FST4/FST4W. Install it with: sudo apt install gfortran")
        target_sources(octoskim_core PRIVATE src/decoder_fst4_stub.c)
    endif()
else()
    message(WARNING "libfftw3f not found: building with the stub decoder (no decodes). "
                    "Install it with: sudo apt install libfftw3-dev")
    target_sources(octoskim_core PRIVATE src/decoder_stub.c src/decoder_fst4_stub.c)
endif()

# The web page is compiled into the program, so there are no files to install next to it.
# web/src holds the page in parts (style.css, js/*.js) that cmake/assemble.cmake joins into one index.html.
file(GLOB WEB_SRC ${CMAKE_CURRENT_SOURCE_DIR}/web/src/*.html ${CMAKE_CURRENT_SOURCE_DIR}/web/src/*.css
                  ${CMAKE_CURRENT_SOURCE_DIR}/web/src/js/*.js ${CMAKE_CURRENT_SOURCE_DIR}/web/src/vendor/*.js
                  ${CMAKE_CURRENT_SOURCE_DIR}/web/src/vendor/*.css)
add_custom_command(
    OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/web_index.c ${CMAKE_CURRENT_BINARY_DIR}/index.html
    COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_CURRENT_SOURCE_DIR}/web/src -DOUT=${CMAKE_CURRENT_BINARY_DIR}/index.html
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/assemble.cmake
    COMMAND ${CMAKE_COMMAND} -DIN=${CMAKE_CURRENT_BINARY_DIR}/index.html
            -DOUT=${CMAKE_CURRENT_BINARY_DIR}/web_index.c -DNAME=web_index_html
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed.cmake
    DEPENDS ${WEB_SRC} ${CMAKE_CURRENT_SOURCE_DIR}/cmake/assemble.cmake ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed.cmake
    COMMENT "Building and embedding the web page from web/src")

# The Help page (web/help.html, made by tools/help/make_help.py with the screenshots inlined) is embedded the same way.
add_custom_command(
    OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/web_help.c
    COMMAND ${CMAKE_COMMAND} -DIN=${CMAKE_CURRENT_SOURCE_DIR}/web/help.html
            -DOUT=${CMAKE_CURRENT_BINARY_DIR}/web_help.c -DNAME=web_help_html
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed.cmake
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/web/help.html ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed.cmake
    COMMENT "Embedding web/help.html")

# The home-screen icon for iPhone/iPad (Safari ignores SVG icons), served at /apple-touch-icon.png.
add_custom_command(
    OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/web_icon.c
    COMMAND ${CMAKE_COMMAND} -DIN=${CMAKE_CURRENT_SOURCE_DIR}/web/apple-touch-icon.png
            -DOUT=${CMAKE_CURRENT_BINARY_DIR}/web_icon.c -DNAME=web_touch_icon_png
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed.cmake
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/web/apple-touch-icon.png ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed.cmake
    COMMENT "Embedding web/apple-touch-icon.png")

add_executable(octoskim src/main.c src/sha256.c src/session.c src/webapi.c src/ftxlog.c src/lf.c src/schedrun.c ${CMAKE_CURRENT_BINARY_DIR}/web_index.c ${CMAKE_CURRENT_BINARY_DIR}/web_help.c ${CMAKE_CURRENT_BINARY_DIR}/web_icon.c)
target_compile_options(octoskim PRIVATE -Wall -Wextra)
target_link_libraries(octoskim PRIVATE octoskim_core)
if(WIN32)
    # One OctoSkim.exe that needs only Windows itself plus libfftw3f-3.dll next to it.
    set_target_properties(octoskim PROPERTIES OUTPUT_NAME OctoSkim)
    configure_file(packaging/windows/octoskim.rc.in ${CMAKE_CURRENT_BINARY_DIR}/octoskim.rc @ONLY)
    target_sources(octoskim PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/octoskim.rc)
    # -static: no MinGW runtime DLLs to ship. --stack: wsprd keeps big arrays on the stack; Windows threads get only
    # the exe's default (2 MB) where Linux gives 8 MB, and the decoder overflowed it.
    target_link_options(octoskim PRIVATE -static -Wl,--stack,33554432)
    add_custom_command(TARGET octoskim POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${FFTW3F_LIBRARY} $<TARGET_FILE_DIR:octoskim>
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_CURRENT_SOURCE_DIR}/third_party/onnxruntime/win64/onnxruntime.dll
                $<TARGET_FILE_DIR:octoskim>)
else()
    # ONNX Runtime next to the program for running from the build folder (installed: /usr/lib/octoskim).
    add_custom_command(TARGET octoskim POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                ${CMAKE_CURRENT_SOURCE_DIR}/third_party/onnxruntime/linux-x64/libonnxruntime.so.1.22.0
                $<TARGET_FILE_DIR:octoskim>/libonnxruntime.so.1)
endif()
if(HAVE_WSPRD)
    # Runs a recorded IQ file (OctoSkim's "Record 60 s") through the CW skimmer.
    add_executable(cw_replay tools/cw_replay.c)
    target_link_libraries(cw_replay PRIVATE octoskim_core)
    # Runs a recorded IQ file through the FT8/FT4 decoder.
    add_executable(ftx_replay tools/ftx_replay.c)
    target_link_libraries(ftx_replay PRIVATE octoskim_core)
endif()

# Runs WAV recordings (Save slot audio: 2m) through the APRS decoder.
add_executable(aprs_replay tools/aprs_replay.c)
target_link_libraries(aprs_replay PRIVATE octoskim_core)

add_executable(spot_inject tools/spot_inject.c)
target_link_libraries(spot_inject PRIVATE octoskim_core)

enable_testing()
add_executable(test_core tests/test_core.c)
target_link_libraries(test_core PRIVATE octoskim_core)
add_test(NAME core COMMAND test_core)
add_executable(test_aprs tests/test_aprs.c)
target_link_libraries(test_aprs PRIVATE octoskim_core)
add_test(NAME aprs COMMAND test_aprs)
if(HAVE_WSPRD)
    add_executable(test_wspr_decode tests/test_wspr_decode.c)
    target_link_libraries(test_wspr_decode PRIVATE octoskim_core)
    add_test(NAME wspr_decode COMMAND test_wspr_decode)
    add_executable(test_rtty tests/test_rtty.c)
    target_link_libraries(test_rtty PRIVATE octoskim_core)
    add_test(NAME rtty COMMAND test_rtty)
    # Decoder regression tests on real recordings (tests/data): OctoSkim's WSPR decodes must match WSJT-X's line
    # for line, and the FST4/FST4W decoder must find WSJT-X fst4sim's messages.
    add_executable(test_decoder_ref tests/test_decoder_ref.c)
    target_link_libraries(test_decoder_ref PRIVATE octoskim_core)
    # tests/data/wspr_<dial MHz>/<slot>.wav + <slot>.ref (WSJT-X wsprd -C 500 -o 4 -d on the same file)
    file(GLOB REF_SLOTS ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/wspr_*/*.wav)
    foreach(wav ${REF_SLOTS})
        get_filename_component(slot ${wav} NAME_WE)
        get_filename_component(dir ${wav} DIRECTORY)
        get_filename_component(dname ${dir} NAME)
        string(REPLACE "wspr_" "" dial ${dname})
        add_test(NAME wspr_vs_wsjtx_${dial}_${slot} COMMAND test_decoder_ref wspr ${wav} ${dir}/${slot}.ref ${dial})
    endforeach()
    # tests/data/fst4/630m_fst4_60_<slot>.wav: VE6KDX's 630 m FST4-60 recordings (17-Dec), with their decodes
    file(GLOB REF_FST4 ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/fst4/630m_fst4_60_*.wav)
    foreach(wav ${REF_FST4})
        get_filename_component(slot ${wav} NAME_WE)
        add_test(NAME ${slot} COMMAND test_decoder_ref fst4 60 Q ${wav} @${CMAKE_CURRENT_SOURCE_DIR}/tests/data/fst4/${slot}.ref)
        set_tests_properties(${slot} PROPERTIES SKIP_RETURN_CODE 77)
    endforeach()
    # tests/data/ft8/20m_ft8_<slot>.wav: VE6KDX's 20 m FT8 (WSJT-X "Save all", 21-Dec); .ref = the decodes, which match
    # WSJT-X 3.0.2's own list on the same audio (one SNR 1 dB apart). ft4_ve6kdx.wav: WSJT-X ft4sim at -15 dB.
    file(GLOB REF_FT8 ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/ft8/20m_ft8_*.wav)
    foreach(wav ${REF_FT8})
        get_filename_component(slot ${wav} NAME_WE)
        add_test(NAME ${slot} COMMAND test_decoder_ref ft8 ${wav} @${CMAKE_CURRENT_SOURCE_DIR}/tests/data/ft8/${slot}.ref)
        set_tests_properties(${slot} PROPERTIES SKIP_RETURN_CODE 77)
    endforeach()
    add_test(NAME ft4_sim COMMAND test_decoder_ref ft4 ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/ft8/ft4_ve6kdx.wav "CQ VE6KDX DO34")
    set_tests_properties(ft4_sim PROPERTIES SKIP_RETURN_CODE 77)
    add_test(NAME fst4w_120 COMMAND test_decoder_ref fst4 120 W
             ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/fst4/fst4w120_w1aw.wav "W1AW FN31 30")
    add_test(NAME fst4_60 COMMAND test_decoder_ref fst4 60 Q
             ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/fst4/fst4_60_ve6kdx.wav "CQ VE6KDX DO34")
    set_tests_properties(fst4w_120 fst4_60 PROPERTIES SKIP_RETURN_CODE 77)
endif()

# ---- install and .deb package (see install.sh). Windows: see build-windows.sh ----
if(WIN32)
    return()
endif()
include(GNUInstallDirs)
install(TARGETS octoskim spot_inject RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES packaging/octoskim.service DESTINATION lib/systemd/system)
install(FILES third_party/onnxruntime/linux-x64/libonnxruntime.so.1.22.0 DESTINATION lib/octoskim
        RENAME libonnxruntime.so.1)
install(FILES third_party/onnxruntime/LICENSE DESTINATION ${CMAKE_INSTALL_DOCDIR} RENAME LICENSE.onnxruntime)
install(FILES third_party/deepcw/LICENSE DESTINATION ${CMAKE_INSTALL_DOCDIR} RENAME LICENSE.deepcw)
install(FILES third_party/ft8_lib/LICENSE DESTINATION ${CMAKE_INSTALL_DOCDIR} RENAME LICENSE.ft8_lib)
install(FILES README.md DESTINATION ${CMAKE_INSTALL_DOCDIR})

set(CPACK_GENERATOR DEB)
set(CPACK_PACKAGE_NAME octoskim)
set(CPACK_PACKAGE_CONTACT "OctoSkim")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "WSPR and CW skimmer for FlexRadio 6000 series, decodes all slices, web page on port 8080")
set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
set(CPACK_DEBIAN_PACKAGE_SECTION hamradio)
set(CPACK_DEBIAN_PACKAGE_CONFLICTS flexskim)   # the old name, up to 0.31.0
set(CPACK_DEBIAN_PACKAGE_REPLACES flexskim)
set(CPACK_DEBIAN_PACKAGE_CONTROL_EXTRA
    ${CMAKE_CURRENT_SOURCE_DIR}/packaging/postinst
    ${CMAKE_CURRENT_SOURCE_DIR}/packaging/prerm
    ${CMAKE_CURRENT_SOURCE_DIR}/packaging/postrm)
set(CPACK_DEBIAN_PACKAGE_CONTROL_STRICT_PERMISSION TRUE)
set(CPACK_PACKAGING_INSTALL_PREFIX /usr)
include(CPack)
