# DeepCW model (MIT licence, e04)

`model_narrow.onnx` and its metadata are from https://github.com/e04/deepcw-engine (MIT, see LICENSE).
A neural Morse decoder that reads a 25 Hz wide strip (3 bins of 12.5 Hz, 15 ms frames, as from a 3200 Hz
signal with a 256-point FFT and a 48-sample hop) and gives CTC log-probabilities for 41 characters + blank.
FlexSkim builds the same strips straight from the DAX IQ with one wide FFT per band (src/cw.c) and compiles
the model into the program.
