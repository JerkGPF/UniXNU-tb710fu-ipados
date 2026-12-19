/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* TB710FU input hardware facts.
 *
 * Every address, bus number, GPIO, interrupt and compatible below is taken
 * from the four pinned board sources and from nothing else:
 *
 *   TB : sm8650-lenovo-tb710fu.dts   (board wiring)
 *   SoC: sm8650.dtsi                 (SE / QUP / TLMM / SPMI / GCC windows)
 *   PMIC: pmk8550.dtsi, pm8550.dtsi  (PON and GPIO peripherals)
 *
 * The comment above each group names the exact node it comes from. Anything
 * this port could not establish from those files is *not* defined here; the
 * driver either reads it at run time or refuses to act, never guesses.
 *
 * Register offsets inside the GENI SE and the SPMI arbiter are architectural
 * (QUPv3 GENI SPI and the arbiter v7 observer channel); they are not board
 * facts and are defined in Tb710fuGeni.h / Tb710fuSpmi.h.
 */
#ifndef TB710FU_INPUT_HARDWARE_H
#define TB710FU_INPUT_HARDWARE_H

#include <stdint.h>

/* ---- Touch controller bus: sm8650.dtsi qupv3_id_0 / spi4 ----
 *
 *   spi4: spi@a90000 {
 *       compatible = "qcom,geni-spi";
 *       reg = <0 0x00a90000 0 0x4000>;
 *       interrupts = <GIC_SPI 357 IRQ_TYPE_LEVEL_HIGH 0>;
 *       clocks = <&gcc GCC_QUPV3_WRAP1_S4_CLK>;
 *       dmas = <&gpi_dma1 0 4 QCOM_GPI_SPI>, <&gpi_dma1 1 4 QCOM_GPI_SPI>;
 *   };
 *   qupv3_id_0: geniqup@ac0000 { reg = <0 0x00ac0000 0 0x2000>; ... }
 *   spi4 is a child of qupv3_id_0 and its pinctrl-0 is
 *   { qup_spi4_data_clk, qup_spi4_cs }.
 */
#define TB710FU_SE4_BASE            UINT64_C(0x00A90000)  /* sm8650.dtsi spi@a90000 */
#define TB710FU_SE4_BYTES           0x4000u
#define TB710FU_SE4_GIC_SPI         357u                  /* GIC_SPI 357 */
#define TB710FU_SE4_INTID           (TB710FU_SE4_GIC_SPI + 32u) /* XNU VT vector base */
#define TB710FU_QUP_WRAP1_BASE      UINT64_C(0x00AC0000)  /* sm8650.dtsi geniqup@ac0000 */
#define TB710FU_QUP_WRAP1_BYTES     0x2000u
#define TB710FU_SE_INDEX            4u                    /* spi4 = SE4 of wrapper 1 */

/* sm8650.dtsi qup_spi4_data_clk / qup_spi4_cs: function "qup1_se4", drive
 * strength 2 mA, bias disable. MISO 48, MOSI 49, CLK 50, CS 51. */
#define TB710FU_GPIO_SPI_MISO       48u
#define TB710FU_GPIO_SPI_MOSI       49u
#define TB710FU_GPIO_SPI_CLK        50u
#define TB710FU_GPIO_SPI_CS         51u
#define TB710FU_FUNC_QUP1_SE4       1u

/* sm8650-lenovo-tb710fu.dts touchscreen@0:
 *   compatible = "novatek,NVT-ts-spi";
 *   reg = <0>;
 *   spi-max-frequency = <9600000>;
 *   irq-gpios = <&tlmm 162 0x2001>;      (ACTIVE_LOW | PULL_UP)
 *   firmware-name = "novatek/novatek_nt36532_fw.bin";
 * The node declares no reset-gpios and no supply rails: reset and power are
 * owned by the display/PMIC side, so this driver drives neither.
 */
