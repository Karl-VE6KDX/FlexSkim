OctoSkim for Windows
====================
Designed and tested by VE6KDX. Code written by Claude (Anthropic) using Claude Code.

OctoSkim decodes WSPR on up to 8 slices of a FlexRadio 6000/8000/Aurora series radio at once and shows the
results on a web page.

Help
----
HELP.html in this folder is the full guide, with pictures. Open it in any browser. OctoSkim also shows it from the
Help link at the top of its web page.

Starting it
-----------
1. Unzip this folder anywhere, for example to C:\OctoSkim. Keep OctoSkim.exe and libfftw3f-3.dll together.
2. Double-click OctoSkim.exe. A black console window opens (it shows the log) and your web browser opens
   http://localhost:8080/ . Other PCs on your network can open http://<this-PC's-IP>:8080/ .
3. The first time, Windows may say "Windows protected your PC" because OctoSkim isn't signed.
   Click "More info", then "Run anyway".
   Windows Firewall may also ask whether OctoSkim may use the network. Allow "Private networks"; OctoSkim needs
   it to hear the radio's audio and to serve the web page.
4. In the web page, open Settings, enter the radio's IP address, pick the bands, Save, then Start.

Stopping it
-----------
Press Stop in the web page, or close the console window. Closing the window closes OctoSkim's slices on the radio
(except slice A, unless you changed that in Settings) before OctoSkim exits.

With or without SmartSDR
------------------------
OctoSkim can follow SmartSDR (SmartSDR open on any PC), or run on its own with SmartSDR closed: tick
"Run without SmartSDR" in Settings. Running on its own uses far less of the PC, and OctoSkim keeps its
panadapters tiny and slow then (nobody is looking at them), so the radio has more time for the audio.

Settings file
-------------
%APPDATA%\OctoSkim\octoskim.conf  (the web page edits it for you)

Log
---
The console window shows the log. To keep it in a file, start OctoSkim from a Command Prompt with:
    OctoSkim.exe 2> octoskim-log.txt
