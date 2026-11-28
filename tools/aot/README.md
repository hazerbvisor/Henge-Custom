# Henge portable translation

Build the compiler from the same Henge revision as the iPad app. Profiles and caches contain executable instruction bytes. Transfer them between your devices and keep them out of Git and CI artifacts.

## Build on Android

In native ARM64 Termux, from the Henge checkout:

~~~sh
pkg install git clang cmake ninja python openssh zlib
./tools/aot/build-termux.sh
~~~

The executable is at `build/aot/henge-aot`. The build also creates `libhenge-translation.a`. The compiler targets Henge's Apple ARM64 VM register and helper ABI. It uses the Android host for compilation.

## Profile, compile, import

1. On iPad, open **Settings → Experimental** and enable execution profiling. Start the guest and run the workload you want to capture. Let the guest shut down or stop it normally so Henge saves the profile.
2. Use **Export translation profile** to save it through the share sheet. On Android, copy it into Termux's home directory.
3. From the Henge checkout, run:

   ~~~sh
   ./tools/aot/compile-profile.sh ~/translation.hengeprofile ~/mac.hengeaot --compress
   ~~~

   The compiler uses the available cores by default. Use `--jobs N` to override it and `--max-mib N` to select a budget up to 128 MiB. The default is 32 MiB.
4. Transfer `mac.hengeaot` back to the iPad. In **Settings → Experimental**, choose **Import AOT cache**, select the file, then choose **Hybrid AOT + JIT** and start the guest with Henge's normal JIT access.

**Persistent JIT Cache** needs only the iPad. Stop a profiled session normally and Henge will save portable forms of sampled blocks for the next boot. The compression setting applies to this local cache. Henge verifies the externally compiled translations once during import. Portable blocks still share the same executable memory budget with JIT blocks.

### Transfer with SSH and SFTP

Start the Termux SSH server and check the account name:

~~~sh
passwd
sshd
whoami
~~~

From an SFTP client on the iPad, connect to the Android tablet's LAN IP, port `8022`, using that Termux account. Upload `translation.hengeprofile` to its home directory and download `mac.hengeaot` after compilation. Save the downloaded cache to Files for the Henge importer. An SSH client can run the compilation remotely:

~~~sh
ssh -p 8022 TERMUX_USER@ANDROID_IP \
  'cd ~/Henge && ./tools/aot/compile-profile.sh ~/translation.hengeprofile ~/mac.hengeaot --compress'
~~~

### Synthetic block and local tests

~~~sh
./build/aot/henge-aot block build/example.hengeaot 0x10000 7 \
    0x10000201 0xf9400022 0x91001440 0xb4000063
python3 tests/aot/test-compiler.py build/aot/henge-aot
./tests/aot/test-runtime.sh
~~~

The runtime test executes the synthetic block in Henge's dispatcher on ARM64. The Termux harness supplies test implementations of Mach services. The Apple test uses Henge's native JIT region.

[Architecture, cache format and benchmarks](../../docs/translation-aot.md)
