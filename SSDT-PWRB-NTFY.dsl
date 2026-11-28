DefinitionBlock ("", "SSDT", 2, "HACK", "PWRBNTFY", 0x00000000)
{
    External (_SB_.PWRB, DeviceObj)

    Scope (\_SB.PWRB)
    {
        Method (PBNT, 0, NotSerialized)
        {
            Notify (\_SB.PWRB, 0x80) // Status Change
        }
    }
}
