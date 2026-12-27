# FFmpeg's own find module searches for Windows SDK libraries that WindowsApp already provides.
find_path(FFMPEG_INCLUDE libavcodec/avcodec.h REQUIRED)
find_library(AVCODEC avcodec REQUIRED)
find_library(AVUTIL avutil REQUIRED)
set(APPX_VERSION "0.0.1.0" CACHE STRING "Package version; CI raises it so Device Portal upgrades in place")
configure_file(Package.appxmanifest.in ${CMAKE_CURRENT_BINARY_DIR}/Package.appxmanifest @ONLY)
file(GLOB LOGOS CONFIGURE_DEPENDS Assets/*.png)
file(GLOB SOUNDS CONFIGURE_DEPENDS Assets/Sounds/*.wav)
set(CERTIFICATES ${CMAKE_SOURCE_DIR}/core/assets/cacert.pem)
# The package carries the notice of everything compiled into it, as those licenses ask.
set(NOTICES ${CMAKE_CURRENT_BINARY_DIR}/LICENSES.txt)
file(GLOB NOTICE_FILES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/licenses/*.txt)
file(GLOB DEPENDENCY_NOTICES ${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/share/*/copyright)
if(NOT DEPENDENCY_NOTICES)
    message(FATAL_ERROR "No license texts found for the vcpkg dependencies")
endif()
file(WRITE ${NOTICES} "")
foreach(notice ${CMAKE_SOURCE_DIR}/THIRD_PARTY_NOTICES.md ${CMAKE_SOURCE_DIR}/LICENSE ${NOTICE_FILES} ${DEPENDENCY_NOTICES})
    file(READ ${notice} text)
    get_filename_component(title ${notice} NAME_WE)
    if(title STREQUAL "copyright")
        get_filename_component(title ${notice} DIRECTORY)
        get_filename_component(title ${title} NAME)
    endif()
    file(APPEND ${NOTICES} "==== ${title} ====\n\n${text}\n\n")
endforeach()

add_executable(XNOW WIN32 main.cpp navigation.cpp interface.cpp covers.cpp cover_queue.cpp console.cpp renderer.cpp video_decoder.cpp audio_output.cpp ui_sounds.cpp native_keyboard.cpp
    ${CMAKE_CURRENT_BINARY_DIR}/Package.appxmanifest ${LOGOS} ${SOUNDS} ${CERTIFICATES} ${NOTICES})
set_source_files_properties(${LOGOS} PROPERTIES VS_DEPLOYMENT_CONTENT 1 VS_DEPLOYMENT_LOCATION Assets)
set_source_files_properties(${SOUNDS} PROPERTIES VS_DEPLOYMENT_CONTENT 1 VS_DEPLOYMENT_LOCATION "Assets\\Sounds")
set_source_files_properties(${CERTIFICATES} ${NOTICES} PROPERTIES VS_DEPLOYMENT_CONTENT 1 VS_DEPLOYMENT_LOCATION "")

# Shaders become headers. Feature level 10.0 profiles run on every Xbox.
if(NOT FXC)
    set(KITS "$ENV{ProgramFiles\(x86\)}")
    file(TO_CMAKE_PATH "${KITS}/Windows Kits/10/bin" KITS)
    file(GLOB FXC_FOUND "${KITS}/${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}/x64/fxc.exe" "${KITS}/10.*/x64/fxc.exe")
    if(NOT FXC_FOUND)
        message(FATAL_ERROR "fxc.exe not found under ${KITS}; pass -DFXC=<path>")
    endif()
    list(GET FXC_FOUND 0 FXC_PATH)
    set(FXC "${FXC_PATH}" CACHE FILEPATH "Shader compiler")
endif()
foreach(stage vs ps)
    string(TOUPPER ${stage} STAGE)
    set(header ${CMAKE_CURRENT_BINARY_DIR}/video_${stage}.h)
    add_custom_command(OUTPUT ${header}
        COMMAND ${FXC} /nologo /O3 /T ${stage}_4_0 /E Video${STAGE} /Vn g_Video${STAGE} /Fh ${header} ${CMAKE_CURRENT_SOURCE_DIR}/video.hlsl
        DEPENDS video.hlsl VERBATIM)
    target_sources(XNOW PRIVATE ${header})
    set(ov_header ${CMAKE_CURRENT_BINARY_DIR}/overlay_${stage}.h)
    add_custom_command(OUTPUT ${ov_header}
        COMMAND ${FXC} /nologo /O3 /T ${stage}_4_0 /E Overlay${STAGE} /Vn g_Overlay${STAGE} /Fh ${ov_header} ${CMAKE_CURRENT_SOURCE_DIR}/video.hlsl
        DEPENDS video.hlsl VERBATIM)
    target_sources(XNOW PRIVATE ${ov_header})
endforeach()

# Keep the Release function addresses for interpreting exception offsets in xnow.log.
if(MSVC)
    target_link_options(XNOW PRIVATE "/MAP:${CMAKE_CURRENT_BINARY_DIR}/XNOW.map")
endif()
target_include_directories(XNOW PRIVATE ${CMAKE_CURRENT_BINARY_DIR} ${FFMPEG_INCLUDE})
target_link_libraries(XNOW PRIVATE core ${AVCODEC} ${AVUTIL} WindowsApp mfuuid strmiids d3d11 dxgi d2d1 dwrite xaudio2 bcrypt ws2_32)
