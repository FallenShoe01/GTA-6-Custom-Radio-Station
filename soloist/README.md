# Spotifast Soloist volume worker

On Windows, Spotifast can delegate audio to a local Soloist process. Custom Radio's process-tree capture can already hear the child while the desktop mixer is still matching the parent executable. This leaves a second, unfiltered copy that remains audible at zero Custom volume.

The worker manages volume only. The plugin continues to handle capture, playback controls and in-game sound. The worker has no UI or media decoder. It never starts or terminates Spotifast or Soloist.

## Build and test

Run `./Build.ps1` from this folder in PowerShell on Windows x64 with .NET Framework 4.8. It compiles the ten C# files with the framework compiler and runs the offline self-test before writing `out/Soloist.Native.exe`. The test does not change audio or contact a player.

For an optional read-only diagnostic with Spotifast running, use the following command from this folder.

```powershell
Start-Process -FilePath .\out\Soloist.Native.exe -ArgumentList '--probe' -Wait
Get-Content .\out\Soloist-test.txt
```

Normal startup requires the plugin to launch the worker as a child of the current user's Vodka process. Double-clicking the executable alone will exit. The release package places it next to `radio.ini`. The source can be reviewed or built separately from the game and its SDK.

## Runtime contract

- Select local Soloist in Spotifast before launching Vodka. Use wheel mode with game audio and the Automatic or Desktop app Spotify player. Direct playback with `game_sound=0` skips the worker. An unexpected capture failure while using game audio can leave direct playback quiet. Disable Prepare early and restart if direct playback is needed.
- Under Advanced → Spotifast / Soloist, Prepare early is on by default. It lowers eligible Windows sessions above 1% to 1%, including during pauses and source changes. The worker verifies process ancestry and session ownership. The game process handle determines when to stop.
- The worker reads local runtime markers and checks that the IPv4 loopback listener belongs to a matching child before using its WebSocket. The only player commands are `get_state` and `set_volume`. No remote device transfer, credentials or account login are requested.
- The default in-app limit lowers a higher level once. A 40% level stays at 40% with a 75% target. Fixed mode can raise the volume. Unmanaged leaves in-app volume alone. Muted or zero-level players are left quiet. Start low. Loud or prolonged listening can damage hearing. The 75% default reflects one setup.
- A saved target or mode change signals a single request. A separate event updates the restore preference. Manual changes, mute or device transfer cancel a pending restore. Pause before exit. The worker may wait up to 60 seconds before it finishes. If restoration is unsafe, check the session manually while paused.

`soloist-mixer.log` records diagnostics locally. A build log or a personal radio profile is unnecessary for a source review.

## Manual regression checks

1. With Spotify Desktop closed, start local Soloist and launch the game. At low listening volume, tune to Custom, set its volume to zero and check for desktop bleed.
2. Return to a comfortable level and leave the engine running. Walk away, come back and restart the engine. Check the fade and listen for a brief full-volume burst.
3. Change the app level manually, pause, then exit. Confirm the manual adjustment survives. In a separate run, leave the level unchanged, pause and verify restoration.
4. Start without Spotifast, with the browser player, or with game sound disabled. Confirm the worker stays off.
