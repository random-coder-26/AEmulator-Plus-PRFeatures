# WP8 ARMNT user-mode bootstrap

See [checkpoint 38](../../CHECKPOINT-38.md) for the headless boot status. The RM820 guest reaches service autostart completion, security initialization, RPC, Power and offline radio notifications. A separate worker executes a limited native kernel service. Individual service errors can remain even with zero failed child launches. Graphics is limited to a D3DKMT test path into a framebuffer; no phone component draws and there is no shell.

From the project root, connect an ARM64 Android device with adb and run the following against your extracted disk. Choose a new trace filename on each run.

    python tools/headless_test.py /data/local/tmp/wp8cp19/disk --trace headless.log
    python tools/boot_report.py headless.log

The test runs three probes and observes a 150-second boot. The readiness line includes the number of unsuccessful guest children seen at that point. A passing core and radio check permits degraded service startup. Keep traces local as they may contain guest data.

## Historical observations

1. The original SMSS starts BootPrep, builds KnownDLL sections and starts a second SMSS for session 0.
2. The session process starts CSRSS. Its loader maps CSRSRV, BaseSrv, MinSrv, KernelBase and ConKbd. The firmware handles the ConKbd address collision through its own relocation path.
3. CSRSS starts API and subsystem listeners on separate guest threads. The original SMSS connects back to SbApiPort and signals the session event.
4. Session SMSS creates WinInit suspended. The original SMSS passes references to its process and thread to CSRSS. CSRSS resumes WinInit and accepts its ApiPort connection. Session SMSS exits with status zero.
5. WinInit maps the CSRSS shared section, reaches its entry point, opens the RPC endpoint and talks to the original SMSS before requesting the InitShutdown pipe.

## Running it

Use a trusted RM820 retail FFU and an ARM64 Android device with 4 KiB pages. Import the image as usual and enable **Experimental WP8 user-mode boot** under the machine's Emulation settings. This path opens wp8/phone.raw read-only and skips UEFI, the phone kernel and full-system QEMU. It writes wp8nt.log under the machine's bin directory. The app reads WP8_CORE_READY from the runner. This is a core readiness signal and does not guarantee every service started. Turn off this setting for the existing full-machine backend.

Use only trusted firmware. The JIT directly maps guest addresses inside a dedicated process. This is not a security boundary. The FFU chunk table checks consistency, not signer authenticity. No guest files are bundled.

## Rebuild and reproduce

The packaged runner is app/src/main/jniLibs/arm64-v8a/libwp8nt.so. From the repository root, with Python 3 and Zig 0.13.0 on PATH (or ZIG set to the executable), run

    python native/wp8nt/build.py

For the standalone test use a Python environment with dissect.ntfs 3.16 and one authorized ARM64 test device. Choose a new empty output directory outside the repository. No APK install or root is required.

    python tools/wp8_nt.py /path/to/RM820.ffu /path/to/fixture
    python native/wp8nt/smoke.py /path/to/fixture
    python tools/wp8_test.py
    cc -o /tmp/pipecore_test native/wp8nt/pipecore_test.c && /tmp/pipecore_test
    cc -o /tmp/pipes_test native/wp8nt/pipes_test.c && /tmp/pipes_test

The staging tool also accepts an unmodified phone.raw. It now produces blocks.bin and blocks.txt instead of loose binaries. These contain private firmware data. The test reconstructs a sparse disk on the device from selected original sectors, runs the same --disk reader as the app, then removes the temporary device directory. Only sectors needed through this milestone are present. Regenerate the fixture with additional file contents as support expands. A fixture must never replace an imported disk.

The smoke test checks invalid GPT rejection, 186 SMSS imports, the TEB and syscall ABI, a real TpSimpleTryPost callback and five complete runs to the expected stop. It requires that BootPrep returns zero, the shared session contains 22 Data entries and the pool worker wakes, processes SMSS registry requests, then waits again. It also checks the eight KnownDLL images, the SmApiPort connection, the CSRSS loader and BaseSrv registry enumeration. It checks guest ACL allow and deny results, both CSRSS listeners, the WinInit handle transfer, API connection and shared mapping, and a subsequent WinInit request to SMSS. Only the expected InitShutdown pipe request with exit code 5 passes the final checkpoint.

## Implementation

