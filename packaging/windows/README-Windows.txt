FlexSkim for Windows
====================
Designed and tested by VE6KDX. Code written by Claude (Anthropic) using Claude Code.

FlexSkim decodes WSPR on up to 8 slices of a FlexRadio 6000/8000/Aurora series radio at once and shows the
results on a web page.

Help
----
HELP.html in this folder is the full guide, with pictures. Open it in any browser. FlexSkim also shows it from the
Help link at the top of its web page.

Starting it
-----------
1. Unzip this folder anywhere, for example to C:\FlexSkim. Keep FlexSkim.exe and libfftw3f-3.dll together.
2. Double-click FlexSkim.exe. A black console window opens (it shows the log) and your web browser opens
   http://localhost:8080/ . Other PCs on your network can open http://<this-PC's-IP>:8080/ .
3. The first time, Windows may say "Windows protected your PC" because FlexSkim isn't signed.
   Click "More info", then "Run anyway".
   Windows Firewall may also ask whether FlexSkim may use the network. Allow "Private networks"; FlexSkim needs
   it to hear the radio's audio and to serve the web page.
4. In the web page, open Settings, enter the radio's IP address, pick the bands, Save, then Start.

Stopping it
-----------
Press Stop in the web page, or close the console window. Closing the window closes FlexSkim's slices on the radio
(except slice A, unless you changed that in Settings) before FlexSkim exits.

With or without SmartSDR
------------------------
FlexSkim can follow SmartSDR (SmartSDR open on any PC), or run on its own with SmartSDR closed: tick
"Run without SmartSDR" in Settings. Running on its own uses far less of the PC, and FlexSkim keeps its
panadapters tiny and slow then (nobody is looking at them), so the radio has more time for the audio.

Settings file
-------------
%APPDATA%\FlexSkim\flexskim.conf  (the web page edits it for you)

Log
---
The console window shows the log. To keep it in a file, start FlexSkim from a Command Prompt with:
    FlexSkim.exe 2> flexskim-log.txt
