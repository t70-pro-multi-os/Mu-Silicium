// SPDX-License-Identifier: BSD-2-Clause-Patent
DefinitionBlock ("", "SSDT", 2, "TECLST", "THRMTEST", 1)
{
    External (\_SB.AXCK.AXST, FieldUnitObj)
    External (\_SB.AXCK.AXSE, FieldUnitObj)
    External (\_SB.AXCK.AXCL, FieldUnitObj)
    External (\_SB.NTC0.TVST, FieldUnitObj)
    External (\_SB.NTC0.TVCL, FieldUnitObj)

    External (\_SB.NTC0.LVAS, FieldUnitObj)
    External (\_SB.NTC0.LVDS, FieldUnitObj)
    External (\_SB.NTC0.LMN0, FieldUnitObj)
    External (\_SB.NTC0.LIN0, FieldUnitObj)
    External (\_SB.NTC0.LTH0, FieldUnitObj)
    External (\_SB.NTC0.LMN1, FieldUnitObj)
    External (\_SB.NTC0.LIN1, FieldUnitObj)
    External (\_SB.NTC0.LTH1, FieldUnitObj)
    External (\_SB.NTC0.LMN2, FieldUnitObj)
    External (\_SB.NTC0.LIN2, FieldUnitObj)
    External (\_SB.NTC0.LTH2, FieldUnitObj)
    External (\_SB.NTC0.LMN3, FieldUnitObj)
    External (\_SB.NTC0.LIN3, FieldUnitObj)
    External (\_SB.NTC0.LTH3, FieldUnitObj)

    Method (\_SB.VRST, 0, NotSerialized)
    {
        Return (Package () { \_SB.NTC0.LVAS, \_SB.NTC0.LVDS })
    }

    Method (\_SB.VRIN, 4, NotSerialized)
    {
        If (LEqual (Arg0, 0))
        {
            Store (Arg1, \_SB.NTC0.LMN0)
            Store (Arg2, \_SB.NTC0.LIN0)
            Store (Arg3, \_SB.NTC0.LTH0)
        }
        If (LEqual (Arg0, 1))
        {
            Store (Arg1, \_SB.NTC0.LMN1)
            Store (Arg2, \_SB.NTC0.LIN1)
            Store (Arg3, \_SB.NTC0.LTH1)
        }
        If (LEqual (Arg0, 2))
        {
            Store (Arg1, \_SB.NTC0.LMN2)
            Store (Arg2, \_SB.NTC0.LIN2)
            Store (Arg3, \_SB.NTC0.LTH2)
        }
        If (LEqual (Arg0, 3))
        {
            Store (Arg1, \_SB.NTC0.LMN3)
            Store (Arg2, \_SB.NTC0.LIN3)
            Store (Arg3, \_SB.NTC0.LTH3)
        }
    }

    Method (\_SB.VTST, 1, NotSerialized) { Store (Arg0, \_SB.NTC0.TVST) }
    Method (\_SB.VTRD, 0, NotSerialized)
    {
        Return (Package () { \_SB.NTC0.TVST, \_SB.NTC0.TVCL })
    }

    Method (\_SB.NSET, 1, NotSerialized) { Store (Arg0, \_SB.AXCK.AXST) }
    Method (\_SB.NGET, 0, NotSerialized)
    {
        Return (Package () { \_SB.AXCK.AXSE, \_SB.AXCK.AXCL })
    }
}