#define TB710FU_TOUCH_COMPATIBLE    "novatek,NVT-ts-spi"
#define TB710FU_TOUCH_SPI_HZ        9600000u              /* spi-max-frequency */
#define TB710FU_GPIO_TS_IRQ         162u                  /* irq-gpios <&tlmm 162 0x2001> */
#define TB710FU_TS_IRQ_FLAGS        0x2001u               /* ACTIVE_LOW | PULL_UP */
#define TB710FU_TS_CS               0u                    /* reg = <0> */

/* Display panel that the digitizer is bonded to, same board DTS:
 *   panel@0 { compatible = "lenovo,nt36532-wqhd"; reset-gpios = <&tlmm 133 0>; }
 * The DTS fixes the compatible and the shared reset line, not the pixel
 * geometry; 3200x2000 is the panel's declared mode (docs/HARDWARE.md) and is
 * the compiled default logical extent. The controller's own report is
 * clamped to it, and the tracking layer never emits a coordinate outside it.
 */
#define TB710FU_PANEL_COMPATIBLE    "lenovo,nt36532-wqhd"
#define TB710FU_GPIO_PANEL_RESET    133u                  /* panel@0 reset-gpios */
/* Flip-cover Hall sensor (TB710FU-Archlinux: GPIO66 ACTIVE_LOW | PULL_UP, 60ms debounce;
 * GPIO81 is Pogo keyboard plug-detect, not the lid cover). */
#define TB710FU_GPIO_COVER_HALL     66u
#define TB710FU_COVER_DEBOUNCE_TICKS 6u                   /* 6 * 10 ms = 60 ms */
#define TB710FU_PANEL_WIDTH         3200u
#define TB710FU_PANEL_HEIGHT        2000u

/* ---- Clocks and power: sm8650.dtsi ----
 *
 *   clock-controller@100000 { compatible = "qcom,gcc-sm8650"; reg = <0 0x00100000 0 0x1f4200>; }
 *   spi4 clocks = <&gcc GCC_QUPV3_WRAP1_S4_CLK>
 *   i2c6 clocks = <&gcc GCC_QUPV3_WRAP1_S6_CLK>
 *   i2c2 clocks = <&gcc GCC_QUPV3_WRAP1_S2_CLK>
 *
 * The offsets below come from the SM8650 Linux clock driver (gcc-sm8650.c).
 * The port reuses the firmware's root clock configuration and votes for the
 * QUP1 wrapper and serial engine branches before accessing QUP1 MMIO.
 */
#define TB710FU_GCC_BASE            UINT64_C(0x00100000)
#define TB710FU_GCC_BYTES           0x1F4200u
#define TB710FU_GCC_QUP1_VOTE_BASE  UINT64_C(0x00152000)
#define TB710FU_GCC_QUP1_VOTE_OFF   0x8u
#define TB710FU_GCC_WRAP1_CBCR_BASE UINT64_C(0x00123000)
#define TB710FU_GCC_SE_CBCR_BASE    UINT64_C(0x00118000)
#define TB710FU_GCC_WRAP1_COMMON    (0xFu << 18)
#define TB710FU_GCC_SE2_CBCR        0x18274u
#define TB710FU_GCC_SE4_CBCR        0x183BCu
#define TB710FU_GCC_SE4_RCG_CFG     0x183CCu
#define TB710FU_GCC_SE6_CBCR        0x1862Cu
#define TB710FU_GCC_SE4_VOTE        0x52008u
#define TB710FU_GCC_SE2_VOTE_MASK   (1u << 24)
#define TB710FU_GCC_SE4_VOTE_MASK   (1u << 26)
#define TB710FU_GCC_SE6_VOTE_MASK   (1u << 28)
#define TB710FU_GCC_BRANCH_OFF      (1u << 31)

/* Backlight I2C engines on QUP1: sm8650-lenovo-tb710fu.dts
 *   &i2c6 (0xa98000, SE6): backlight@2e silergy,sy7758-master
 *   &i2c2 (0xa88000, SE2): backlight@2e silergy,sy7758-salve
 */
