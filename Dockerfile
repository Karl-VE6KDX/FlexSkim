# Plain Linux build: no FlexRadio SDK needed. Works on x86-64 and on a Raspberry Pi (arm64).
#   docker build -t octoskim .
#   docker run --rm --network=host octoskim -h <radio-ip> -s <station> --test-spots TEST1
# --network=host lets the radio's UDP audio reach the program.
FROM alpine:3.20 AS build
RUN apk add --no-cache build-base cmake linux-headers fftw-dev
COPY . /src
WORKDIR /src
RUN cmake -B build -S . -DCMAKE_BUILD_TYPE=Release && cmake --build build --parallel && ./build/test_core && ./build/test_wspr_decode

FROM alpine:3.20
RUN apk add --no-cache fftw-single-libs
COPY --from=build /src/build/octoskim /src/build/spot_inject /app/
ENTRYPOINT ["/app/octoskim"]
