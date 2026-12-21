# Antenna Genius simulator

A small stand-in for a 4O3A Antenna Genius 8x2, so you can try OctoSkim's Antenna Genius control without owning one.
It answers the same network commands as the real switch (TCP port 9007, plus the discovery broadcast), shows every
change OctoSkim makes, and lets you pretend a port is transmitting. It switches nothing: your radio's antennas stay as
they are. It is not a 4O3A product.

## Run it (Windows)

1. Unzip `OctoSkim-AG-Simulator.zip` anywhere and double-click `agsim.exe`. A window lists the simulated antennas
   and waits. If Windows Firewall asks, you can say Cancel: OctoSkim on the same PC still reaches it.
2. In OctoSkim: **Settings > Radio**, tick **Antenna Genius**, leave the address empty (or type `127.0.0.1`), set
   **Port A = ANT1** and **Port B = ANT2** under "Ports not bound to a radio", then **Save and apply**.
3. Within a few seconds the simulator window shows `OctoSkim connected`, then the band and antenna OctoSkim picks for
   each port. The **Status** page in OctoSkim has an Antenna Genius card with the same picture.

Things to try:

- Change bands or switch a plan in OctoSkim and watch the ports follow.
- Put slices on several bands on one input (for example 20, 17 and 15 m on ANT1): OctoSkim picks the antenna that
  receives all of them.
- Type `tx 1` and Enter in the simulator window: port A is "transmitting", and OctoSkim leaves it alone until you
  type `tx 1` again.
- Stop OctoSkim: both ports go back to `auto FLEX` (following the radio).
- Type `show` to list both ports, `quit` to close.

## Your own antennas

Edit `antennas-example.txt` (name, RX bands, TX bands, one antenna per line), then drag it onto `agsim.exe`, or run
`agsim antennas-example.txt` in a Command Prompt.

## Linux

    gcc -O2 -o agsim agsim.c -lpthread && ./agsim

## Build for Windows

    x86_64-w64-mingw32-gcc -O2 -static -o agsim.exe agsim.c -lws2_32
