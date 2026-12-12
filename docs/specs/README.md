# Specifications

Status: current navigation index

Specifications define the interfaces and formats that programs and people
rely on: device nodes and their requests, protocols, configuration files and
command contracts. Where a header under `include/` defines a structure or a
constant, the header is authoritative and the specification explains the
rules around it ([rules](../style.md)).

## Kernel interfaces

- [C interfaces and compatibility profile](c-compatibility-profile.md):
  feature selectors, ABI boundaries and conformance limits.
- [Executable TLS](executable-tls.md): the static TLS area of static and dynamic executables (x86 variant II; m68k, PowerPC, arm64 and riscv64 variant I) and the thread's TLS value.
- [Console, graphics and system controls](control-devices.md): the
  operations of the console, graphics and system device nodes.
- [Input events (evdev)](evdev.md): `/dev/input/eventN` and its producers.
- [Camera devices](camera.md): `/dev/camN`.
- [Security keys and smart card readers](security-keys.md): the raw HID nodes
  of FIDO keys and the slots of USB CCID readers.
- [Kernel boot parameters](kernel-boot-parameters.md): `boot0` to `boot3`,
  the root mode, swap sources, `init`, and the retained boot-source
  identities.
- [System variables (sysctl)](sysctl.md): every kernel variable, its
  numeric name, type, access and default.
- [TCP and IPv4 interfaces](tcp.md): TCP's socket options, `TCP_INFO`,
  `net.tcpstats`, the offloads and their boot parameters, and the limits.
- [Block administration and storage formats](block-and-storage.md):
  exclusive block administration, machine-readable command output, image
  formatters and atomic publication.
- [UFS and swap partitions](ufs-and-swap-partitions.md): what they hold, how
  the system finds them, their GPT partition type GUIDs, making them and
  keeping Windows from claiming them on a shared disk.

## GPU

- [GPU device interface](gpu-interface.md): the `/dev/gpuN` nodes,
  conventions, request index, capabilities, drivers and sysctl variables.
- [GPU memory and sharing](gpu-memory-and-sharing.md): resources, blobs,
  mappings and export and import between opens and devices.
- [GPU submission and synchronization](gpu-submission-and-sync.md): the
  command stream, submission, completion, fences and jobs.
- [GPU display](gpu-display.md): outputs, leases, presentation and display
  control.
- [Vulkan Video decode and media playback](vulkan-video.md): H.264 decode on
  Intel Gen12 and the native media library.

## System administration

- [Init and service management](init-services.md): boot sequencing,
  `rc.conf`, `service.d`, readiness, supervision and shutdown.
- [useradd, usermod and userdel](user-administration.md): root's account
  commands.
- [Network administration](network-administration.md): the `/sbin/net`
  configuration console and managed WLAN.
- [Installer and efiboot](installer.md): the amd64 UEFI installer, its helper
  and the layout of an installed system.

## Protocols

- [DisplaySink](displaysink.md): LAN discovery, encrypted offer and the RDP
  session of the network display.
