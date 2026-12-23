# Tcl helper procedures for K26 SOM QSPI flashing over OpenOCD Tcl RPC
# All register addresses match AMD/Xilinx UG1087 & upstream OpenOCD 0.12 xilinx_zynqmp.cfg

set K26_CRL_BOOT_MODE_USER    0xFF5E0200
set K26_CRL_BOOT_MODE_POR     0xFF5E0204
set K26_CRL_RESET_CTRL        0xFF5E0218
set K26_CRF_RST_FPD_APU       0xFD1A0104
set K26_APU_RVBARADDR0_L      0xFD5C0040
set K26_APU_RVBARADDR0_H      0xFD5C0044
set K26_PMU_GEN_STORAGE5      0xFFD80044
set K26_CSU_MULTI_BOOT        0xFFCA0010
set K26_CSU_IDCODE            0xFFCA0040
set K26_OCM_BASE              0xFFFC0000

proc k26_read32 {addr} {
    if {[catch {
        set val [uscale.axi read_memory $addr 32 1]
        set out [format "0x%08x" [expr {$val & 0xFFFFFFFF}]]
    } err]} {
        return "ERR: k26_read32($addr): $err"
    }
    return $out
}

proc k26_write32 {addr val} {
    if {[catch {
        uscale.axi write_memory $addr 32 [list [expr {$val & 0xFFFFFFFF}]]
    } err]} {
        return "ERR: k26_write32($addr): $err"
    }
    return "OK"
}

proc _k26_raw_read32 {addr} {
    set val [uscale.axi read_memory $addr 32 1]
    return [expr {$val & 0xFFFFFFFF}]
}

proc _k26_raw_write32 {addr val} {
    uscale.axi write_memory $addr 32 [list [expr {$val & 0xFFFFFFFF}]]
}

proc k26_unlock_dap {} {
    global k26_jtag_configured
    set k26_jtag_configured 1
    irscan uscale.ps 0x824
    drscan uscale.ps 32 0x00000003
    runtest 100
    catch { jtag arp_init }
    uscale.axi arp_examine
}

# Quick JTAG hardware diagnostic: verify TAP chain, unlock DAP, read XCK26 IDCODE & Boot Mode POR
proc k26_probe_jtag {} {
    global K26_CRL_BOOT_MODE_POR K26_CSU_IDCODE

    if {[catch {
        k26_unlock_dap
        set tap_id 0
        catch { set tap_id [jtag cget uscale.ps -idcode] }
        set csu_id 0
        catch { set csu_id [_k26_raw_read32 $K26_CSU_IDCODE] }
        set idcode [expr {$tap_id != 0 ? $tap_id : $csu_id}]
        set boot_por [_k26_raw_read32 $K26_CRL_BOOT_MODE_POR]
        set out [format "OK idcode=0x%08x csu_id=0x%08x boot_por=0x%08x" $idcode $csu_id $boot_por]
    } err]} {
        return "ERR: k26_probe_jtag: $err"
    }
    return $out
}

# Reset ONLY Cortex-A53 #0 + APU L2 cache (leaving PLLs, DDR4, MIO, GQSPI untouched) into clean EL3
# with MMU & caches OFF and hardware-invalidated L1/L2 tags, parked on 'b .' (0x14000000) at OCM 0xFFFC0000, then halt.
proc k26_park_and_halt_a53_0 {pulse_reset} {
    global K26_CRF_RST_FPD_APU K26_APU_RVBARADDR0_L K26_APU_RVBARADDR0_H K26_OCM_BASE

    if {$pulse_reset} {
        # Let FSBL finish UART flush / WFE entry, then halt A53 #0 cleanly before asserting APU reset
        sleep 30
        catch {
            targets uscale.a53.0
            halt 1000
        }
        # Assert ACPU0_PWRON_RESET (bit 10) | APU_L2_RESET (bit 8) | ACPU0_RESET (bit 0)
        # Hardware-resets Core 0 & L1/L2 cache tags cleanly without touching DDR4/PLLs/MIO/GQSPI
        set rst [_k26_raw_read32 $K26_CRF_RST_FPD_APU]
        _k26_raw_write32 $K26_CRF_RST_FPD_APU [expr {$rst | 0x00000501}]
        sleep 20
    }

    # Point A53_0 reset vector to OCM base and plant AArch64 'b .' (0x14000000)
    _k26_raw_write32 $K26_APU_RVBARADDR0_L $K26_OCM_BASE
    _k26_raw_write32 $K26_APU_RVBARADDR0_H 0x00000000
    _k26_raw_write32 $K26_OCM_BASE 0x14000000

    # Release ACPU0_PWRON_RESET (bit 10), L2_RESET (bit 8), and ACPU0_RESET (bit 0)
    set rst [_k26_raw_read32 $K26_CRF_RST_FPD_APU]
    set rst_new [expr {$rst & ~0x00000501}]
    _k26_raw_write32 $K26_CRF_RST_FPD_APU $rst_new
    sleep 50

    uscale.a53.0 arp_examine
    catch { uscale.a53.0 aarch64 dbginit }
    targets uscale.a53.0
    halt 2000
}

