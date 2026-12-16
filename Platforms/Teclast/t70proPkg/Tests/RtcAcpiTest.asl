// SPDX-License-Identifier: BSD-2-Clause-Patent
// Test-only RTC0 handoff producer and PRM transport substitute.
DefinitionBlock ("", "SSDT", 2, "T70PRO", "RTCTEST", 1)
{
    External (\_SB.RTC0.RSIG, FieldUnitObj)
    External (\_SB.RTC0.RLEN, FieldUnitObj)
    External (\_SB.RTC0.RBAS, FieldUnitObj)
    External (\_SB.RTC0.RIRQ, FieldUnitObj)
    External (\_SB.RTC0.TABI, FieldUnitObj)
    External (\_SB.RTC0.RCMD, FieldUnitObj)
    External (\_SB.RTC0.RTIM, FieldUnitObj)
    External (\_SB.RTC0.RVAL, FieldUnitObj)

    Scope (\_SB)
    {
        Name (RMCN, Zero)
        Name (RMPN, Zero)
        Name (RMCM, Zero)
        Name (RREQ, Buffer (16) {})
        Name (RMAP, Buffer (16) {})
        Name (RMVA, One)
        Name (RMAE, Zero)
        Name (RMRV, Zero)
        Name (RMER, Zero)

        Method (RTAB, 1, NotSerialized)
        {
            Store (Arg0, \_SB.RTC0.TABI)
        }

        Method (RMPB, 2, NotSerialized)
        {
            Store (Arg0, RMVA)
            Store (Arg1, RMAE)
        }

        Method (RMRP, 2, NotSerialized)
        {
            Store (Arg0, RMRV)
            Store (Arg1, RMER)
        }

        // The verifier redirects only the actual AML's PRM store here.
        Method (RPMK, 1, NotSerialized)
        {
            Increment (RMCN)
            If (LOr (LNotEqual (ObjectType (Arg0), 3), LNotEqual (SizeOf (Arg0), 26)))
            {
                Return (Buffer (26) { One })
            }
            If (LOr (LNotEqual (Mid (Arg0, Zero, 10), Buffer (10) {}),
                LNotEqual (Mid (Arg0, 10, 16), ToUUID ("6731b020-ba75-4daf-a88a-7be25ca4feaa"))))
            {
                Return (Buffer (26) { One })
            }

            Local0 = \_SB.RTC0.RCMD
            If (LEqual (Local0, 20))
            {
                Increment (RMPN)
                Store (\_SB.RTC0.RTIM, RMAP)
                Store (RMVA, \_SB.RTC0.RVAL)
                Local1 = RMAE
            }
            Else
            {
                Store (Local0, RMCM)
                Store (\_SB.RTC0.RTIM, RREQ)
                If (LEqual (Local0, One))
                {
                    Store (Buffer (16) { 0xEA, 7, 2, 28, 3, 4, 5, 1 }, \_SB.RTC0.RTIM)
                }
                Else
                {
                    Store (RMRV, \_SB.RTC0.RVAL)
                }
                Local1 = RMER
            }

            If (LEqual (Local1, One)) { Return (Buffer (26) { One }) }
            If (LEqual (Local1, 2)) { Return (Buffer (26) { Zero, 7, 0, 0, 0, 0, 0, 0, 0x80 }) }
            If (LEqual (Local1, 3)) { Return (Zero) }
            If (LEqual (Local1, 4)) { Return (Buffer (25) {}) }
            Return (Buffer (26) {})
        }

        Method (RTIR, 1, NotSerialized)
        {
            Store (Arg0, \_SB.RTC0.RIRQ)
        }

        Method (RCFG, 3, NotSerialized)
        {
            Store (Arg1, \_SB.RTC0.RLEN)
            Store (Arg2, \_SB.RTC0.RBAS)
            Store (Arg0, \_SB.RTC0.RSIG)
        }
    }
}
