set(k151_entry "app_main.cpp")
idf_build_get_property(k151_review K151_CONVERSATION_REVIEW)
if(k151_review)
    set(k151_entry "k151_conversation_main.cpp" "k151_conversation_policy.cpp" "k151_owner_hmac.cpp"
                   "k151_owner_code.cpp" "k151_device_provision.cpp")
    set(k151_pack "${CMAKE_CURRENT_LIST_DIR}/../phrases.bin")
    if(NOT CMAKE_BUILD_EARLY_EXPANSION)
        if(NOT EXISTS "${k151_pack}")
            message(FATAL_ERROR "The pinned phrase model pack must be prepared before the conversation build")
        endif()
        file(SHA256 "${k151_pack}" k151_pack_sha)
        if(NOT k151_pack_sha STREQUAL "767f03c2784e1c883fc12aa5ddf88959254613b5262d5f04ae004f49310041f8")
            message(FATAL_ERROR "Unexpected K151 conversation model pack")
        endif()
    endif()
    set(k151_embed EMBED_FILES "${k151_pack}")
    set(k151_boot_requires app_update esp_psram bootloader_support efuse)
endif()

idf_component_register(
    SRCS ${k151_entry} "k151_wakenet_port.cpp" "k151_phrase_wake.cpp" "k151_wake_task.cpp" "k151_model_assets.cpp" "nvs_port.cpp" "k151_codec_port.cpp" "k151_bounded_i2s.cpp" "k151_mic_wake_trial.cpp" "k151_question_trial.cpp" "k151_mic_wake_trial_embedded.cpp" "k151_embedded_assets.cpp" "k151_readonly_probe.cpp" "k151_usb_scfg.cpp" "k151_usb_enrollment_store.cpp" "offline_voice_cycle_probe.cpp" "k151_https_voice.cpp" "k151_connection_note.cpp" "k151_board_setup.cpp" "k151_voice_decode.cpp" "k151_voice_api_adapter.cpp" "k151_wifi_time.cpp" "k151_owner_setup.cpp" "k151_head_touch_owner.cpp" "k151_setup_lvgl.cpp" "k151_secure_pc_setup.cpp" "k151_scps_usb.cpp" "k151_install_hold.cpp"
         "k151_voice_runtime.cpp" "k151_voice_bootstrap.cpp" "k151_display_stop.cpp" "k151_lcd_panel.cpp" "k151_owner_session.cpp" "k151_conversation_owner.cpp" "k151_realtime_speech.cpp" "k151_live_link.cpp" "k151_live_task.cpp" "k151_live_conversation.cpp" "k151_owner_credential_cipher.cpp" "k151_face_screen.cpp" "k151_face_task.cpp" "k151_head_motion.cpp" "k151_camera.cpp" "k151_talk_over.cpp" "fonts/k151_ui_font_19.c" "fonts/k151_ui_font_13.c"
    INCLUDE_DIRS "." "../../core"
    PRIV_REQUIRES espressif__esp-sr esp_partition spi_flash nvs_flash log heap esp_hw_support esp_driver_gpio esp_driver_i2c esp_driver_spi esp_lcd esp_driver_i2s esp_driver_uart esp_driver_usb_serial_jtag esp_driver_cam esp_http_client esp-tls lwip tcp_transport esp_wifi esp_netif esp_event mbedtls esp_timer espressif__cjson esp_codec_dev lvgl__lvgl ${k151_boot_requires}
    ${k151_embed}
)
target_compile_features(${COMPONENT_LIB} PRIVATE cxx_std_20)
# The answer arrives as text, half a megabit per second of it, beside the echo filter.
set_source_files_properties("k151_talk_over.cpp" "k151_live_link.cpp" "k151_voice_decode.cpp" "k151_live_conversation.cpp" PROPERTIES COMPILE_OPTIONS "-O2")
if(k151_review)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE STACKCHAN_K151_CONVERSATION_IMAGE=1)
    idf_build_get_property(k151_setup_probe K151_CONVERSATION_SETUP_PROBE)
    if(k151_setup_probe)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE STACKCHAN_K151_CONVERSATION_SETUP_PROBE=1)
        if(K151_HEAD_INIT_DIAGNOSTIC)
            target_compile_definitions(${COMPONENT_LIB} PRIVATE STACKCHAN_K151_HEAD_INIT_DIAGNOSTIC=1)
        endif()
    endif()
    if(K151_CONVERSATION_PRIVATE_POLICY)
        configure_file("${K151_CONVERSATION_PRIVATE_POLICY}"
                       "${CMAKE_CURRENT_BINARY_DIR}/k151_private_policy.inc" COPYONLY)
        target_include_directories(${COMPONENT_LIB} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
        target_compile_definitions(${COMPONENT_LIB} PRIVATE STACKCHAN_K151_PRIVATE_POLICY=1)
    endif()
    if(K151_REBOOT_SETUP_EVIDENCE)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE STACKCHAN_K151_REBOOT_SETUP_EVIDENCE=1)
    endif()
endif()
