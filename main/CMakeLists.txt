if(CONFIG_OPAL_DAP_PROBE)
    set(opal_dap_sources
        Tools/dap/opal_dap_board.c
        Tools/dap/opal_dap_checked.c
        Tools/dap/opal_dap_lease.c
        Tools/dap/opal_dap_session.c
        Tools/dap/vendor/DAP.c
        Tools/dap/vendor/SW_DP.c)
    set(opal_dap_includes Tools/dap Tools/dap/vendor)
endif()

idf_component_register(
    SRCS
        main.c
        ScreenDriver/ScreenDriver.c
        ScreenDriver/BrightnessSet.c
        App/opal_boot.c
        App/opal_animation.c
        App/opal_app.c
        Board/opal_board.c
        Board/opal_board_power.c
        Board/opal_imu_view.c
        Board/opal_tf.c
        Board/opal_keys.c
        Tools/opal_tools.c
        Tools/opal_uart.c
        Tools/opal_pin_policy.c
        Tools/opal_mini_apps.c
        Tools/opal_rgb_panel.c
        Tools/opal_engineering.c
        Tools/opal_hw_probe.c
        Tools/opal_device_apps.c
        Tools/opal_smart_home.c
        UI/opal_ui.c
        Pet/opal_pet.c
        Pet/opal_pet_interactions.c
        Pet/opal_pet_hd.c
        Pet/opal_pet_hd_cache.c
        Pet/opal_pet_motion.c
        Pet/opal_pet_follow.c
        Pet/opal_pet_face.c
        Pet/opal_pet_appearance.c
        Pet/opal_pet_live.c
        Pet/opal_pet_live_brow.c
        Pet/opal_pet_tactile.c
        Pet/opal_pet_idle.c
        Photo/opal_photo.c
        Photo/photo_atlas.c
        Photo/photo_imu.c
        Photo/photo_tilt.c
        ${opal_dap_sources}
    INCLUDE_DIRS . App ScreenDriver assets Board Tools UI Photo Pet
    PRIV_INCLUDE_DIRS ${opal_dap_includes}
    EMBED_FILES assets/boot.opal assets/photo.opj assets/pet-art-halfway.opj
    PRIV_REQUIRES
        esp_driver_gpio
        esp_driver_uart
        esp_driver_spi
        esp_driver_i2c
        esp_driver_ledc
        esp_driver_rmt
        nvs_flash
        app_update
        esp_partition
        esp_lcd
        esp_timer
        esp_system
        esp_hw_support
        esp_lcd_co5300
        opal_lz4
        bmi270
        esp_new_jpeg
        esp_driver_sdmmc
        sdmmc
        fatfs
    )


set_source_files_properties(
    App/opal_app.c Pet/opal_pet_appearance.c Pet/opal_pet_live.c Pet/opal_pet_live_brow.c Pet/opal_pet_tactile.c
    PROPERTIES COMPILE_OPTIONS "-Os")
