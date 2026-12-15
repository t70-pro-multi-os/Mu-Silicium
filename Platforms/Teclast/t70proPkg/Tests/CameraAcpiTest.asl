// SPDX-License-Identifier: BSD-2-Clause-Patent
// Loaded only by ACPICA's simulated-memory test process.
DefinitionBlock ("", "SSDT", 2, "TECLST", "CAMTEST ", 1)
{
    External (\_SB.CWGT, FieldUnitObj)
    External (\_SB.CWCL, FieldUnitObj)
    External (\_SB.CIS4, FieldUnitObj)
    External (\_SB.CIS8, FieldUnitObj)
    External (\_SB.CID4, FieldUnitObj)
    External (\_SB.CID8, FieldUnitObj)
    External (\_SB.CIS2, FieldUnitObj)
    External (\_SB.CID2, FieldUnitObj)
    Scope (\_SB)
    {
        Method (CS2T, 2, NotSerialized)
        {
            Store (Arg0, CIS2)
            Store (Arg1, CID2)
        }
        // Wrapper status, wrapper clear, START of I2C4/I2C8, APDMA EN of I2C4/I2C8.
        Method (CSET, 6, NotSerialized)
        {
            Store (Arg0, CWGT)
            Store (Arg1, CWCL)
            Store (Arg2, CIS4)
            Store (Arg3, CIS8)
            Store (Arg4, CID4)
            Store (Arg5, CID8)
        }
        // The value last written to the clear alias.
        Method (CWRT, 0, NotSerialized) { Return (CWCL) }
    }
}
