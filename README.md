# Note: This project is not maintained anymore and its code was merged into [HuaweiSMC](https://github.com/brkbrlz16/HuaweiSMC) and its GUI companion [HuaweiSMCGUI](https://github.com/brkbrlz16/HuaweiSMCGUI).

# PWRBNotify

A small macOS kext that makes the power button on a **Huawei MateBook 16 (Ryzen 7 5800H) Hackintosh** behave like a real non-Touch ID MacBook's:

- short press (about 0.35 s to 1.5 s) puts the Mac to sleep
- hold (about 1.5 s) shows the shutdown dialog
- Ctrl, Option+Command and Control+Shift combinations also work exactly like a Mac
- holding for several seconds still force-powers-off (done by the hardware)

# Disclaimer

**Machine-specific.** The GPIO address and pin come from this laptop's firmware. Do not expect it to work on other machines without checking their ACPI tables. **Use and experiment at your own risk.**

## The problem

On this laptop macOS attaches `AppleACPIButton` to the power button (`PWRB`, `PNP0C0C`), but nothing ever tells it the button was pressed. In the firmware, the button is pin 0 of the AMD GPIO controller (`AMDI0030`), and the code that handles it (`_AEI` / `_EVT`) only runs on Windows and Linux.

Sending the notification from ACPI (`Notify (PWRB, 0x80)`) is not enough on its own. It makes macOS queue a key-down and a key-up about 2.5 ms apart, and `loginwindow` discards a press shorter than 0.35 s. Only Ctrl + press worked.

## How it works

1. The kext attaches next to `AppleACPIButton` as an `IOHIDEventService` (own match category, so both coexist).
2. It maps the GPIO block at `0xFED81500` and reads pin 0's register. Bit 16 is the pin level: 1 when idle, 0 while pressed.
3. On a press it dispatches a key-down for HID usage page `0x0C`, usage `0x30` (Power). On release it dispatches the key-up, so macOS sees the real hold time.
4. The service publishes the same usage pair (12 / 1) as `AppleACPIButton`. Without it the HID system ignores the events.

### Why polling and not an interrupt

I tried an interrupt through VoodooGPIO. On this hardware, pin 0's interrupt only fires when the button is **released**, whatever trigger type is configured (level-low, edge-falling, edge-rising, edge-both). A key-down while the button is still held needs the press itself, and that is only visible by reading the pin. So the kext polls: every 100 ms while idle, every 20 ms while the button is down.

## Requirements

- macOS 26 tested (build 25G241), SMBIOS `MacBookPro16,2`
- OpenCore
- No other kext dependencies

## Build

Push to GitHub. The workflow in `.github/workflows/build.yml` builds with clang against [MacKernelSDK](https://github.com/acidanthera/MacKernelSDK) and uploads `PWRBNotify.kext` as an artifact. Locally: `git clone --depth 1 https://github.com/acidanthera/MacKernelSDK && make`.

## Install

1. Copy `PWRBNotify.kext` to `EFI/OC/Kexts/`.
2. Add it under `Kernel → Add` in `config.plist`:
   - `BundlePath`: `PWRBNotify.kext`
   - `ExecutablePath`: `Contents/MacOS/PWRBNotify`
   - `PlistPath`: `Contents/Info.plist`
   - `Arch`: `x86_64`
3. Reboot.

## Verify

```
hidutil list | grep PWRBNotify
ioreg -r -c PWRBNotify -l -w0 | grep -E '"(build|presses|releases|last-hold-ms)"'
```

`hidutil` should show usage page 12, usage 1. `presses` and `releases` should rise by one per press.

## Tuning

`IDLE_MS` (default 100) is the only value worth changing. Raising it to 100 halves the idle wakeups, but a press shorter than about 100 ms can be missed, and the measured hold time can be short by up to 100 ms. Use 50 if you wish.

## If it stops working after a macOS update

Check `hidutil list | grep PWRBNotify` first. If the line is missing or shows usage page 0, the usage-pair handling needs adjusting.

## Name

`PWRBNotify` is a leftover from the first attempt, which called an ACPI notify method. It no longer uses ACPI at all. Renaming means changing the class name, bundle ID and `config.plist` entry together, and it has no functional effect. So the name was kept.

## Credits

- [Acidanthera](https://github.com/acidanthera/MacKernelSDK) – MacKernelSDK.
- Apple – IOKit and IOHID frameworks and kernel interfaces.
- [VoodooI2C](https://github.com/VoodooI2C/VoodooI2C) and [VoodooGPIO](https://github.com/VoodooI2C/VoodooGPIO) – Acknowledgement for code originating from their headers in an earlier IRQ-based implementation. Neither project is a dependency of the current polling implementation.

PWRBNotify is an independent, hardware-specific implementation. It is not affiliated with or endorsed by Huawei, Apple, or Acidanthera.
