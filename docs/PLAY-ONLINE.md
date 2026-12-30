# Playing online with a friend (free roam)

Two players drive around the city together: each sees the other's car (their own car model and parts)
with their name above it. Nothing of the game is shared: each player builds it from their own disc image.

## What your friend needs
- Windows 10 or 11 (64-bit), about 15 GB free, and an internet connection for the downloads.
- Their own disc image (.iso) of Need for Speed Carbon for Xbox 360 (USA).
- The friend kit: `NFSC Launcher.exe`, `friend-setup.ps1`, `Friend Setup.bat` and `nfsc-src.zip` (the project
  source) in one folder. The launcher is the project's own small program; nothing of the game is in the kit.

## Setting up (once)
1. Put the kit and the disc image in an empty folder.
2. Double-click `NFSC Launcher.exe`. The first time it runs the setup: it asks for the disc image if it isn't
   in the folder, asks you to accept Microsoft's licence for the C++ library and Windows SDK files it downloads
   (nothing is installed; skipped when Visual Studio's C++ tools are there), reads the game's program out of the
   disc image and builds the game. That takes about 5-15 minutes, mostly downloads.
3. It then asks for a name (shown over your car) and whether you host or join, saves that in
   `nfsc-data\netplay.ini`, and starts the game. After that the launcher just starts the game.
- The game reads its files straight from the disc image, so keep the image where it was.
- Updates: put a newer `nfsc-src.zip` next to the launcher; it rebuilds the next time it starts.

## Playing
- The host starts the game (`NFSC Launcher.exe`) and drives into free roam. A join code shows at the top
  of the screen (also saved in `nfsc-data\join-code.txt`); the host gives it to the friend.
- The friend puts the code in when the setup asks (or as `code=` in `netplay.ini`) and starts the game.
  "<name> connected" shows at the top when the two games find each other; the other car turns up on the road.
- Without a relay the code is the host's internet address, which the game gets from the router (UPnP), and
  the host's router has to let the game in (UPnP on, or UDP 40001 forwarded by hand).
- With a relay (a `relay.txt` next to the setup holding `server:port`, or `relay=` in `netplay.ini`) the code
  is 6 letters, the games meet at the relay and connect directly when they can, and the relay passes their
  packets on when the routers won't. Run `nfsc-relay` (built with the game, or `g++ -O2 -std=c++17 -Iruntime
  tools/nfsc-relay/main.cpp`) on any server with a public address; it uses about 30 MB an hour per game.

`netplay.ini` settings: `name=` (your name), `port=` (40001 to host; any free port to join), `code=` (the
host's join code), `relay=` (the relay server), `peer=` (the host's address, instead of a code), `upnp=0`
(don't ask the router).

## Not done yet
- Only two players at a time; free roam only.
- Paint and hood on the other car haven't been checked up close yet.
- No public relay server is running yet; without one, the host's router needs UPnP or a forwarded port.
