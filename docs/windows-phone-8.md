# Windows Phone 8.0 on ARM64

This integration uses checkpoint 73 of the experimental NT user-mode runner.
It supports the Lumia 920 RM820 AT&T retail layout (Nokia.MSM8960.P4301_ATT).
An ARM64 Android host with 4096-byte pages is required. Firmware is user supplied.

## Import and start

1. In the library, import one unmodified .ffu file, or a ZIP containing one .ffu.
   The firmware folder also recognizes .ffu. Select the phone separately from Android images.
2. Allow space for the populated blocks (about 1 GiB for the tested RM820 image),
   writable state and temporary files. The logical disk size is 10 GiB for that image.
   The importer verifies chunk hashes and disk layout. It does not authenticate the signing catalog.
3. Start the new phone. Use touch on the 768 × 1280 panel. Select **Sign in later**
   during offline setup. Package installation and first-start compilation can take several minutes.
   If setup stalls after installation, stop and reopen the same phone without resetting it.

The phone has no Android system tree. The runner reads wp8/phone.raw and writes a
separate phone.raw.wp8-state directory per machine. Existing disks stay in place.
Old QEMU NVRAM and snapshots cannot be resumed. Reimport a clean FFU if an old
disk was modified by the previous engine and fails to start.

## Saves

Stop all machines and open the phone's settings. Export to a local .wp8save file.
This unencrypted file contains personal data and requires the matching firmware disk.
Restore only your own saves into a new or reset phone. Reset permanently erases
the selected phone's writable state and keeps its imported disk.
The native trace is in the machine's run/wp8nt.log and rotates at about 8 MiB.

## Scope and testing

Offline setup and Start are experimental. Some services and applications can fail,
including the first launch of Settings. Radio identifiers may be invalid. This
integration uses single touch and does not implement hardware keys or cellular service.

The native source and build instructions are in native/wp8nt. Run
python -B tools/test_display.py with Pillow to check the display and touch protocol.
Set WP8_FIXTURES to the checkpoint directory for the optional reference image checks.
Compile tools/Wp8SaveTest.kt alongside Wp8Save.kt on a desktop JVM to test local saves.
Compile tools/Wp8FfuTest.kt alongside Wp8Ffu.kt and pass the FFU and a scratch
directory as arguments. This test also uses Python 3 and tools/wp8_ffu.py from the
project root to compare every written block. On a connected test device, use
python -B tools/headless_test.py DEVICE_DISK --boot-ui with a separate test disk.
