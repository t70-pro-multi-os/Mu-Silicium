# T70 SD bus width

2026-12-22. After CMD7 `CardSetBusMode` sends CMD55 and ACMD6 with argument 2
(`mmc_app_set_bus_width`, sd_ops.c:111) and then sets the host to four data lines
(SDC_CFG bits 17:16). The stock device tree has bus-width 4 for this slot (node
mmc@11240000 in analysis/stock-fdt/effective.dtb). Linux looks into the SCR before
ACMD6 (sd.c:1546-1552); here the card is asked directly, because a refusal has a
way back. SdDxe never changes the width. eMMC keeps one data line, and CMD6
without CMD55 is still the 64-byte function switch, which needs a clock setting
above 25 MHz and is not used on this board.

If the card does not report APP_CMD, does not answer ACMD6, or answers with a CRC
error, OUT_OF_RANGE or ERROR, its width is unknown. It is then power-cycled and
identified again, at 3.3 V with four data lines and, if that fails too, with one.
Linux also gives the card up after such an error and starts again from a power-on.

The SCR (ACMD51, sd_ops.c:285) is the first data block at the new voltage and
width. A card that answers commands but delivers broken blocks takes the same way
down. 3.3 V with one data line is not checked: nothing is left to try after it.

MsdcTest covers each refusal and broken blocks, alone and together with each failed
1.8 V switch, on cards with and without UHS-I. Its card returns broken blocks to a
host on another width. Reads over four lines were not measured on the device.
