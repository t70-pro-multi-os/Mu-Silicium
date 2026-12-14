// SPDX-License-Identifier: BSD-2-Clause-Patent
// acpiexec test of Silicium-ACPI .../t70pro/Tpm.asl. acpitest.py replaces the
// one PlatformRtMechanism store in PRMC with a call to TPRM below, which
// checks the 26-byte PRM buffer and plays the firmware handler's part.
// \MAIN returns the number of failed checks.
DefinitionBlock ("", "SSDT", 2, "TEST", "TPMTEST", 1)
{
    External (\_SB.TPM._STA, MethodObj)
    External (\_SB.TPM._DSM, MethodObj)
    External (\_SB.TPMS._STA, MethodObj)
    External (\_SB.TPM.MSIG, FieldUnitObj)
    External (\_SB.TPM.MVER, FieldUnitObj)
    External (\_SB.TPM.MSTA, FieldUnitObj)
    External (\_SB.TPM.PREQ, FieldUnitObj)
    External (\_SB.TPM.PPAR, FieldUnitObj)
    External (\_SB.TPM.PLST, FieldUnitObj)
    External (\_SB.TPM.PRSP, FieldUnitObj)
    External (\_SB.TPM.MMOR, FieldUnitObj)
    External (\_SB.TPM.MNTF, FieldUnitObj)

    Name (TCNT, Zero)              // PRM calls
    Name (TGID, Buffer (0x10) {})  // GUID of the last call
    Name (TBAD, Zero)              // malformed PRM buffers
    Name (TPST, Zero)              // PRM status to answer
    Name (THST, Zero)              // handler EFI_STATUS to answer
    Name (TNTF, Zero)              // answer as if the handler committed
    Name (TFAL, Zero)              // failed checks

    Method (TPRM, 1, Serialized)
    {
        If (LOr (LNotEqual (SizeOf (Arg0), 26), LNotEqual (DerefOf (Arg0 [0x09]), Zero)))
        {
            TBAD++
        }

        TGID = Mid (Arg0, 0x0A, 0x10)
        TCNT++
        If (TNTF)
        {
            \_SB.TPM.MNTF = One
        }

        Local0 = Buffer (26) {}
        CreateByteField (Local0, Zero, PSTA)
        CreateQWordField (Local0, One, HSTA)
        PSTA = TPST
        HSTA = THST
        Return (Local0)
    }

    Method (TCHK, 2, NotSerialized)
    {
        If (LNot (Arg0))
        {
            TFAL++
            Debug = Concatenate ("FAIL ", Arg1)
        }
    }

    Method (MAIN, 0, Serialized)
    {
        Name (USTR, Buffer (0x10) {})
        Name (UPPI, Buffer (0x10) {})
        Name (UMOR, Buffer (0x10) {})
        Name (GRUN, Buffer (0x10) {})
        Name (GSYN, Buffer (0x10) {})
        USTR = ToUUID ("6bbf6cab-5463-4714-b7cd-f0203c0368d4")
        UPPI = ToUUID ("3dddfaa6-361b-4eb4-a424-8d10089d1653")
        UMOR = ToUUID ("376054ed-cc13-4675-901c-4756d7f2d45d")
        GRUN = ToUUID ("1503a67c-19a3-4a57-b3c3-c5daa3ce1071")
        GSYN = ToUUID ("9488426a-ddd2-4799-a513-bf7cb1f98652")

        // Presence follows the mailbox.
        TCHK (LEqual (\_SB.TPM._STA (), Zero), "sta before firmware")
        \_SB.TPM.MSIG = 0x424D5445
        \_SB.TPM.MVER = One
        \_SB.TPM.MSTA = One
        TCHK (LEqual (\_SB.TPM._STA (), 0x0F), "sta ready")
        TCHK (LEqual (\_SB.TPMS._STA (), 0x0F), "store sta ready")
        \_SB.TPM.MSTA = 0x02
        TCHK (LEqual (\_SB.TPM._STA (), 0x0F), "sta failure mode")
        \_SB.TPM.MSTA = 0x03
        TCHK (LEqual (\_SB.TPM._STA (), Zero), "sta stopped")
        TCHK (LEqual (\_SB.TPMS._STA (), Zero), "store sta stopped")
        \_SB.TPM.MSTA = One
        \_SB.TPM.MVER = 0x02
        TCHK (LEqual (\_SB.TPM._STA (), Zero), "sta other layout")
        \_SB.TPM.MVER = One

        // Start method 2.
        TCHK (LEqual (\_SB.TPM._DSM (USTR, Zero, Zero, Package () {}), Buffer () { 0x03 }), "start query")
        TCNT = Zero
        TCHK (LEqual (\_SB.TPM._DSM (USTR, Zero, One, Package () {}), Zero), "start ok")
        TCHK (LEqual (TCNT, One), "start one prm call")
        TCHK (LEqual (TGID, GRUN), "start runs the start handler")
        TPST = One
        TCHK (LEqual (\_SB.TPM._DSM (USTR, One, One, Package () {}), One), "start prm failure")
        TPST = Zero
        THST = 0x8000000000000002
        TCHK (LEqual (\_SB.TPM._DSM (USTR, Zero, One, Package () {}), One), "start handler failure")
        THST = Zero
        TCHK (LEqual (\_SB.TPM._DSM (USTR, Zero, 0x02, Package () {}), One), "start unknown function")

        // A commit raises one store notification and is acknowledged.
        TNTF = One
        TCHK (LEqual (\_SB.TPM._DSM (USTR, Zero, One, Package () {}), Zero), "start with commit")
        TNTF = Zero
        TCHK (LEqual (\_SB.TPM.MNTF, Zero), "commit flag cleared")

        // Physical presence interface 1.3.
        TCHK (LEqual (\_SB.TPM._DSM (UPPI, One, Zero, Package () {}), Buffer () { 0xFF, 0x01 }), "ppi query")
        TCHK (LEqual (\_SB.TPM._DSM (UPPI, One, One, Package () {}), "1.3"), "ppi version")
        TCNT = Zero
        TCHK (LEqual (\_SB.TPM._DSM (UPPI, One, 0x02, Package () { 0x05 }), Zero), "ppi submit clear")
        TCHK (LAnd (LEqual (\_SB.TPM.PREQ, 0x05), LEqual (\_SB.TPM.PPAR, Zero)), "ppi clear queued")
        TCHK (LAnd (LEqual (TCNT, One), LEqual (TGID, GSYN)), "ppi submit syncs")
        TCHK (LEqual (\_SB.TPM._DSM (UPPI, One, 0x02, Package () { 0x06 }), One), "ppi submit unsupported")
        TCHK (LAnd (LEqual (TCNT, One), LEqual (\_SB.TPM.PREQ, 0x05)), "ppi unsupported left alone")
        TCHK (LEqual (\_SB.TPM._DSM (UPPI, One, 0x07, Package () { 0x17, 0x03 }), Zero), "ppi submit2 banks")
        TCHK (LAnd (LEqual (\_SB.TPM.PREQ, 0x17), LEqual (\_SB.TPM.PPAR, 0x03)), "ppi banks queued")
        TCHK (LEqual (\_SB.TPM._DSM (UPPI, One, 0x07, Package () { 0x16 }), Zero), "ppi submit2 clear")
        TCHK (LAnd (LEqual (\_SB.TPM.PREQ, 0x16), LEqual (\_SB.TPM.PPAR, Zero)), "ppi submit2 default parameter")
        TCHK (LEqual (\_SB.TPM._DSM (UPPI, One, 0x07, Package () { 0x63 }), One), "ppi submit2 unsupported")
        TPST = One
        TCHK (LEqual (\_SB.TPM._DSM (UPPI, One, 0x07, Package () { 0x05 }), 0x02), "ppi submit2 failure")
        TPST = Zero
        \_SB.TPM.PREQ = 0x17
        \_SB.TPM.PPAR = 0x03
        Local0 = \_SB.TPM._DSM (UPPI, One, 0x03, Package () {})
        TCHK (LAnd (LEqual (SizeOf (Local0), 0x02), LAnd (LEqual (DerefOf (Local0 [Zero]), Zero),
              LEqual (DerefOf (Local0 [One]), 0x17))), "ppi pending revision 1")
        Local0 = \_SB.TPM._DSM (UPPI, 0x02, 0x03, Package () {})
        TCHK (LAnd (LEqual (SizeOf (Local0), 0x03), LAnd (LEqual (DerefOf (Local0 [One]), 0x17),
              LEqual (DerefOf (Local0 [0x02]), 0x03))), "ppi pending revision 2")
        TCHK (LEqual (\_SB.TPM._DSM (UPPI, One, 0x04, Package () {}), 0x02), "ppi transition is reboot")
        \_SB.TPM.PLST = 0x16
        \_SB.TPM.PRSP = 0xFFFFFFF1
        Local0 = \_SB.TPM._DSM (UPPI, One, 0x05, Package () {})
        TCHK (LAnd (LEqual (SizeOf (Local0), 0x03), LAnd (LEqual (DerefOf (Local0 [One]), 0x16),
              LEqual (DerefOf (Local0 [0x02]), 0xFFFFFFF1))), "ppi last response")
        TCHK (LEqual (\_SB.TPM._DSM (UPPI, One, 0x06, Package () { "en" }), 0x03), "ppi language")
        TCHK (LEqual (\_SB.TPM._DSM (UPPI, One, 0x08, Package () { 0x16 }), 0x04), "ppi clear allowed")
        TCHK (LEqual (\_SB.TPM._DSM (UPPI, One, 0x08, Package () { 0x18 }), 0x04), "ppi eps allowed")
        TCHK (LEqual (\_SB.TPM._DSM (UPPI, One, 0x08, Package () { Zero }), 0x04), "ppi no-op allowed")
        TCHK (LEqual (\_SB.TPM._DSM (UPPI, One, 0x08, Package () { 0x06 }), Zero), "ppi enable not implemented")
        TCHK (LEqual (\_SB.TPM._DSM (UPPI, One, 0x09, Package () {}), Buffer () { Zero }), "ppi unknown function")

        // Memory overwrite request.
        TCHK (LEqual (\_SB.TPM._DSM (UMOR, One, Zero, Package () {}), Buffer () { 0x03 }), "mor query")
        TCNT = Zero
        TCHK (LEqual (\_SB.TPM._DSM (UMOR, One, One, Package () { One }), Zero), "mor set")
        TCHK (LAnd (LEqual (\_SB.TPM.MMOR, One), LAnd (LEqual (TCNT, One), LEqual (TGID, GSYN))), "mor synced")
        TPST = One
        TCHK (LEqual (\_SB.TPM._DSM (UMOR, One, One, Package () { Zero }), One), "mor failure")
        TPST = Zero
        TCHK (LEqual (\_SB.TPM._DSM (UMOR, One, 0x02, Package () {}), One), "mor unknown function")

        TCHK (LEqual (\_SB.TPM._DSM (ToUUID ("00000000-0000-0000-0000-000000000000"), Zero, Zero,
              Package () {}), Buffer () { Zero }), "unknown uuid")
        Return (TFAL + TBAD)
    }
}
