// SPDX-License-Identifier: BSD-2-Clause-Patent
// Minimal DSDT fixture for evaluating the production camera DMA SSDT.
DefinitionBlock ("", "DSDT", 2, "T70LAB", "T70CDMAT", 1)
{
    Scope (\_SB)
    {
        Device (CAMS)
        {
            Name (_HID, "T70C0000")
        }
    }
}
