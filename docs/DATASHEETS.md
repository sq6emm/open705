# Datasheets

The design notes (`fpga/`, `ifdsp/`) cite these vendor documents. Their copyright stays with the vendors, so they are
**not stored in this repository**. Get them from the manufacturer and put them, under the file names below, in
`fpga/docs/datasheets/` and `ifdsp/docs/datasheets/` (both folders are git-ignored). The `.txt` files in
`ifdsp/docs/datasheets/` are plain-text extractions of the PDFs (`pdftotext`).

| File | Part | Manufacturer |
|---|---|---|
| `rza1h_datasheet.pdf` | RZ/A1H main CPU (R7S721000) | Renesas |
| `c10lp-51002_datasheet_683251.html`, `c10lp-51003_handbook_683777.html`, `c10lp_pin_connection_guidelines.html` | Cyclone 10 LP FPGA | Intel |
| `tms320c5517.pdf` | TMS320C5517 DV-DSP | Texas Instruments |
| `ad9266.pdf`, `ad9266_archive.pdf` | AD9266 ADC | Analog Devices |
| `ad9269.pdf` | AD9269 ADC | Analog Devices |
| `ad9643.pdf` | AD9643 ADC | Analog Devices |
| `ad9704_9705_9706_9707_revD.pdf`, `..._revG.pdf`, `..._archive.pdf` | AD9704/05/06/07 DAC | Analog Devices |
| `an-877_revA.pdf` | AN-877, high-speed converter SPI | Analog Devices |
| `adp2370_2371_archive.pdf` | ADP2370/ADP2371 buck regulator | Analog Devices |
| `ak4951.pdf` | AK4951 audio codec | AKM |
| `tpa0211.pdf` | TPA0211 audio amplifier | Texas Instruments |
| `tps62110.pdf`, `tps62300.pdf` | TPS62110 / TPS62300 buck regulators | Texas Instruments |
| `njg1650hb6.pdf` | NJG1650HB6 RF switch | Nisshinbo (JRC) |
| `is25lp016d.pdf` | IS25LP016D SPI flash | ISSI |
| `rum002n02.pdf` | RUM002N02 MOSFET | ROHM |
| `ldta114ee_lrc_mirror.pdf` | LDTA114EE digital transistor | LRC |

The ICOM IC-705 service manual is also not included. `tools/smview.sh` reads your own copy (`SM=<path to the PDF>`).
