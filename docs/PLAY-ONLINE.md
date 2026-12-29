# Playing online with a friend (free roam)

Two players drive around the city together: each sees the other's car (their own car model and parts)
with their name above it. Nothing of the game is shared: each player builds it from their own disc image.

## What your friend needs
- Windows 10 or 11 (64-bit), about 40 GB free, and an internet connection for the downloads.
- Their own disc image (.iso) of Need for Speed Carbon for Xbox 360 (USA).
- The friend kit: `Friend Setup.bat`, `friend-setup.ps1` and `nfsc-src.zip` (the project source) in one folder.

## Setting up (once)
1. Put the kit in an empty folder (the disc image can go in it too).
2. Double-click `Friend Setup.bat`. It asks for the disc image if it isn't in the folder, installs
   Visual Studio's C++ build tools and Git with winget if they're missing (it asks first), extracts the
   disc image, and builds the game. The first build takes 30-60 minutes.
3. It then asks for a name (shown over your car) and whether you host or join, and saves that in
   `nfsc-data\netplay.ini`.

## Playing
- The host starts the game first (`Play Need for Speed Carbon.bat`). The game asks the router to forward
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
