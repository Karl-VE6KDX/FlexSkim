# ONNX Runtime 1.22.0 (MIT licence, Microsoft)

Runs the CW decoder model. FlexSkim loads it at run time (`onnxruntime.dll` on Windows,
`libonnxruntime.so.1` on Linux) through its C API (`OrtGetApiBase`), so FlexSkim builds without it and
CW decoding is simply off when the library isn't there.

- `include/onnxruntime_c_api.h`: from onnxruntime-win-x64-1.22.0.zip
- `win64/onnxruntime.dll`: from onnxruntime-win-x64-1.22.0.zip (shipped next to FlexSkim.exe)
- `linux-x64/libonnxruntime.so.1.22.0`: from onnxruntime-linux-x64-1.22.0.tgz (installed with FlexSkim)
- Source: https://github.com/microsoft/onnxruntime/releases/tag/v1.22.0
