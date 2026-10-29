# Copyright 2020 The ChromiumOS Authors
# Use of this source code is governed by a BSD-style license that can be
# found in the LICENSE file.

zephyr_library_include_directories("${ZEPHYR_BASE}")
zephyr_library_sources(console.c)
zephyr_library_sources(crc.c)
zephyr_library_sources(gpio.c)
zephyr_library_sources(gpio_int.c)
zephyr_library_sources(panic_utils.c)
zephyr_library_sources_ifdef(CONFIG_PM pm_state.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_HOSTCMD_THREAD_INFO threadinfo.c)

add_subdirectory("cbi")
add_subdirectory("led_driver")

if (DEFINED CONFIG_SOC_FAMILY_INTEL_ISH)
  zephyr_library_sources(ish_system.c)
elseif (DEFINED CONFIG_ARCH_POSIX)
  zephyr_library_sources(ztest_system.c)
  if (DEFINED CONFIG_TEST AND NOT DEFINED CONFIG_ZTEST)
    # Wrap main() so non-ztest binaries call posix_exit() on return; see
    # __wrap_main() in ztest_system.c.
    zephyr_link_libraries(-Wl,--wrap=main)
  endif()
else()
  zephyr_library_sources(system.c)
endif()

# Under ARMv7-M/ARMv8-M Mainline Clang without picolibc, use libaeabi-cortexm0's
# compact Thumb-2 64-bit divmod routines (matching coreboot-sdk GCC) instead of
# compiler-rt's larger __udivmoddi4.
if(no_libgcc OR ("${ARCH}" STREQUAL "arm" AND "${COMPILER}" STREQUAL "clang"
   AND CONFIG_ARMV7_M_ARMV8_M_MAINLINE AND NOT CONFIG_PICOLIBC))
  zephyr_library_sources(libgcc_${ARCH}.S)
endif()

if (no_libgcc AND CONFIG_INPUT)
  # Implements __popcountsi2, currently used by few input functions. This is
  # called from __builtin_popcount and LTO gets confused and tries to collect
  # it so it's declared as __used, only build it when necessary to avoid
  # wasting flash space.
  zephyr_library_sources(popcountsi2.c)
endif()

zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_USB_PD_CONTROLLER pdc_shim.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_USBC_RETIMER_ANX7452 anx7452_usb_mux.c)
zephyr_library_sources_ifdef(CONFIG_NAMED_ADC_CHANNELS      adc.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_BATTERY
                                                            battery.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_BBRAM_TYPE_RETAINED_MEM
                                                            retained_mem_bbram.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_BC12_DETECT_RT9490
                                                            bc12_rt9490.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_CEC         cec.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_CEC_BITBANG
                                                            cec_bitbang.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_CHARGER_RT9490
                                                            chg_rt9490.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_CHARGER     charger.c)
zephyr_library_sources_ifdef(CONFIG_X86_NON_DSX_PWRSEQ      chipset_api.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_HOST_INTERFACE_ESPI
                                                            espi.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_FAN         fan.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_FINGERPRINT fpsensor.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_FLASH_CROS  flash.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_GPIO_ID
							    gpio_id.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_HOOKS       hooks.c)
if(CONFIG_EC_HOST_CMD)
    zephyr_library_sources(host_command.c)
elseif(CONFIG_PLATFORM_EC_HOSTCMD)
    zephyr_library_sources(host_command_legacy.c)
endif()

zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_HOSTCMD_CONSOLE
                                                            console_buffer.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_IOEX_CROS_DRV
                                                            ioex.c
                                                            ioex_drv.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_USBC_RETIMER_KB8010 kb8010_usb_mux.c)

zephyr_library_sources_ifdef(CONFIG_CROS_EC_KEYSCAN         keyscan.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_LOG_BACKEND_CONSOLE_BUFFER
                             log_backend_console_buffer.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_LOG_BACKEND_CROS_EC
                             log_backend_cros_ec.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_MKBP_EVENT  mkbp_event.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_MOTIONSENSE
                                                            motionsense_sensors.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_PANIC       panic.c)
if(CONFIG_X86 AND CONFIG_PLATFORM_EC_PANIC)
    zephyr_ld_options(-Wl,--wrap=z_x86_unhandled_cpu_exception)
    zephyr_ld_options(-Wl,--wrap=z_x86_page_fault_handler)
endif()
zephyr_library_sources_ifdef(CONFIG_CROS_EC_POWER_SIGNAL_LIST
							    power.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_PWM_HC      pwm_hc.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_LED_PWM     pwm_led.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_RANDOM      random.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_RTC         rtc.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_SWITCHCAP_GPIO
							    switchcap_gpio.c)
zephyr_library_sources_ifdef(CONFIG_CROS_EC_SWITCHCAP_LN9310
							    switchcap_ln9310.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_TEMP_SENSOR temp_sensors.c
                                                            thermal.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_TIMER       hwtimer.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_I2C         i2c.c)
zephyr_library_sources_ifdef(CONFIG_SHIMMED_TASKS           tasks.c)
zephyr_library_sources_ifdef(CONFIG_WATCHDOG                watchdog.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_USB_CHARGER bc12.c)
zephyr_library_sources_ifdef(CONFIG_USB_BC12                bc12_upstream.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_BC12_DETECT_PI3USB9201
	                                                     bc12_pi3usb9201.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_USBC_PPC    ppc.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_USB_PD_TCPM_NCT38XX
                                                            tcpc_nct38xx.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_USBA        usba.c)
zephyr_library_sources_ifdef(CONFIG_AP_PWRSEQ_HOST_SLEEP    power_host_sleep_api.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_USB_MUX     usb_muxes.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_USBC_RETIMER_INTEL_BB
                                                            bb_retimer_usb_mux.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_USBC_RETIMER_INTEL_HB
                                                            bb_retimer_usb_mux.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_SHA256_HW_ZEPHYR
	                                                    sha256_hw.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_USBC_STUB   usbc_stub.c)
zephyr_library_sources_ifdef(CONFIG_PLATFORM_EC_PERIPHERAL_CHARGER   pchg.c)

if (DEFINED CONFIG_HOST_SERVICE)
zephyr_library_sources_ifdef(CONFIG_HECI
                                                            host_command_heci.c)
endif()

if(CONFIG_PIGWEED_LOG_TOKENIZED_LIB)
  zephyr_library_sources(pw_log_zephyr_tokenized.cc)
endif()
