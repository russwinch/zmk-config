# This repo is also a Zephyr module (zephyr/module.yml): it adds the dongle
# shields (boards/), the half_status behavior binding (dts/), the power-probe
# snippet (snippets/) and the small bits of C below.
#
# Some of it leans on ZMK's or Zephyr's insides (link-time wraps, a driver's
# private data, registers): CLAUDE.md, "When bumping ZMK", lists each and how
# to check it. Written against Zephyr 4.1: a warning when that moves.
if(DEFINED KERNEL_VERSION_STRING AND NOT KERNEL_VERSION_STRING MATCHES "^4\\.1\\.")
  message(WARNING "zmk-config: Zephyr is ${KERNEL_VERSION_STRING}, not 4.1: go through CLAUDE.md, \"When bumping ZMK\"")
endif()

target_sources_ifdef(CONFIG_WATERFOWL_DONGLE_IDLE_BACKLIGHT app PRIVATE src/dongle_idle_backlight.c)
target_sources_ifdef(CONFIG_WATERFOWL_DONGLE_HALF_STATUS app PRIVATE src/dongle_half_status.c)
target_sources_ifdef(CONFIG_HALF_CHARGING_STATUS app PRIVATE src/half_charging.c)
target_sources_ifdef(CONFIG_HALF_BUILD_NUMBER app PRIVATE src/half_build.c)
if(CONFIG_CRYSTAL_OFF_AT_START OR CONFIG_CRYSTAL_WATCH)
  target_sources(app PRIVATE src/crystal.c)
endif()
target_sources_ifdef(CONFIG_REG0_LDO app PRIVATE src/reg0_ldo.c)
target_sources_ifdef(CONFIG_ENCODER_REST_PULLS_OFF app PRIVATE src/encoder_rest.c)
target_sources_ifdef(CONFIG_BATTERY_REFRESH_ON_UNPLUG app PRIVATE src/battery_refresh.c)
target_sources_ifdef(CONFIG_DONGLE_HALF_INFO app PRIVATE src/dongle_half_info.c)
# One dongle for every board (src/shared_dongle.c): ZMK's handler for a
# half's events (keys onto the one keymap) and where it gives a half a slot
# (the pairing window) are wrapped at link time.
if(CONFIG_SHARED_DONGLE)
  target_sources(app PRIVATE src/shared_dongle.c)
  zephyr_ld_options(-Wl,--wrap=zmk_split_transport_central_peripheral_event_handler
                    -Wl,--wrap=zmk_ble_put_peripheral_addr)
endif()
# The --wrap options below don't hold with CONFIG_LTO (calls inside one
# object, or inlined, bypass them): keep LTO off.
#
# A half's goodbye before sleep or its bootloader: sys_reboot is wrapped at
# link time (src/half_goodbye.c).
if(CONFIG_HALF_GOODBYE)
  target_sources(app PRIVATE src/half_goodbye.c)
  if(CONFIG_RETENTION_BOOT_MODE)
    zephyr_ld_options(-Wl,--wrap=sys_reboot)
  endif()
endif()
# the halves' power probe, for profiling (HALF_POWER_PROBE)
if(CONFIG_HALF_POWER_PROBE AND NOT CONFIG_SHIELD_PROSPECTOR_ADAPTER)
  target_sources(app PRIVATE src/half_power_probe.c)
  target_sources_ifdef(CONFIG_WATERFOWL_HALF_STATUS_SCREEN app PRIVATE src/half_probe_draw.c)
endif()
if(CONFIG_HALF_POWER_PROBE AND CONFIG_DONGLE_HALF_INFO AND CONFIG_DONGLE_SCREEN_FX)
  target_sources(app PRIVATE src/dongle_power_probe.c)
endif()
# each half's draw, for the dongle's Debug screen
if(CONFIG_DONGLE_HALF_INFO AND CONFIG_DONGLE_SCREEN_FX)
  target_sources(app PRIVATE src/dongle_half_drain.c)
endif()
# The Debug screen's USB report counts: ZMK's two send functions are wrapped
# at link time (src/dongle_usb_count.c).
if(CONFIG_DONGLE_SCREEN_FX AND CONFIG_ZMK_USB)
  target_sources(app PRIVATE src/dongle_usb_count.c)
  zephyr_ld_options(-Wl,--wrap=zmk_usb_hid_send_keyboard_report -Wl,--wrap=zmk_usb_hid_send_consumer_report)
endif()
# The typing speed: the dongle's own in place of ZMK's, which is wrapped at
# link time so every reader gets it (src/dongle_wpm.c).
if(CONFIG_DONGLE_SCREEN_FX)
  target_sources(app PRIVATE src/dongle_wpm.c)
  zephyr_ld_options(-Wl,--wrap=zmk_wpm_get_state -Wl,--wrap=raise_zmk_wpm_state_changed)
endif()
target_sources_ifdef(CONFIG_WATERFOWL_HALF_STATUS_SCREEN app PRIVATE
  src/half_status_screen.c src/half_status_draw.c)
# status_overlay.c uses fonts from the Prospector module, which builds them
# all whichever status screen layout is chosen
target_sources_ifdef(CONFIG_DONGLE_SCREEN_FX app PRIVATE
  src/dongle_screen_fx.c src/screen_fx/fx.c src/screen_fx/status_overlay.c)
target_sources_ifdef(CONFIG_DONGLE_HOST_FEED app PRIVATE src/dongle_host_feed.c)
# The animations and the frame sending for speed rather than size (ZMK builds
# -Os): the frame rate is what they are short of, not flash.
if(CONFIG_DONGLE_SCREEN_FX)
  set_source_files_properties(src/dongle_screen_fx.c src/screen_fx/fx.c PROPERTIES COMPILE_OPTIONS -O2)
endif()
# the CI run that built it, as the dongle's Debug screen shows it (a half's
# too, src/half_build.c): the release Keyboard Writer lists for it is
# build-<that number>
if(DEFINED ENV{GITHUB_RUN_NUMBER})
  target_compile_definitions(app PRIVATE FIRMWARE_BUILD_NUMBER=$ENV{GITHUB_RUN_NUMBER})
endif()
# On CI, a dongle's zmk.elf goes into the build's artifacts folder beside its
# .uf2, for the release's dongle-elf.tar.gz: the address beside CRSH on the Debug
# screen is looked up in it. ZMK's workflow makes that folder after the build
# but carries on when it is already there.
if(DEFINED ENV{GITHUB_RUN_NUMBER} AND CONFIG_DONGLE_SCREEN_FX)
  string(REGEX REPLACE " .*" "" first_shield "${SHIELD}")
  set_property(GLOBAL APPEND PROPERTY extra_post_build_commands
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/artifacts
    COMMAND ${CMAKE_COMMAND} -E copy ${ZEPHYR_BINARY_DIR}/${KERNEL_ELF_NAME}
            ${CMAKE_BINARY_DIR}/artifacts/${first_shield}.elf)
endif()
target_sources_ifdef(CONFIG_BEHAVIOR_SCREEN_NEXT app PRIVATE src/behavior_screen_next.c)
target_sources_ifdef(CONFIG_BEHAVIOR_APP_SWITCH app PRIVATE src/behavior_app_switch.c)
target_sources_ifdef(CONFIG_BEHAVIOR_WHEEL app PRIVATE src/behavior_wheel.c)
target_sources_ifdef(CONFIG_BEHAVIOR_SHARED_DONGLE_PAIR app PRIVATE src/behavior_shared_dongle_pair.c)