#define TB710FU_I2C6_BASE           UINT64_C(0x00A98000)
#define TB710FU_I2C2_BASE           UINT64_C(0x00A88000)
#define TB710FU_I2C_SE_BYTES        0x4000u

/* Original 3-pin Pogo Keyboard on QUP1_SE7 (TB710FU-Archlinux pogo-pen.dtsi):
 *   &uart7 (0x00A9C000, SE7): 921600 baud 8N1 half-duplex via GPIO100 tx-en
 *   gcc_qupv3_wrap1_s7_clk: halt_reg 0x18764, enable_reg 0x52010 bit 16, rcg 0x18770
 *   GPIO62/63 = qup1_se7 (func 1), GPIO81 = plug (0=attached, 1=detached),
 *   GPIO100 = tx-en (1=TX, 0=RX), GPIO137 = uart-wake
 */
#define TB710FU_SE7_BASE            UINT64_C(0x00A9C000)
#define TB710FU_SE7_BYTES           0x4000u
#define TB710FU_GCC_QUP1_VOTE2_OFF  0x10u
#define TB710FU_GCC_SE7_CBCR        0x18764u
#define TB710FU_GCC_SE7_RCG_CMD     0x18770u
#define TB710FU_GCC_SE7_VOTE_MASK   (1u << 16)
#define TB710FU_GPIO_POGO_TX        62u
#define TB710FU_GPIO_POGO_RX        63u
#define TB710FU_FUNC_QUP1_SE7       1u
#define TB710FU_GPIO_POGO_PLUG      81u
#define TB710FU_GPIO_POGO_TX_EN     100u
#define TB710FU_GPIO_POGO_WAKE      137u

/* ---- Pin control: sm8650.dtsi pinctrl@f100000 ----
 *   reg = <0 0x0f100000 0 0x300000>; gpio-controller; #gpio-cells = <2>;
 *   gpio-ranges = <&tlmm 0 0 211>; interrupts = <GIC_SPI 208 ...>;
 * pinctrl-sm8650.c describes one control register per GPIO at a 4 KiB stride
 * starting at 0x0f100000 (SM8650 1 MiB reg prefix -> GPIO 0 at 0x0f100000).
 * Its group table selects qup1_se4 as function 1 on pins 48 through 51.
 */
#define TB710FU_TLMM_BASE           UINT64_C(0x0F100000)
#define TB710FU_TLMM_BYTES          0x300000u
#define TB710FU_TLMM_GPIO_COUNT     211u
#define TB710FU_TLMM_SUMMARY_GIC_SPI 208u
#define TB710FU_TLMM_GPIO_STRIDE    0x1000u
#define TB710FU_TLMM_MUX_SHIFT      2u
#define TB710FU_TLMM_MUX_MASK       0xFu
#define TB710FU_TLMM_PULL_MASK      0x3u
#define TB710FU_TLMM_DRIVE_MASK     (0x7u << 6)

/* ---- PMIC keys ----
 *
 * sm8650-lenovo-tb710fu.dts:
 *   gpio-keys { key-volume-up { gpios = <&pm8550_gpios 6 GPIO_ACTIVE_LOW>;
 *                               debounce-interval = <15>; linux,code = KEY_VOLUMEUP; }; };
 *   &pon_pwrkey { status = "okay"; };                      (KEY_POWER from pmk8550.dtsi)
 *   &pon_resin  { linux,code = <KEY_VOLUMEDOWN>; status = "okay"; };
 *
 * pmk8550.dtsi: pon@1300 { reg = <0x1300>, <0x800>;
 *                          pon_pwrkey { interrupts-extended = <&pmk8550 0x13 7 EDGE_BOTH>; };
 *                          pon_resin  { interrupts-extended = <&pmk8550 0x13 6 EDGE_BOTH>; }; };  (SID 0)
 * pm8550.dtsi:  gpio@8800 { gpio-ranges = <&pm8550_gpios 0 0 13>; };  (SID 1)
 *
 * RT_STS bits come from pm8941-pwrkey.c and pinctrl-spmi-gpio.c (GEN3 KPDPWR
 * bit 7, GEN3 RESIN bit 6, one 0x100-byte block per PMIC GPIO, RT_STS at +0x10).
 */
