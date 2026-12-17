"""Minimal STM32L051 (IC-705 sub CPU IC901) model on Unicorn, for executing the REAL boot block,
RAM stub and application images without QEMU.

Behaviour follows RM0377 as modelled by the project's QEMU device
(<qemu7300>/qemu-machine/src/stm32l0_sub.c, read-only reference):
  - FLASH: PEKEYR/PRGKEYR unlock, PECR, SR (BSY for tprog per operation, EOP, error bits),
    word program (NOTZEROERR on a non-erased word, write dropped), page erase (ERASE|PROG + write
    anywhere in the 128-byte page -> zeros), data EEPROM at 0x08080000.
  - SPI1 slave link (one byte per spi_xfer(), TXE-underrun repeats the last byte, OVR), with the
    DMA1 channel 2 (RX) / 3 (TX) requests.
  - GPIO A/B/C/D/H with pin levels on the wire, EXTI lines 0..15, NVIC (no priorities, no nesting),
    SysTick, TIM2/6/21/22 counters, ADC1 single conversions, USART1/USART2 transmit capture,
    RCC ready flags and peripheral clock gating (a gated register reads 0 / ignores writes, and is
    recorded in gate_faults), STOP via WFI.
One instruction = one HCLK cycle at 16 MHz (as the QEMU machine runs it under -icount).
"""
import math, struct
from unicorn import Uc, UcError, UC_ARCH_ARM, UC_MODE_THUMB, UC_MODE_MCLASS, UC_HOOK_MEM_READ, \
    UC_HOOK_MEM_WRITE, UC_HOOK_CODE, UC_HOOK_MEM_UNMAPPED
from unicorn import arm_const as A

FLASH, FLASH_SIZE = 0x08000000, 0x10000
EEPROM, EEPROM_SIZE = 0x08080000, 0x800
RAM, RAM_SIZE = 0x20000000, 0x2000
SYSINFO = 0x1FF80000
HANG = 0x30000000                  # test-only code region (inject_hang)
TRAMP = 0x60000000                 # exception-return landing pad (0xE0000000.. is never executable on M-profile)
HZ = 16_000_000

GPIO_BASE = {'A': 0x50000000, 'B': 0x50000400, 'C': 0x50000800, 'D': 0x50000C00, 'H': 0x50001C00}
PORT_IDX = {'A': 0, 'B': 1, 'C': 2, 'D': 3, 'H': 5}
IDX_PORT = {v: k for k, v in PORT_IDX.items()}
GPIO_RESET_MODER = {'A': 0xEBFFFCFF, 'B': 0xFFFFFFFF, 'C': 0xFFFFFFFF, 'D': 0xFFFFFFFF, 'H': 0xFFFFFFFF}
GPIO_RESET_PUPDR = {'A': 0x24000000, 'B': 0, 'C': 0, 'D': 0, 'H': 0}

RCC = 0x40021000
RCC_CR, RCC_CFGR, RCC_IOPENR, RCC_AHBENR, RCC_APB2ENR, RCC_APB1ENR, RCC_CSR = \
    RCC, RCC + 0x0C, RCC + 0x2C, RCC + 0x30, RCC + 0x34, RCC + 0x38, RCC + 0x50
SPI1, DMA1, FLASHIF, ADC1, EXTI, SYSCFG, PWR = \
    0x40013000, 0x40020000, 0x40022000, 0x40012400, 0x40010400, 0x40010000, 0x40007000
USART1, USART2 = 0x40013800, 0x40004400
TIMERS = {'TIM2': 0x40000000, 'TIM6': 0x40001000, 'TIM21': 0x40010800, 'TIM22': 0x40011400}

# peripheral base (1 KiB block) -> (enable register, bit)
GATES = {
    0x50000000: (RCC_IOPENR, 0), 0x50000400: (RCC_IOPENR, 1), 0x50000800: (RCC_IOPENR, 2),
    0x50000C00: (RCC_IOPENR, 3), 0x50001C00: (RCC_IOPENR, 7),
    DMA1: (RCC_AHBENR, 0), FLASHIF: (RCC_AHBENR, 8), 0x40023000: (RCC_AHBENR, 12),
    SYSCFG: (RCC_APB2ENR, 0), 0x40010800: (RCC_APB2ENR, 2), 0x40011400: (RCC_APB2ENR, 5),
    ADC1: (RCC_APB2ENR, 9),
    SPI1: (RCC_APB2ENR, 12), USART1: (RCC_APB2ENR, 14),
    0x40000000: (RCC_APB1ENR, 0), 0x40001000: (RCC_APB1ENR, 4), USART2: (RCC_APB1ENR, 17),
    PWR: (RCC_APB1ENR, 28),
}

PECR_PELOCK, PECR_PRGLOCK, PECR_OPTLOCK, PECR_PROG, PECR_ERASE, PECR_FPRG, PECR_NZDIS = \
    1, 2, 4, 8, 1 << 9, 1 << 10, 1 << 23
SR_EOP, SR_WRPERR, SR_SIZERR, SR_NOTZERO = 2, 1 << 8, 1 << 10, 1 << 16

VREFINT_CAL, TS_CAL1, TS_CAL2 = 1671, 695, 915

CSR_PINRSTF, CSR_PORRSTF, CSR_SFTRSTF, CSR_IWDGRSTF = 1 << 26, 1 << 27, 1 << 28, 1 << 29
IWDG = 0x40003000
LSI_HZ = 37000                     # RM0377 / data sheet: LSI 26..56 kHz, typical 37 kHz (SubMcu.lsi_hz)

# board: the TEMP divider of the IC-705 MAIN unit, service manual p86 (crop x420..680 y560..700 pt):
# H3R3V - R948 (NTC, NTCG10) - node - R949 100k - Q921 drain; Q921 source GND, gate = TEMP_PWS (PB2 via R908 22R,
# R947 100k pull-down). Node -> R951 1k -> TEMP (PA5, ADC IN5) with C921 0.1 uF / C922 0.01 uF.
# Q921 off (PB2 low): no current, TEMP = H3R3V = full scale. Q921 on: TEMP = the NTC divider value, reached
# with the RC of node impedance (NTC || 100k, ~30..60k) and ~0.11 uF: tau of a few ms.
TEMP_TAU_NS = 4_000_000

