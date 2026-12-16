# GhostLock 4.9

Temporary root for some Android TVs (mostly Amazon Fire TVs), adapted from CVE-2026-43499 in [CyberMeowfia](https://github.com/NebuSec/CyberMeowfia).

A single profile-driven engine keeps it generic: it covers 4.9 (Fire OS 7,
arm/arm64) via the `configfs-mm-reclaim-v1` / `ion-phys-v1` paths and 5.15
(Fire OS 8, arm) via the `tty-ldisc-callgadget-v1` path. `root.sh` picks the
right binary and profile automatically, so one ZIP runs across devices.

Read the XDA thread for more information:
https://xdaforums.com/t/temp-root-fire-os-7-4-9-amazon-fire-televisions.4812406/

## Credits

- [CyberMeowfia](https://github.com/NebuSec/CyberMeowfia): original IonStack (CVE-2026-43499) exploit
- [Pro-me3us](https://github.com/Pro-me3us): Fire TV firmware URL collection
- [dorl0w](https://xdaforums.com/m/dorl0w.13461530/): original hazel port
- [SweenWolf](https://github.com/sweenwolf): Launcher Manager
- (XDA) Kenneth majors, bibikalka: testing
