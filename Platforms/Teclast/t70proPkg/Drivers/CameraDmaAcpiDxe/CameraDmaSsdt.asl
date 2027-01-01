// SPDX-License-Identifier: BSD-2-Clause-Patent
// Runtime camera DMA ownership, installed by CameraDmaAcpiDxe at EndOfDxe.
// The DXE replaces the single 0xA5A5A5A5 base marker before installing this
// table. CAMS.CDMA returns this exact _CRS resource buffer.
DefinitionBlock ("", "SSDT", 2, "T70PRO", "T70CDMR", 1)
{
    External (\_SB.CAMS, DeviceObj)

    Scope (\_SB)
    {
        Device (CDMR)
        {
            Name (_HID, EisaId ("PNP0C02"))
            Name (_UID, "T70CameraDma")
            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0xA5A5A5A5, 0x01000000, CMR0)
            })
        }
    }

    Scope (\_SB.CAMS)
    {
        Method (CDMA, 0, NotSerialized)
        {
            Return (\_SB.CDMR._CRS)
        }
    }
}
