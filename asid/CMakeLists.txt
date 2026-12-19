# SidStation ASID plugin - VST3 / AU / Standalone.
#
# Three-voice play by direct SID register control over ASID. JUCE is fetched by
# the root CMakeLists, along with the shared company identity.

juce_add_plugin(SidStationAsid
    PRODUCT_NAME              "SidStation ASID"
    COMPANY_NAME              "${SID_COMPANY}"
    BUNDLE_ID                 "com.dehlimusikk.sidstationasid"
    PLUGIN_MANUFACTURER_CODE  ${SID_MANUFACTURER_CODE}
    PLUGIN_CODE               Asid
    FORMATS                   AU VST3 Standalone
    IS_SYNTH                  TRUE
    NEEDS_MIDI_INPUT          TRUE
    NEEDS_MIDI_OUTPUT         FALSE
    IS_MIDI_EFFECT            FALSE
    EDITOR_WANTS_KEYBOARD_FOCUS TRUE
    COPY_PLUGIN_AFTER_BUILD   TRUE
    VST3_CATEGORIES           Instrument
    AU_MAIN_TYPE              kAudioUnitType_MusicDevice
    # The update check reaches an https address, and only on Linux does that
    # take a dependency. macOS and Windows use the system's own networking,
    # while JUCE's Linux fallback when curl is left out is a plain, unencrypted
    # socket.
    # NEEDS_CURL sets JUCE_USE_CURL and links curl together.
    NEEDS_CURL                TRUE
    ${SID_ICON})

# Embed assets so they ship inside the plugin binary: the Dehli Musikk logo, plus
# any decorative overlay PNGs present (Overlay.png shared, OverlayVoice1..3.png per
# voice). The overlays are optional - the editor draws them only if embedded.
file(GLOB SID_OVERLAYS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/assets/Overlay*.png")
juce_add_binary_data(SidStationAsidAssets
    SOURCES
        assets/DehliMusikkLogo_PETSCII.png
        assets/SidStationC64.ttf
        ${SID_OVERLAYS})

target_sources(SidStationAsid PRIVATE
    src/AsidProcessor.cpp
    src/AsidEditor.cpp
    src/MidiHub.cpp
    src/MidiLearn.cpp
    src/UpdateCheck.cpp)

target_include_directories(SidStationAsid PRIVATE src)

target_compile_definitions(SidStationAsid PUBLIC
    JUCE_WEB_BROWSER=0
    JUCE_VST3_CAN_REPLACE_VST2=0
    SID_ASID_VERSION="${PROJECT_VERSION}") # shown after the title

target_link_libraries(SidStationAsid PRIVATE
    sidstation_core
    SidStationAsidAssets
    juce::juce_audio_utils
    PUBLIC
    juce::juce_recommended_config_flags
    juce::juce_recommended_lto_flags
    juce::juce_recommended_warning_flags)

# JUCE-linked tests (opt in with -DSID_BUILD_TESTS=ON). A console app that builds
# the processor and editor and exercises the parameter layout, plugin state
# round-trip, and preset save/load. The pure protocol logic is tested in core.
option(SID_BUILD_TESTS "Build the JUCE-linked SidStation ASID tests" OFF)
if(SID_BUILD_TESTS)
    juce_add_console_app(SidStationAsidTests
        PRODUCT_NAME "SidStation ASID Tests"
        NEEDS_CURL TRUE)
    target_sources(SidStationAsidTests PRIVATE
        tests/StateTests.cpp
        src/AsidProcessor.cpp
        src/AsidEditor.cpp
        src/MidiHub.cpp
        src/MidiLearn.cpp
        src/UpdateCheck.cpp)
    target_include_directories(SidStationAsidTests PRIVATE src)
    sid_sanitize(SidStationAsidTests)
    target_compile_definitions(SidStationAsidTests PRIVATE
        JUCE_WEB_BROWSER=0
        SID_ASID_VERSION="${PROJECT_VERSION}")
    target_link_libraries(SidStationAsidTests PRIVATE
        sidstation_core
        SidStationAsidAssets
        juce::juce_audio_utils
        juce::juce_recommended_config_flags
        juce::juce_recommended_warning_flags)
endif()

# The build copies into the user plugin folders, and the installer into the
# system ones. A host sees both and may load either, so after each build on
# macOS this says so when the system folder also holds SidStation ASID. A target
# of its own, which runs on every build, so the warning comes back for as long
# as the copy is there. It only warns, since removing the copy needs admin
# rights.
if(APPLE)
    set(SID_COPY_CHECKS "")

    foreach(pair IN ITEMS AU:Components VST3:VST3)
        string(REPLACE ":" ";" pair "${pair}")
        list(GET pair 0 format)
        list(GET pair 1 folder)

        list(APPEND SID_COPY_CHECKS COMMAND "${CMAKE_COMMAND}"
            "-DBUILT=$<TARGET_BUNDLE_DIR:SidStationAsid_${format}>"
            "-DSYSTEM_DIR=/Library/Audio/Plug-Ins/${folder}"
            -P "${PROJECT_SOURCE_DIR}/cmake/WarnSystemCopy.cmake")
    endforeach()

    add_custom_target(SidStationAsid_system_copies ALL ${SID_COPY_CHECKS} VERBATIM)
    add_dependencies(SidStationAsid_system_copies SidStationAsid_AU SidStationAsid_VST3)
endif()
