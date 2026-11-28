# PWRBNotify
Test kext: 30 s after boot it calls the ACPI method PBNT on PWRB (PNP0C0C),
which fires Notify (PWRB, 0x80). Proves the macOS power-button path works
before wiring up the AMD GPIO interrupt (pin 0).