IRQ_EXTI0_1, IRQ_EXTI2_3, IRQ_EXTI4_15 = 5, 6, 7
IRQ_USART1 = 27


class SubFault(Exception):
    pass


class SubMcu:
    def __init__(self, image, tprog_ns=20000, quantum=1000, eeprom=None):
        assert len(image) == FLASH_SIZE
        self.flash = bytearray(image)
        self.eeprom = bytearray(eeprom if eeprom else bytes(EEPROM_SIZE))
        self.tprog_cycles = max(1, tprog_ns * 16 // 1000)
        self.quantum = quantum
        self.cycles = 0
        self.uc = uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
        uc.ctl_set_cpu_model(A.UC_CPU_ARM_CORTEX_M0)
        uc.mem_map(0x00000000, FLASH_SIZE)
        uc.mem_map(FLASH, FLASH_SIZE)
        uc.mem_map(EEPROM, 0x1000)
        uc.mem_map(SYSINFO, 0x1000)
        uc.mem_map(RAM, RAM_SIZE)
        uc.mem_map(0x40000000, 0x30000)
        uc.mem_map(0x50000000, 0x2000)
        uc.mem_map(0xE000E000, 0x1000)
        uc.mem_map(TRAMP, 0x1000)
        uc.mem_write(TRAMP, b'\xfe\xe7' * 8)                       # b .
        info = bytearray(0x1000)
        struct.pack_into('<I', info, 0x00, 0x807000AA)             # option bytes (RDP level 0)
        struct.pack_into('<HHHH', info, 0x78, VREFINT_CAL, TS_CAL1, 64, TS_CAL2)
        uc.mem_write(SYSINFO, bytes(info))
        uc.hook_add(UC_HOOK_MEM_READ, self._rd, begin=0x40000000, end=0x4002FFFF)
        uc.hook_add(UC_HOOK_MEM_WRITE, self._wr, begin=0x40000000, end=0x4002FFFF)
        uc.hook_add(UC_HOOK_MEM_READ, self._rd, begin=0x50000000, end=0x50001FFF)
        uc.hook_add(UC_HOOK_MEM_WRITE, self._wr, begin=0x50000000, end=0x50001FFF)
        uc.hook_add(UC_HOOK_MEM_READ, self._rd, begin=0xE000E000, end=0xE000EFFF)
        uc.hook_add(UC_HOOK_MEM_WRITE, self._wr, begin=0xE000E000, end=0xE000EFFF)
        uc.hook_add(UC_HOOK_MEM_WRITE, self._flash_wr, begin=FLASH, end=FLASH + FLASH_SIZE - 1)
        uc.hook_add(UC_HOOK_MEM_WRITE, self._flash_wr, begin=EEPROM, end=EEPROM + EEPROM_SIZE - 1)
        uc.hook_add(UC_HOOK_MEM_WRITE, self._low_wr, begin=0, end=FLASH_SIZE - 1)
        uc.hook_add(UC_HOOK_CODE, self._tramp_hit, begin=TRAMP, end=TRAMP + 15)
        uc.hook_add(UC_HOOK_MEM_UNMAPPED, self._unmapped)
        # board / external world
        self.ext = {}                      # (port, bit) -> 0/1 driven from outside
        self.float_level = {}              # (port, bit) -> level of an undriven, unpulled pin
        self.matrix = [0, 0, 0]            # per IMR row: bit mask of IMS columns with a diode
        self.adc = {ch: 0 for ch in range(16)}
        self.vdda_mv, self.die_temp_c = 3300, 35
        self.lsi_hz = LSI_HZ
        self.iwdg_resets = 0
        self.console = bytearray()         # USART2 TDR bytes
        self.console_in = []               # bytes waiting in USART2 RDR
        self.fp_bytes = []                 # USART1 TDR bytes: (byte, PA10 level)
        self.fp_tc_at = 0
        self.pin_watch = {}                # (port, bit) -> callback(level)
        self.pinlog = []                   # (cycles, port, bit, level) of watched pins
        self.gate_faults = []
        self._idr = {}
        self.flash_ops = []                # ('erase'|'prog'|'denied'|'notzero', address)
        self.spi_log = []                  # (mosi, miso)
        self.fault = None
        self.in_reset = False
        self.reset_count = 0
        self.trace_io = None
        self.reset(por=True)

    # ------------------------------------------------------------------ reset
    def reset(self, por=False, cause=CSR_PINRSTF):
        """por: power-on (RAM cleared, flags = POR + PIN); otherwise the reset flags of RCC_CSR stay and the
        cause is added (RM0377: the flags are cleared only by RMVF; an internal reset also pulls NRST, so PINRSTF
        is set with SFTRSTF / IWDGRSTF). Any reset stops the IWDG (it is started by software only)."""
        uc = self.uc
        old_csr = getattr(self, 'reg', {}).get(RCC_CSR, 0) & 0xFF000000
        self.reg = {}
        self.reg[RCC_CR] = 0x300
        self.reg[RCC_AHBENR] = 0x100
        self.reg[RCC_CSR] = (CSR_PORRSTF | CSR_PINRSTF) if por else (old_csr | cause | CSR_PINRSTF)
        self.iwdg_on, self.iwdg_pr, self.iwdg_rlr, self.iwdg_unlocked = False, 0, 0xFFF, False
        self.iwdg_t0 = 0
        self.divider_fed_at = None
        for p, b in GPIO_BASE.items():
            self.reg[b] = GPIO_RESET_MODER[p]
            self.reg[b + 0x0C] = GPIO_RESET_PUPDR[p]
        self.pecr = PECR_PELOCK | PECR_PRGLOCK | PECR_OPTLOCK
        self.flash_sr = 0
        self.busy_until = 0
        self.key_stage = [0, 0]
        self.spi_cr1 = self.spi_cr2 = 0
        self.spi_sr = 2
        self.spi_rx = self.spi_tx = self.spi_last_tx = 0
        self.spi_ovr_dr_read = False
        self.spi_bitpos = self.spi_rxsh = self.spi_txsh = 0
        self.dma = {n: [0, 0, 0, 0] for n in range(1, 8)}      # ccr, cndtr, cpar, cmar
        self.dma_idx = {n: 0 for n in range(1, 8)}
        self._dma_reload = {n: 0 for n in range(1, 8)}
        self.dma_isr = 0
        self.dma_cselr = 0
        self.exti_imr = self.exti_rtsr = self.exti_ftsr = self.exti_pr = 0
        self.exticr = [0, 0, 0, 0]
        self.nvic_en = self.nvic_pend = 0
        self.vtor = 0
        self.scr = 0
        self.st_csr = self.st_rvr = 0
        self.st_t0 = self.st_seen = self.st_irq_seen = 0
        self.adc_isr = self.adc_cr = self.adc_dr = 0
        self.adc_queue = []
        self.tim_t0 = {k: 0 for k in TIMERS}
        self.tim_seen = {k: 0 for k in TIMERS}
        self.in_handler = False
        self.sleeping = False
        self.stop_mode_entries = getattr(self, 'stop_mode_entries', 0)
        self._tramp = False
        self._fix = []
        self._reset_req = False
        self.fault = None
        self.reset_count += 1
        self._idr = {}
        if por:
            uc.mem_write(RAM, bytes(RAM_SIZE))
        uc.mem_write(FLASH, bytes(self.flash))
        uc.mem_write(0, bytes(self.flash))
        uc.mem_write(EEPROM, bytes(self.eeprom))
        for r in range(A.UC_ARM_REG_R0, A.UC_ARM_REG_R12 + 1):
            uc.reg_write(r, 0)
        sp, pc = struct.unpack_from('<II', self.flash, 0)
        uc.reg_write(A.UC_ARM_REG_SP, sp)
        uc.reg_write(A.UC_ARM_REG_LR, 0xFFFFFFFF)
        try:
            uc.reg_write(A.UC_ARM_REG_PRIMASK, 0)
        except UcError:
            pass
        self.pc = pc & ~1
        self._levels = self._exti_levels()

    def nrst(self, level):
        """SCRES / NRST pin: 0 = held in reset, 1 = released (the reset happens at release)."""
        self._idr = {}
        if level == 0:
            self.in_reset = True
            self.iwdg_on = False
            self.reg = dict(self.reg)
            for p, b in GPIO_BASE.items():
                self.reg[b] = GPIO_RESET_MODER[p]
                self.reg[b + 0x0C] = GPIO_RESET_PUPDR[p]
        elif self.in_reset:
            self.in_reset = False
            self.reset()

    # ------------------------------------------------------------------ memory helpers
    def rd32(self, a):
        return struct.unpack('<I', self.uc.mem_read(a, 4))[0]

    def ram(self, a, n):
        return bytes(self.uc.mem_read(a, n))

    def flash_image(self):
        return bytes(self.flash)

    # ------------------------------------------------------------------ GPIO
    def _g(self, port, off):
        return self.reg.get(GPIO_BASE[port] + off, 0)

    def mode(self, port, bit):
        return (self._g(port, 0) >> (2 * bit)) & 3

    def wire(self, port, bit):
        """level on the board net"""
        m = self.mode(port, bit)
        if not self.in_reset:
            if m == 1:
                return (self._g(port, 0x14) >> bit) & 1
            if m == 2:
                return self._af_level(port, bit)
        e = self.ext.get((port, bit))
        if e is not None:
            return e
        if port == 'C' and bit < 3:                          # IMR rows: diode matrix + 100k pull-downs
            for c in range(8):
                if (self.matrix[bit] >> c) & 1 and self.mode('B', 8 + c) == 1 and \
                        (self._g('B', 0x14) >> (8 + c)) & 1:
                    return 1
            return 0
        if not self.in_reset and m != 3:
            pu = (self._g(port, 0x0C) >> (2 * bit)) & 3
            if pu == 1:
                return 1
            if pu == 2:
                return 0
        return self.float_level.get((port, bit), 0)

    def _af_level(self, port, bit):
        return 1                                             # idle level of a peripheral-driven pin

    def idr(self, port):
        v = self._idr.get(port)
        if v is not None:
            return v
        v = 0
        for bit in range(16):
            if self.mode(port, bit) != 3 and self.wire(port, bit):
                v |= 1 << bit
        self._idr[port] = v
        return v

    def set_pin(self, port, bit, level):
        self.ext[(port, bit)] = level
        self._pins_changed()

    def _exti_levels(self):
        v = 0
        for line in range(16):
            pi = (self.exticr[line // 4] >> (4 * (line % 4))) & 15 if hasattr(self, 'exticr') else 0
            port = IDX_PORT.get(pi)
            if port and self.mode(port, line) != 3 and self.wire(port, line):
                v |= 1 << line
        return v

    def _pins_changed(self):
        """call after changing ext / float_level / matrix by hand"""
        self._idr = {}
        fed = self.temp_fed_now()
        if fed and self.divider_fed_at is None:
            self.divider_fed_at = self.cycles
        elif not fed:
            self.divider_fed_at = None
        new = self._exti_levels()
        old = self._levels
        self._levels = new
        rise, fall = new & ~old, old & ~new
        self.exti_pr |= (rise & self.exti_rtsr) | (fall & self.exti_ftsr)
        for (port, bit), cb in self.pin_watch.items():
            lv = self.wire(port, bit)
            if cb[0] != lv:
                cb[0] = lv
                self.pinlog.append((self.cycles, port, bit, lv))
                if cb[1]:
                    cb[1](lv)

    def watch(self, port, bit, fn=None):
        self.pin_watch[(port, bit)] = [self.wire(port, bit), fn]

    # ------------------------------------------------------------------ SPI1 slave (main link)
    def _spi_active(self):
        cr1 = self.spi_cr1
        selected = not (cr1 & 0x200) or not (cr1 & 0x100)
        return not self.in_reset and bool(cr1 & 0x40) and not (cr1 & 4) and selected and \
            bool((self.reg.get(RCC_APB2ENR, 0) >> 12) & 1)

    def spi_clock(self, mosi, nbits=8):
        """The master clocks nbits (LSB first, as the link runs) - a whole byte or, for a disturbed
        transfer, a part of one. Bit level as on the chip (RM0377 SPI): the slave's shift register and
        its bit position are NOT reset by SPE = 0 (clocks while SPE = 0 are simply not seen); only an
        RCC SPI1 reset (APB2RSTR bit 12) or NRST puts it back to a byte boundary. TX buffer, RXNE and
        OVR also survive SPE = 0. Returns the MISO bits (unclocked positions read as the pin level)."""
        pin = 0xFF if (self.wire('B', 4) and not self.in_reset) else 0x00
        miso = 0
        for i in range(nbits):
            if self._spi_active():
                if self.spi_bitpos == 0:                     # a new frame starts: TX buffer -> shift register
                    self.spi_txsh = self.spi_last_tx if (self.spi_sr & 2) else self.spi_tx
                    self.spi_last_tx = self.spi_txsh
                    self.spi_sr |= 2
                    self._dma_service()
                    self.spi_rxsh = 0
                miso |= ((self.spi_txsh >> self.spi_bitpos) & 1) << i
                self.spi_rxsh |= ((mosi >> i) & 1) << self.spi_bitpos
                self.spi_bitpos += 1
                if self.spi_bitpos == 8:
                    self.spi_bitpos = 0
                    if self.spi_sr & 1:
                        self.spi_sr |= 0x40
                    else:
                        self.spi_rx = self.spi_rxsh
                        self.spi_sr |= 1
                    self._dma_service()
            else:
                miso |= ((pin >> i) & 1) << i
        return miso

    def spi_xfer(self, mosi):
        miso = self.spi_clock(mosi, 8)
        self.spi_log.append((mosi, miso))
        return miso

    def _spi_rcc_reset(self):
        self.spi_cr1 = self.spi_cr2 = 0
        self.spi_sr = 2
        self.spi_rx = self.spi_tx = self.spi_last_tx = 0
        self.spi_ovr_dr_read = False
        self.spi_bitpos = self.spi_rxsh = self.spi_txsh = 0
        self.spi_rcc_resets = getattr(self, 'spi_rcc_resets', 0) + 1

    def spi_link_ok(self):
        """SPI1 configured as the main CPU's SCIF3 needs it: slave, LSB first, CPOL 1, CPHA 1"""
        return (self.spi_cr1 & 0x87) == 0x83

    def _dma_ok(self, n, want_dir):
        ccr, cnt = self.dma[n][0], self.dma[n][1]
        if not (ccr & 1) or cnt == 0:
            return False
        if (self.dma_cselr >> (4 * (n - 1))) & 15 != 1 or (ccr >> 4) & 1 != want_dir or \
                self.dma[n][2] != SPI1 + 0x0C or not (self.reg.get(RCC_AHBENR, 0) & 1):
            self.fault = self.fault or 'DMA channel %d misconfigured for SPI1' % n
            return False
        return True

    def _dma_step(self, n):
        ch = self.dma[n]
        if ch[0] & 0x80:
            self.dma_idx[n] += 1
        ch[1] -= 1
        if ch[1] == 0:
            self.dma_isr |= 2 << (4 * (n - 1))
            if ch[0] & 0x20:                                 # CIRC
                ch[1] = self._dma_reload[n]
                self.dma_idx[n] = 0

    def _dma_service(self):
        for _ in range(4):
            did = False
            if (self.spi_cr2 & 1) and (self.spi_sr & 1) and self._dma_ok(2, 0):
                self.uc.mem_write(self.dma[2][3] + self.dma_idx[2], bytes([self.spi_rx & 0xFF]))
                self.spi_sr &= ~1
                self._dma_step(2)
                did = True
            if (self.spi_cr2 & 2) and (self.spi_sr & 2) and self._dma_ok(3, 1):
                self.spi_tx = self.uc.mem_read(self.dma[3][3] + self.dma_idx[3], 1)[0]
                self.spi_sr &= ~2
                self._dma_step(3)
                did = True
            if not did:
                break

    # ------------------------------------------------------------------ ADC
    def adc_sample12(self, ch):
        if ch < 16:
            if ch == 5:
                return self.temp_sample12()
            return self.adc.get(ch, 0) & 0xFFF
        ccr = self.reg.get(ADC1 + 0x308, 0)
        if ch == 17:
            return min(VREFINT_CAL * 3000 // self.vdda_mv, 4095) if ccr & (1 << 22) else 0
        if ch == 18:
            if not ccr & (1 << 23):
                return 0
            v30, slope = TS_CAL1 * 3000, (TS_CAL2 - TS_CAL1) * 3000 // 100
            return max(0, min(4095, (v30 + slope * (self.die_temp_c - 30)) // self.vdda_mv))
        return 0

    def temp_fed_now(self):
        """Q921 conducts: PB2 (TEMP_PWS) driven high"""
        return not self.in_reset and self.mode('B', 2) == 1 and bool((self._g('B', 0x14) >> 2) & 1)

    def temp_sample12(self):
        """TEMP (PA5): full scale while the divider is not fed, else self.adc[5] reached exponentially"""
        target = self.adc.get(5, 0) & 0xFFF
        if self.divider_fed_at is None:
            return 4095
        dt_ns = (self.cycles - self.divider_fed_at) * 1000 // 16
        k = math.exp(-dt_ns / TEMP_TAU_NS)
        return int(round(target + (4095 - target) * k))

    # ------------------------------------------------------------------ IWDG (RM0377 section IWDG)
    def iwdg_period_cycles(self):
        return (self.iwdg_rlr + 1) * (4 << min(self.iwdg_pr, 6)) * HZ // self.lsi_hz

    def _iwdg_check(self):
        if self.iwdg_on and self.cycles - self.iwdg_t0 >= self.iwdg_period_cycles():
            self.iwdg_resets += 1
            self.sleeping = False
            self.reset(cause=CSR_IWDGRSTF)

    def inject_fault(self):
        """test aid: an undefined instruction executes now (HardFault on the chip)"""
        self.inject_hang(code=b'\xfe\xde\xfe\xe7')                       # udf #254; b .

    def inject_hang(self, irq_off=False, code=None):
        """test aid: the CPU from now on loops at a fixed place (b .), with interrupts on (a main loop that
        hangs while SysTick / EXTI still run) or off. Code in an extra test-only region, not on the chip."""
        if not getattr(self, '_hang_mapped', False):
            self.uc.mem_map(HANG, 0x1000)
            self._hang_mapped = True
        self.uc.mem_write(HANG, code or (b'\x72\xb6\xfe\xe7' if irq_off else b'\x00\xbf\xfe\xe7'))   # cpsid i / nop; b .
        if self.in_handler:
            self._leave()
        self.pc = HANG
        self.sleeping = False

    def _adc_next(self):
        if not self.adc_queue:
            return
        ch = self.adc_queue.pop(0)
        res = (self.reg.get(ADC1 + 0x0C, 0) >> 3) & 3
        self.adc_dr = self.adc_sample12(ch) >> (2 * res)
        self.adc_isr |= 4                                    # EOC
        if not self.adc_queue:
            self.adc_isr |= 8                                # EOS
            self.adc_cr &= ~4

    # ------------------------------------------------------------------ register access
    def _gated(self, a):
        g = GATES.get(a & ~0x3FF)
        if g and not (self.reg.get(g[0], 0) >> g[1]) & 1:
            self.gate_faults.append((a, self.pc))
            return True
        return False

    def _rd(self, uc, access, addr, size, value, ud):
        a = addr & ~3
        v = 0 if self._gated(a) else self.io_read(a)
        uc.mem_write(a, struct.pack('<I', v & 0xFFFFFFFF))
        if self.trace_io:
            self.trace_io('R', addr, size, v)

    def _wr(self, uc, access, addr, size, value, ud):
        a = addr & ~3
        if size == 4:
            v = value & 0xFFFFFFFF
        else:
            sh = 8 * (addr & 3)
            mask = ((1 << (8 * size)) - 1) << sh
            base = 0 if (a & 0xFFF) in (0x18, 0x28) and a >= 0x50000000 and a < 0x50002000 else self.reg.get(a, 0)
            v = (base & ~mask) | ((value << sh) & mask)
        if self.trace_io:
            self.trace_io('W', addr, size, v)
        if self._gated(a):
            return
        self.io_write(a, v)

    def _tim(self, a):
        for k, b in TIMERS.items():
            if b <= a < b + 0x400:
                return k, a - b
        return None, 0

    def _tim_ticks(self, k):
        b = TIMERS[k]
        if not self.reg.get(b, 0) & 1:
            return self.reg.get(('cnt', k), 0), 0
        psc, arr = self.reg.get(b + 0x28, 0) & 0xFFFF, self.reg.get(b + 0x2C, 0xFFFF) & 0xFFFF
        t = (self.cycles - self.tim_t0[k]) // (psc + 1) + self.reg.get(('cnt', k), 0)
        return t % (arr + 1), t // (arr + 1)

    def io_read(self, a):
        r = self.reg
        if 0x50000000 <= a < 0x50002000:
            for p, b in GPIO_BASE.items():
                if a == b + 0x10:
                    return self.idr(p)
            return r.get(a, 0)
        if a == IWDG + 0x0C:
            return 0                                         # SR: PVU / RVU never busy here
        if a in (IWDG + 4, IWDG + 8):
            return self.iwdg_pr if a == IWDG + 4 else self.iwdg_rlr
        if a == SPI1:
            return self.spi_cr1
        if a == SPI1 + 4:
            return self.spi_cr2
        if a == SPI1 + 8:
            v = self.spi_sr
            if self.spi_ovr_dr_read:
                self.spi_sr &= ~0x40
                self.spi_ovr_dr_read = False
            return v
        if a == SPI1 + 0x0C:
            self.spi_sr &= ~1
            if self.spi_sr & 0x40:
                self.spi_ovr_dr_read = True
            return self.spi_rx
        if a == FLASHIF + 4:
            return self.pecr
        if a == FLASHIF + 0x18:
            return self.flash_sr | 8 | (1 if self.cycles < self.busy_until else 4)
        if a == FLASHIF + 0x1C:
            return 0x807000AA
        if DMA1 <= a < DMA1 + 0x400:
            o = a - DMA1
            if o == 0:
                return self.dma_isr
            if o == 0xA8:
                return self.dma_cselr
            if 8 <= o < 8 + 20 * 7:
                n, f = (o - 8) // 20 + 1, ((o - 8) % 20) // 4
                return self.dma[n][f] if f < 4 else 0
            return 0
        if a == EXTI:
            return self.exti_imr
        if a == EXTI + 8:
            return self.exti_rtsr
        if a == EXTI + 0x0C:
            return self.exti_ftsr
        if a == EXTI + 0x14:
            return self.exti_pr
        if SYSCFG + 8 <= a <= SYSCFG + 0x14:
            return self.exticr[(a - SYSCFG - 8) // 4]
        if a == SYSCFG + 0x20:
            return r.get(a, 0) | (1 << 30)
        if a == PWR + 4:
            return 8
        if a == ADC1:
            return self.adc_isr
        if a == ADC1 + 8:
            return self.adc_cr
        if a == ADC1 + 0x40:
            v = self.adc_dr
            self.adc_isr &= ~4
            self._adc_next()
            return v
        if a == USART1 + 0x1C:
            return 0x00600080 | (0x40 if self.cycles >= self.fp_tc_at else 0)
        if a == USART2 + 0x1C:
            return 0x006000C0 | (0x20 if self.console_in and (r.get(USART2, 0) & 5) == 5 else 0)
        if a == USART2 + 0x24:
            return self.console_in.pop(0) if self.console_in else 0
        k, o = self._tim(a)
        if k:
            if o == 0x24:
                return self._tim_ticks(k)[0]
            if o == 0x10:
                wraps = self._tim_ticks(k)[1]
                return (r.get(a, 0) & ~1) | (1 if wraps > self.tim_seen[k] else 0)
            return r.get(a, 0)
        if a == 0xE000E010:
            v = self.st_csr & 7
            if self.st_csr & 1:
                w = (self.cycles - self.st_t0) // (self.st_rvr + 1)
                if w > self.st_seen:
                    v |= 0x10000
                    self.st_seen = w
            return v
        if a == 0xE000E014:
            return self.st_rvr
        if a == 0xE000E018:
            if not self.st_csr & 1:
                return 0
            return self.st_rvr - ((self.cycles - self.st_t0) % (self.st_rvr + 1))
        if a in (0xE000E100, 0xE000E180):
            return self.nvic_en
        if a in (0xE000E200, 0xE000E280):
            return self.nvic_pend | self._irq_lines()
        if a == 0xE000ED00:
            return 0x410CC601                                # CPUID Cortex-M0+
        if a == 0xE000ED08:
            return self.vtor
        if a == 0xE000ED10:
            return self.scr
        return r.get(a, 0)

    def io_write(self, a, v):
        r = self.reg
        if 0x50000000 <= a < 0x50002000:
            for p, b in GPIO_BASE.items():
                if b <= a < b + 0x400:
                    o = a - b
                    if o == 0x18:
                        odr = r.get(b + 0x14, 0)
                        odr = (odr & ~(v >> 16) | (v & 0xFFFF)) & 0xFFFF
                        r[b + 0x14] = odr
                    elif o == 0x28:
                        r[b + 0x14] = r.get(b + 0x14, 0) & ~v & 0xFFFF
                    elif o == 0x14:
                        r[a] = v & 0xFFFF
                    else:
                        r[a] = v
                    self._pins_changed()
                    return
            return
        if a == IWDG:
            k = v & 0xFFFF
            if k == 0xCCCC:
                if not self.iwdg_on:
                    self.iwdg_on = True
                self.iwdg_t0 = self.cycles
            elif k == 0xAAAA:
                self.iwdg_t0 = self.cycles
            self.iwdg_unlocked = k == 0x5555
            return
        if a in (IWDG + 4, IWDG + 8):
            if self.iwdg_unlocked:
                if a == IWDG + 4:
                    self.iwdg_pr = v & 7
                else:
                    self.iwdg_rlr = v & 0xFFF
            return
        if a == RCC + 0x24:                                  # APB2RSTR: SPI1RST resets the whole SPI1 state
            if v & (1 << 12) and not (r.get(a, 0) & (1 << 12)):
                self._spi_rcc_reset()
            r[a] = v
            return
        if a == RCC_CR:
            v &=~((1 << 2) | (1 << 9) | (1 << 17) | (1 << 25))
            v |= ((v & 1) << 2) | ((v >> 8 & 1) << 9) | ((v >> 24 & 1) << 25)
            r[a] = v
            return
        if a == RCC_CFGR:
            r[a] = (v & ~0xC) | ((v & 3) << 2)
            return
        if a == RCC_CSR:
            if v & (1 << 23):
                v &= 0x00FFFFFF & ~(1 << 23)
            else:
                v = (v & 0x00FFFFFF) | (r.get(a, 0) & 0xFF000000)
            r[a] = (v & ~2) | ((v & 1) << 1)
            return
        if a == SPI1:
            self.spi_cr1 = v & 0xFFFF
            return
        if a == SPI1 + 4:
            self.spi_cr2 = v & 0xF7
            self._dma_service()
            return
        if a == SPI1 + 0x0C:
            self.spi_tx = v & 0xFF
            self.spi_sr &= ~2
            return
        if FLASHIF <= a < FLASHIF + 0x400:
            self._flash_if_write(a - FLASHIF, v)
            return
        if DMA1 <= a < DMA1 + 0x400:
            o = a - DMA1
            if o == 4:
                self.dma_isr &= ~v
            elif o == 0xA8:
                self.dma_cselr = v
            elif 8 <= o < 8 + 20 * 7:
                n, f = (o - 8) // 20 + 1, ((o - 8) % 20) // 4
                if f == 0:
                    if (v & 1) and not (self.dma[n][0] & 1):
                        self.dma_idx[n] = 0
                        self._dma_reload[n] = self.dma[n][1]
                    self.dma[n][0] = v
                elif f < 4 and not (self.dma[n][0] & 1):
                    self.dma[n][f] = v & (0xFFFF if f == 1 else 0xFFFFFFFF)
                self._dma_service()
            return
        if a == EXTI:
            self.exti_imr = v
            return
        if a == EXTI + 8:
            self.exti_rtsr = v
            return
        if a == EXTI + 0x0C:
            self.exti_ftsr = v
            return
        if a == EXTI + 0x10:
            self.exti_pr |= v & 0xFFFF
            return
        if a == EXTI + 0x14:
            self.exti_pr &= ~v
            return
        if SYSCFG + 8 <= a <= SYSCFG + 0x14:
            self.exticr[(a - SYSCFG - 8) // 4] = v & 0xFFFF
            self._levels = self._exti_levels()
            return
        if a == ADC1:
            self.adc_isr &= ~v
            return
        if a == ADC1 + 8:
            if v & (1 << 31):
                self.adc_isr |= 1 << 11
            if v & 1:
                self.adc_cr |= 1
                self.adc_isr |= 1
            if v & 2:
                self.adc_cr &= ~1
                self.adc_isr &= ~1
            if (v & 4) and (self.adc_cr & 1) and not (self.adc_cr & 4):
                sel = self.reg.get(ADC1 + 0x28, 0)
                self.adc_queue = [c for c in range(19) if (sel >> c) & 1]
                if self.reg.get(ADC1 + 0x0C, 0) & 4:
                    self.adc_queue.reverse()
                if self.adc_queue:
                    self.adc_cr |= 4
                    self.adc_isr &= ~0xC
                    self._adc_next()
            return
        if a == USART2 + 0x28:
            if (r.get(USART2, 0) & 9) == 9:
                self.console.append(v & 0xFF)
            return
        if a == USART1 + 0x28:
            if (r.get(USART1, 0) & 9) == 9:
                self.fp_bytes.append((v & 0xFF, self.wire('A', 10), dict(cr1=r.get(USART1, 0),
                                      cr2=r.get(USART1 + 4, 0), brr=r.get(USART1 + 0x0C, 0))))
                self.fp_tc_at = self.cycles + 8 * max(1, r.get(USART1 + 0x0C, 0) & 0xFFF0) // 2
            return
        k, o = self._tim(a)
        if k:
            if o == 0:
                if (v & 1) and not (r.get(a, 0) & 1):
                    self.tim_t0[k] = self.cycles
                elif not (v & 1) and (r.get(a, 0) & 1):
                    r[('cnt', k)] = self._tim_ticks(k)[0]
            elif o == 0x24 or (o == 0x14 and v & 1):
                r[('cnt', k)] = (v & 0xFFFF) if o == 0x24 else 0
                self.tim_t0[k] = self.cycles
                self.tim_seen[k] = 0
            elif o == 0x10:
                if not v & 1:
                    self.tim_seen[k] = self._tim_ticks(k)[1]
            r[a] = v
            return
        if a == 0xE000E010:
            if (v & 1) and not (self.st_csr & 1):
                self.st_t0, self.st_seen, self.st_irq_seen = self.cycles, 0, 0
            self.st_csr = v & 7
            return
        if a == 0xE000E014:
            self.st_rvr = v & 0xFFFFFF
            return
        if a == 0xE000E018:
            self.st_t0, self.st_seen, self.st_irq_seen = self.cycles, 0, 0
            return
        if a == 0xE000E100:
            self.nvic_en |= v
            return
        if a == 0xE000E180:
            self.nvic_en &= ~v
            return
        if a == 0xE000E200:
            self.nvic_pend |= v
            return
        if a == 0xE000E280:
            self.nvic_pend &= ~v
            return
        if a == 0xE000ED08:
            self.vtor = v & 0xFFFFFF80
            return
        if a == 0xE000ED0C:
            if (v >> 16) == 0x05FA and v & 4:
                self._reset_req = True
                self.uc.emu_stop()
            return
        if a == 0xE000ED10:
            self.scr = v & 0x16
            return
        r[a] = v

    # ------------------------------------------------------------------ FLASH controller
    def _flash_if_write(self, o, v):
        if o == 0:
            self.reg[FLASHIF] = v & 0x7B
        elif o == 4:
            locks = PECR_PELOCK | PECR_PRGLOCK | PECR_OPTLOCK
            if v & PECR_PELOCK:
                self.pecr |= locks
            elif not self.pecr & PECR_PELOCK:
                self.pecr = (self.pecr & locks) | (v & 0x008F871B & ~locks)
                self.pecr |= v & (PECR_PRGLOCK | PECR_OPTLOCK)
        elif o in (0x0C, 0x10):
            i = 0 if o == 0x0C else 1
            k1, k2 = ((0x89ABCDEF, 0x02030405), (0x8C9DAEBF, 0x13141516))[i]
            lock = (PECR_PELOCK, PECR_PRGLOCK)[i]
            if i == 0 and not self.pecr & PECR_PELOCK:
                return
            if i == 1 and ((self.pecr & PECR_PELOCK) or not self.pecr & PECR_PRGLOCK):
                return
            if self.key_stage[i] == 0 and v == k1:
                self.key_stage[i] = 1
            elif self.key_stage[i] == 1 and v == k2:
                self.pecr &= ~lock
                self.key_stage[i] = 0
            else:
                self.fault = 'flash key error (bus fault on the chip)'
                self.uc.emu_stop()
        elif o == 0x18:
            self.flash_sr &= ~v

    def _flash_wr(self, uc, access, addr, size, value, ud):
        ee = addr >= EEPROM
        mem = self.eeprom if ee else self.flash
        base = EEPROM if ee else FLASH
        off = addr - base
        lo = off & (~3 if ee else ~127)
        ln = 4 if ee else 128
        if not (ee or (self.pecr & PECR_ERASE)):
            lo, ln = off & ~3, 4
        self._fix.append((base + lo, mem, lo, ln))       # Unicorn stores the raw value; the real content is put back at the end of the quantum
        if (self.pecr & PECR_PELOCK) or (not ee and (self.pecr & PECR_PRGLOCK)):
            self.flash_sr |= SR_WRPERR
            self.flash_ops.append(('denied', addr))
            return
        if self.pecr & PECR_ERASE:
            mem[lo:lo + ln] = bytes(ln)
            self.flash_ops.append(('erase', base + lo))
        else:
            if not ee and size != 4:
                self.flash_sr |= SR_SIZERR
                return
            if not ee and not (self.pecr & PECR_NZDIS) and any(mem[off:off + 4]):
                self.flash_sr |= SR_NOTZERO
                self.flash_ops.append(('notzero', addr))
                return
            mem[off:off + size] = (value & ((1 << (8 * size)) - 1)).to_bytes(size, 'little')
            self.flash_ops.append(('prog', addr))
        self.busy_until = max(self.cycles, self.busy_until) + self.tprog_cycles

    def _low_wr(self, uc, access, addr, size, value, ud):
        self.fault = 'write to the address-0 flash alias at %08x' % addr
        uc.emu_stop()

    def _apply_fix(self):
        for addr, mem, lo, ln in self._fix:
            self.uc.mem_write(addr, bytes(mem[lo:lo + ln]))
            if mem is self.flash:
                self.uc.mem_write(lo, bytes(mem[lo:lo + ln]))
        self._fix = []

    # ------------------------------------------------------------------ CPU / interrupts
    def _tramp_hit(self, uc, addr, size, ud):
        self._tramp = True
        uc.emu_stop()

    def _unmapped(self, uc, access, addr, size, value, ud):
        self.fault = 'unmapped access %08x (pc %08x)' % (addr, uc.reg_read(A.UC_ARM_REG_PC))
        return False

    def _irq_lines(self):
        p = self.exti_pr & self.exti_imr
        v = 0
        if p & 0x0003:
            v |= 1 << IRQ_EXTI0_1
        if p & 0x000C:
            v |= 1 << IRQ_EXTI2_3
        if p & 0xFFF0:
            v |= 1 << IRQ_EXTI4_15
        cr1 = self.reg.get(USART1, 0)                        # USART1: TXE always set, TC 8 bit times after the last byte
        if (cr1 & 9) == 9 and (self.reg.get(RCC_APB2ENR, 0) >> 14) & 1 and \
                ((cr1 & 0x80) or ((cr1 & 0x40) and self.cycles >= self.fp_tc_at)):
            v |= 1 << IRQ_USART1
        return v

    def _pending_exc(self):
        if (self.st_csr & 3) == 3:
            w = (self.cycles - self.st_t0) // (self.st_rvr + 1)
            if w > self.st_irq_seen:
                return 15
        p = (self.nvic_pend | self._irq_lines()) & self.nvic_en
        if p:
            return 16 + (p & -p).bit_length() - 1
        return None

    def _enter(self, exc):
        uc = self.uc
        if exc == 15:
            self.st_irq_seen = (self.cycles - self.st_t0) // (self.st_rvr + 1)
        elif exc >= 16:
            self.nvic_pend &= ~(1 << (exc - 16))
        sp = uc.reg_read(A.UC_ARM_REG_SP)
        xpsr = uc.reg_read(A.UC_ARM_REG_XPSR) & 0xF0000000
        if sp & 4:
            sp -= 4
            xpsr |= 1 << 9
        sp -= 32
        regs = [uc.reg_read(A.UC_ARM_REG_R0 + i) for i in range(4)]
        frame = regs + [uc.reg_read(A.UC_ARM_REG_R12), uc.reg_read(A.UC_ARM_REG_LR), self.pc, xpsr | (1 << 24)]
        uc.mem_write(sp, struct.pack('<8I', *frame))
        uc.reg_write(A.UC_ARM_REG_SP, sp)
        uc.reg_write(A.UC_ARM_REG_LR, TRAMP | 1)
        try:
            uc.reg_write(A.UC_ARM_REG_IPSR, exc)             # so that "mrs rX, ipsr" reads the exception number
        except UcError:
            pass
        self.pc = self.rd32(self.vtor + 4 * exc) & ~1
        self.in_handler = True
        self.irq_count = getattr(self, 'irq_count', 0) + 1

    def _leave(self):
        uc = self.uc
        sp = uc.reg_read(A.UC_ARM_REG_SP)
        f = struct.unpack('<8I', uc.mem_read(sp, 32))
        for i in range(4):
            uc.reg_write(A.UC_ARM_REG_R0 + i, f[i])
        uc.reg_write(A.UC_ARM_REG_R12, f[4])
        uc.reg_write(A.UC_ARM_REG_LR, f[5])
        self.pc = f[6] & ~1
        uc.reg_write(A.UC_ARM_REG_XPSR, f[7] & 0xF0000000)
        sp += 32
        if f[7] & (1 << 9):
            sp += 4
        uc.reg_write(A.UC_ARM_REG_SP, sp)
        try:
            uc.reg_write(A.UC_ARM_REG_IPSR, 0)
        except UcError:
            pass
        self.in_handler = False

    def _wake_from_stop(self):
        if self.scr & 4:                                     # SLEEPDEEP: STOP (PDDS = 0)
            cfgr = self.reg.get(RCC_CFGR, 0)
            cr = self.reg.get(RCC_CR, 0x300)
            if cfgr & (1 << 15):                             # STOPWUCK: wake on HSI16
                self.reg[RCC_CR] = (cr | 5) & ~((1 << 24) | (1 << 25))
                self.reg[RCC_CFGR] = (cfgr & ~0xF) | 5
            else:
                self.reg[RCC_CR] = (cr | 0x300) & ~(5 | (1 << 24) | (1 << 25))
                self.reg[RCC_CFGR] = cfgr & ~0xF

    def sysclk_is_hsi16(self):
        return (self.reg.get(RCC_CFGR, 0) >> 2) & 3 == 1 and bool(self.reg.get(RCC_CR, 0) & 4)

    def step(self, n):
        """execute up to n instructions (one quantum); time advances by n cycles"""
        uc = self.uc
        if self.in_reset or self.fault:
            self.cycles += n
            return
        self._iwdg_check()
        if self._fix:
            self._apply_fix()
        if self.sleeping:
            if (self.nvic_pend | self._irq_lines()) & self.nvic_en:
                self.sleeping = False
                self._wake_from_stop()
            else:
                self.cycles += n
                self._iwdg_check()
                return
        if not self.in_handler and uc.reg_read(A.UC_ARM_REG_PRIMASK) == 0:
            exc = self._pending_exc()
            if exc is not None:
                self._enter(exc)
        try:
            uc.emu_start(self.pc | 1, 0xFFFFFFF0, count=n)
        except UcError as e:
            if getattr(self, 'vector_hardfault', False) and not self.fault and not self.in_handler:
                self.pc = uc.reg_read(A.UC_ARM_REG_PC) & ~1      # opt-in (tests of the fault path): HardFault as on the chip
                self.cycles += n
                self._enter(3)
                return
            self.fault = self.fault or '%s at pc %08x' % (e, uc.reg_read(A.UC_ARM_REG_PC))
        self.cycles += n
        self.pc = uc.reg_read(A.UC_ARM_REG_PC) & ~1
        if self._fix:
            self._apply_fix()
        if self._tramp:
            self._tramp = False
            self._leave()
        elif self._reset_req:
            self.reset(cause=CSR_SFTRSTF)

    def run(self, ns):
        n = ns * 16 // 1000
        while n > 0:
            q = min(n, self.quantum)
            before = self.pc
            self.step(q)
            n -= q
            if self.fault:
                raise SubFault(self.fault)
            # WFI: Unicorn returns right after the instruction
            if not self.sleeping and not self.in_reset and self.pc != before:
                try:
                    if bytes(self.uc.mem_read(self.pc - 2, 2)) == b'\x30\xbf':
                        self.sleeping = True
                        if self.scr & 4:
                            self.stop_mode_entries += 1
                except UcError:
                    pass

    def run_until(self, cond, timeout_ns, step_ns=20000):
        t = 0
        while t < timeout_ns:
            if cond():
                return True
            self.run(step_ns)
            t += step_ns
        return cond()

    @property
    def now_ns(self):
        return self.cycles * 1000 // 16