The [PocketNT architecture](https://github.com/everettjf/PocketNT/blob/main/docs/architecture.md) informed the loader and process separation. This implementation uses the project's own A32 JIT and WP8 ARMNT calling convention. No PocketNT code is bundled.

* **runner.c** maps PE32 images at preferred bases and sets up the TEB, PEB, process parameters, shared-data page, ARM context, API-set map and firmware NLS tables. The real LdrInitializeThunk resolves imports, then NtContinue enters RtlUserThreadStart. The binder is a test-only cross-check. Service IDs come from the firmware's Thumb mov/movw r12 stubs. SVC 1 exits to C. The counter trap is recognized only at the exported ReadTimeStampCounter entry.
* **workers.h** schedules guest threads cooperatively at JIT exits on one host thread. Each has its own A32State, TEB, loader context and stack. A bounded completion queue parks and wakes workers. The isolated --worker-test redirects the first loaded thread to the firmware's TpSimpleTryPost with a small test callback that records its actual TPIDRURW. Ordinary boots use the firmware entry point. The current pool supports the observed startup subset. Timer delivery, general waits, thread shutdown and preemption remain incomplete.
* **registry.h** reads the SYSTEM and SOFTWARE hives, resolves CurrentControlSet and enumerates keys and values. The processes share volatile profile, registry and event state. The current blocking startup sequence serializes most operations. Concurrent writes will need synchronization.
* **process.h** launches a separate runner on resume for each supported guest child. Session SMSS, CSRSS and WinInit receive the guest command line and environment. Only fixed guest images can be selected. BootPrep operates on the Data overlay and exits zero on this firmware. Changes disappear on exit. After the session SMSS guest exits, its host process stays alive to supervise CSRSS and propagate descendant failures.
* **images.h** creates SEC_IMAGE sections from System32 files, maps private views, applies page permissions and invalidates translated code on unmap. KnownDLL inspection can map away from the preferred address. The loader receives STATUS_IMAGE_NOT_AT_BASE in that case. The JIT invalidates translations when the loader restores page permissions and flushes its cache on the guest instruction-cache request. General relocation and cross-process KnownDLL sharing remain incomplete.
* **objects.h** implements the observed startup exchanges on SmApiPort, SbApiPort and ApiPort. The guest processes use private packet sockets and memory-backed sections. WinInit receives a snapshot of the CSRSS directories. Handle transfer, event delivery and message ordering currently cover this boot sequence. They do not support arbitrary clients or concurrent requests.
* The emulated LocalSystem token supports a limited set of group and ACL checks. Console broker reads stay pending. WNF has an empty initial state and records a subscription without notification delivery. Memory accounting is approximate. The win32k.sys registration is a placeholder. No GUI service or kernel driver executes.
* **pipecore.h, pipes.h** keep a guest-only named pipe namespace. An instance is a pair of abstract AF_UNIX names that all guest processes of one boot see and that vanish with the holder: one marks the instance, one listens while a client may connect. Byte pipes use stream sockets and message pipes use seqpacket sockets. Nothing is created in the file system and nothing reaches the Android or host namespace. Names are upper-cased, \??\PIPE\ and \Device\NamedPipe\ are accepted, and the stock Npfs aliases apply (LSARPC, SAMR, NETLOGON and PROTECTED_STORAGE reach LSASS, SVCCTL reaches NTSVCS). Supported: NtCreateNamedPipeFile, client open through NtCreateFile and NtOpenFile (also relative to the pipe directory), NtReadFile and NtWriteFile for both pipe types (a message longer than the buffer gives STATUS_BUFFER_OVERFLOW and the rest on the next read), FSCTL_PIPE_LISTEN and FSCTL_PIPE_DISCONNECT, FilePipeInformation and FilePipeLocalInformation, the completion port association that thread pool I/O makes with NtSetInformationFile (classes 30 and 61), and NtClose. A listen or read that cannot finish stays pending. It completes at the next request, or when every thread is blocked, by signaling its event, filling its IO status block and, for an associated handle without APC routine, posting a packet with the key and overlapped pointer to the thread pool port. Not supported yet: APC delivery, synchronous operations that would have to wait, writes that would block, FSCTL_PIPE_WAIT, PEEK, TRANSCEIVE and IMPERSONATE, pipe handles in child processes, security descriptors, and a check that later instances repeat the first instance's maximum. The host logic is tested by pipecore_test.c and the NT glue by pipes_test.c, which runs the real pipes.h against a fake guest address space.
* **mainos.h** handles the reference NTFS layout, including fixups, a contiguous MFT and single-run streams. It has no journal replay.

## Next milestone

Whatever WinInit asks for after the InitShutdown listen, three larger pieces are known to be needed before services.exe and lsass.exe can run. Run the smoke test on a device first (it prints "Next stop").

1. **Launching more guest processes.** process.h knows four fixed roles (BootPrep pid 12, SMSS 20, CSRSS 28, WinInit 44) and two child slots. WinInit's strings name services.exe and lsass.exe. Replace the pid and role constants by a table of allowed images with their runner arguments, let WinInit call NtCreateUserProcess, and let any guest process hold children.
2. **More than one CSRSS client.** objects.h accepts one ApiPort connection, WinInit's. services.exe and lsass.exe are console-subsystem programs and connect too, so ApiPort needs a connection per client, each with its own shared view and message queue.
3. **Named objects shared between processes.** NtOpenEvent always fails and NtCreateEvent ignores its name, but the services handshake depends on named events (WinInit's strings include ServicesActive, UMSServicesStarted and Global\BootShellComplete). session->events is already shared memory, so a name table next to it is the natural place.

Then add the remaining pipe operations as they appear (PEEK, TRANSCEIVE, IMPERSONATE, FSCTL_PIPE_WAIT). Track the next actual process creation request before expanding the firmware fixture.
