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
- The host starts the game first (`NFSC Launcher.exe`). The game asks the router to forward
  UDP port 40001 (UPnP). If Windows asks about the firewall, allow it. The host gives the friend their
  public IP address.
- The friend joins with that address in `netplay.ini` (`peer=<address>:40001`) and starts the game.
- Both drive into free roam. The other player's car turns up on the road near where they are.

`netplay.ini` settings: `name=` (your name), `port=` (40001 to host; any free port to join),
`peer=` (the host's address, to join), `upnp=0` (don't ask the router; forward UDP 40001 by hand).

## Not done yet
- Only two players at a time; free roam only.
- Paint and hood on the other car haven't been checked up close yet.
- If the router has no UPnP, the host forwards UDP 40001 to their PC by hand (a relay server is planned).
