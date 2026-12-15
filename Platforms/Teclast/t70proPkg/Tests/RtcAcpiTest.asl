// SPDX-License-Identifier: BSD-2-Clause-Patent
// Test-only producer for the RTC0 handoff.
DefinitionBlock ("", "SSDT", 2, "T70PRO", "RTCTEST", 1)
{
    External (\_SB.RTC0.RSIG, FieldUnitObj)
    External (\_SB.RTC0.RLEN, FieldUnitObj)
    External (\_SB.RTC0.RBAS, FieldUnitObj)
    External (\_SB.RTC0.RIRQ, FieldUnitObj)

    Scope (\_SB)
    {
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