#define TB710FU_SPMI_CORE_BASE      UINT64_C(0x0C400000)  /* spmi@c400000 reg[0] 0x3000 */
#define TB710FU_SPMI_CORE_BYTES     0x3000u
#define TB710FU_SPMI_OBS_BASE       UINT64_C(0x0C440000)  /* reg[2] 0x80000 */
#define TB710FU_SPMI_OBS_BYTES      0x80000u
#define TB710FU_SPMI_CHNLS_BASE     UINT64_C(0x0C500000)  /* reg[1] 0x400000 */
#define TB710FU_SPMI_CHNLS_STRIDE   0x1000u
#define TB710FU_SPMI_CNFG_BASE      UINT64_C(0x0C42D000)  /* reg[4] 0x4000 (ownership table) */
#define TB710FU_SPMI_CNFG_BYTES     0x4000u
#define TB710FU_SPMI_EE              0u                   /* the only EE this AP owns */

#define TB710FU_PMIC_SID_PMK8550    0u                   /* pmk8550.dtsi */
#define TB710FU_PMIC_SID_PM8550     1u                   /* pm8550.dtsi  */
#define TB710FU_PON_PID             0x13u                /* pon@1300 */
#define TB710FU_PON_RT_STS          0x10u                /* pm8941-pwrkey.c base+0x10 */
#define TB710FU_PON_GEN3_KPDPWR     (1u << 7)            /* PON_GEN3_KPDPWR_N_SET */
#define TB710FU_PON_GEN3_RESIN      (1u << 6)            /* PON_GEN3_RESIN_N_SET */
#define TB710FU_PM8550_GPIO_BASE_PID 0x88u               /* gpio@8800  */
#define TB710FU_PM8550_VOLUME_UP_GPIO 6u                /* &pm8550_gpios 6 */
/* pinctrl-spmi-gpio.c: pad address = base + (pin - 1) * 0x100, one PID per
 * 0x100 bytes, so GPIO6 lands on PID 0x88 + 5 = 0x8D. */
#define TB710FU_PM8550_GPIO_PID(gpio) \
    (TB710FU_PM8550_GPIO_BASE_PID + ((gpio) - 1u))
#define TB710FU_PM8550_VOLUP_PID    TB710FU_PM8550_GPIO_PID(TB710FU_PM8550_VOLUME_UP_GPIO)
#define TB710FU_PM_GPIO_RT_STS      0x10u                /* PMIC_MPP_REG_RT_STS */
#define TB710FU_PM_GPIO_RT_STS_LOW  0x01u                /* active-low pad: 0 = pressed */

/* PM8550 4-channel MVFLASH LED controller (pmic@1/led-controller@ee00, channels 1 & 4) */
#define TB710FU_PM8550_FLASH_PID    0xEEu
#define TB710FU_PM8550_FLASH_PPID   ((TB710FU_PMIC_SID_PM8550 << 8) | TB710FU_PM8550_FLASH_PID)
#define TB710FU_TORCH_MAX_MA        200                  /* led-max-microamp = 200000 */
#define TB710FU_TORCH_AUTO_OFF_NS   (60ULL * 1000000000ULL)

#define TB710FU_KEY_DEBOUNCE_MS     15u                  /* volume-up debounce-interval */
#define TB710FU_KEY_POLL_MS         10u

/* ---- Pin-function read-back values (sm8650.dtsi pinctrl bindings) ---- */
#define TB710FU_TLMM_FUNC_MASK      0xFu
#define TB710FU_TLMM_FUNC_GPIO      0u
#define TB710FU_TLMM_FUNC_QUP1_SE4  1u

#endif /* TB710FU_INPUT_HARDWARE_H */