# Step 2: Force JTAG Boot Mode (0x0100) via CRL_APB.BOOT_MODE_USER and soft reset
# Works on both factory-blank and previously programmed QSPI32-strapped K26 SOMs.
proc k26_force_jtag_boot {} {
    global K26_CRL_BOOT_MODE_USER K26_CRL_RESET_CTRL K26_CSU_MULTI_BOOT

    if {[catch {
        k26_unlock_dap

        # Clear sticky CSU_MULTI_BOOT (0xFFCA0010) before soft reset
        catch { _k26_raw_write32 $K26_CSU_MULTI_BOOT 0x00000000 }

        # Write BOOT_MODE_USER = 0x0100 (use_alt=1 [bit 8], alt_boot_mode=0 [bits 15:12] = JTAG)
        _k26_raw_write32 $K26_CRL_BOOT_MODE_USER 0x00000100

        # Preserve lower bits of CRL_APB.RESET_CTRL and set bit 4 (SOFT_RESET = 0x10)
        set rctrl [_k26_raw_read32 $K26_CRL_RESET_CTRL]
        catch { _k26_raw_write32 $K26_CRL_RESET_CTRL [expr {$rctrl | 0x00000010}] }

        # Wait for CSU BootROM to reboot cleanly into JTAG mode and power up LPD/FPD/OCM
        sleep 450

        # Re-unlock DAP after soft reset and park/halt Cortex-A53 #0
        k26_unlock_dap
        k26_park_and_halt_a53_0 0

        set cur_mode [_k26_raw_read32 $K26_CRL_BOOT_MODE_USER]
        set out [format "OK 0x%08x" $cur_mode]
    } err]} {
        return "ERR: k26_force_jtag_boot: $err"
    }
    return $out
}

# Step 3: Load user's fsbl.elf and run on Cortex-A53 #0
proc k26_load_and_run_fsbl {fsbl_path entry_addr} {
    global K26_PMU_GEN_STORAGE5

    if {[catch {
        # Clear FSBL completion flag in PMU_GLOBAL_GLOB_GEN_STORAGE5 (0xFFD80044)
        _k26_raw_write32 $K26_PMU_GEN_STORAGE5 0x00000000

        targets uscale.a53.0
        catch { halt 2000 }
        load_image $fsbl_path 0 elf
        resume $entry_addr
    } err]} {
        return "ERR: k26_load_and_run_fsbl: $err"
    }
    return "OK"
}

# Poll FSBL completion flag (bit 0 = XFSBL_EXEC_COMPLETED, identical to Vitis program_flash)
proc k26_poll_fsbl {} {
    global K26_PMU_GEN_STORAGE5
    return [k26_read32 $K26_PMU_GEN_STORAGE5]
}

# Step 4: Reset A53 #0 cleanly (keeping FSBL DDR/QSPI/clocks intact), load flasher ELF, and resume
proc k26_load_and_run_flasher {flasher_path entry_addr mailbox_addr} {
    if {[catch {
        # Clear Mailbox magic before loading so host detects fresh startup deterministically
        _k26_raw_write32 $mailbox_addr 0x00000000

        # Reset ONLY Cortex-A53 #0 so FSBL MMU/caches/timers cannot interfere with bare-metal flasher
        k26_park_and_halt_a53_0 1

        targets uscale.a53.0
        load_image $flasher_path 0 elf
        resume $entry_addr
    } err]} {
        return "ERR: k26_load_and_run_flasher: $err"
    }
    return "OK"
}

# Load a binary chunk of BOOT.bin directly into staging RAM (DDR 0x02000000 or OCM) via AXI MEM-AP
proc k26_load_chunk {bin_path dst_addr} {
    if {[catch {
        targets uscale.axi
        load_image $bin_path $dst_addr bin
    } err]} {
        return "ERR: k26_load_chunk: $err"
    }
    return "OK"
}

# Step 8: Restore QSPI32 Boot Mode (0x2100) and soft reset so board boots newly flashed BOOT.bin
proc k26_restore_qspi_boot {} {
    global K26_CRL_BOOT_MODE_USER K26_CRL_RESET_CTRL K26_CSU_MULTI_BOOT

    if {[catch {
        # Clear sticky CSU_MULTI_BOOT (0xFFCA0010) so BootROM starts cleanly from offset 0
        # (matching cold POR: runs KV260 Image Selector -> 0x200000, or scans blank flash -> 0x200000)
        catch { _k26_raw_write32 $K26_CSU_MULTI_BOOT 0x00000000 }
        # BOOT_MODE_USER = 0x2100 (use_alt=1 [bit 8], alt_boot_mode=2 [bits 15:12] = QSPI32)
        _k26_raw_write32 $K26_CRL_BOOT_MODE_USER 0x00002100
        set rctrl [_k26_raw_read32 $K26_CRL_RESET_CTRL]
        catch { _k26_raw_write32 $K26_CRL_RESET_CTRL [expr {$rctrl | 0x00000010}] }
        sleep 150
    } err]} {
        return "ERR: k26_restore_qspi_boot: $err"
    }
    return "OK"
}
