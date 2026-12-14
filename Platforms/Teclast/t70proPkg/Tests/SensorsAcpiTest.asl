// Test-only SSDT; never added to firmware.
DefinitionBlock ("", "SSDT", 2, "TECLST", "SNSTEST ", 1)
{
    External (\_SB.SNS0.SSIG, FieldUnitObj)
    External (\_SB.SNS0.SVER, FieldUnitObj)
    External (\_SB.SNS0.SBYT, FieldUnitObj)
    External (\_SB.SNS0.SFLG, FieldUnitObj)
    External (\_SB.SNS0.SSHB, FieldUnitObj)
    External (\_SB.SNS0.SSHN, FieldUnitObj)
    External (\_SB.SNS0.SDTB, FieldUnitObj)
    External (\_SB.SNS0.SDTN, FieldUnitObj)
    External (\_SB.SNS0.SAXB, FieldUnitObj)
    External (\_SB.SNS0.SAXN, FieldUnitObj)
    Scope (\_SB)
    {
        // A complete ScpBootDxe record for scp_share at 0x7E000000/8 MiB.
        Method (SINI, 0, NotSerialized)
        {
            Store (0x48504353, \_SB.SNS0.SSIG)
            Store (0x1, \_SB.SNS0.SVER)
            Store (0x40, \_SB.SNS0.SBYT)
            Store (0xFF, \_SB.SNS0.SFLG)
            Store (0x7E000000, \_SB.SNS0.SSHB)
            Store (0x800000, \_SB.SNS0.SSHN)
            Store (0x7E2CA700, \_SB.SNS0.SDTB)
            Store (0x100000, \_SB.SNS0.SDTN)
            Store (0x7E76D800, \_SB.SNS0.SAXB)
            Store (0x13200, \_SB.SNS0.SAXN)
        }
        Method (SSET, 2, Serialized)
        {
            Switch (ToInteger (Arg0))
            {
                Case (0) { Store (Arg1, \_SB.SNS0.SSIG) }
                Case (1) { Store (Arg1, \_SB.SNS0.SVER) }
                Case (2) { Store (Arg1, \_SB.SNS0.SBYT) }
                Case (3) { Store (Arg1, \_SB.SNS0.SFLG) }
                Case (4) { Store (Arg1, \_SB.SNS0.SSHB) }
                Case (5) { Store (Arg1, \_SB.SNS0.SSHN) }
                Case (6) { Store (Arg1, \_SB.SNS0.SDTB) }
                Case (7) { Store (Arg1, \_SB.SNS0.SDTN) }
                Case (8) { Store (Arg1, \_SB.SNS0.SAXB) }
                Case (9) { Store (Arg1, \_SB.SNS0.SAXN) }
            }
        }
    }
}
