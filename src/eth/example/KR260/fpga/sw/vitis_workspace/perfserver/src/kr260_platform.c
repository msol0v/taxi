/* SPDX-License-Identifier: MIT */
#include "kr260_platform.h"
#include "xil_smc.h"
#include "xil_printf.h"


/*Без этого кода ошибка вылетает если запускать не по jtag, а через u-boot, потому что загрузчик уже настроил доступы*/

/* PM API IDs and argument packing from Xilinx ATF/U-Boot ZynqMP PM ABI. */
static uint32_t pm_write(uint32_t address, uint32_t mask, uint32_t value)
{
    XSmc_OutVar result = Xil_Smc(MMIO_WRITE_SMC_FID,
        ((uint64_t)mask << 32) | address, value, 0, 0, 0, 0, 0);
    return (uint32_t)result.Arg0;
}

static uint32_t configure_width(uint32_t address, uint32_t mask, uint32_t value)
{
    XSmc_OutVar before = Xil_Smc(MMIO_READ_SMC_FID, address, 0, 0, 0, 0, 0, 0);
    uint32_t status = pm_write(address, mask, value);
    XSmc_OutVar after = Xil_Smc(MMIO_READ_SMC_FID, address, 0, 0, 0, 0, 0, 0);
    if (!status && !(uint32_t)after.Arg0) {
        xil_printf("AFI %08x: %08x -> %08x\r\n", address,
            (uint32_t)(before.Arg0 >> 32), (uint32_t)(after.Arg0 >> 32));
        if (((uint32_t)(after.Arg0 >> 32) & mask) != value) return 1U;
    }
    return status ? status : (uint32_t)after.Arg0;
}

int kr260_platform_init(void)
{
    uint32_t status;
    XSmc_OutVar result;

    /* A bitstream does not execute psu_init.c. U-Boot's FSBL can leave HPM0
     * at 128 bits, whereas zynq_dma_bd.tcl uses 32. This makes DMA reads at
     * offsets 4/8/12 return zero and discards writes on the upper byte lanes.
     * Do this BEFORE the first access to PL; DDR/UART/clocks are left running.
     * Preserve HPM1 and all unrelated bits. */
    status = configure_width(0xFD615000U, 0x300U, 0U);
    if (status != 0U) {
        xil_printf("ERROR: ATF HPM0 width setup failed: %u\r\n", status);
        return 0;
    }
    /* Release AFI FM0 if the boot firmware left the unused port in reset.
     * PM_RESET_ASSERT: reset ID 1010, action RELEASE=0. */
    result = Xil_Smc(PM_ASSERT_SMC_FID, 1010U, 0, 0, 0, 0, 0, 0);
    if ((uint32_t)result.Arg0 != 0U) {
        xil_printf("ERROR: ATF HPC0 reset release failed: %u\r\n",
                   (uint32_t)result.Arg0);
        return 0;
    }
    /* Configure the port after releasing its reset, as psu_afi_config does. */
    if ((status = configure_width(0xFD360000U, 3U, 0U)) != 0U ||
        (status = configure_width(0xFD360014U, 3U, 0U)) != 0U) {
        xil_printf("ERROR: ATF HPC0 width setup failed: %u\r\n", status);
        return 0;
    }
    xil_printf("PS/PL configured: HPM0=32-bit, HPC0=128-bit\r\n");
    return 1;
}
