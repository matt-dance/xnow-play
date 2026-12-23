# FFmpeg's own find module searches for Windows SDK libraries that WindowsApp already provides.
find_path(FFMPEG_INCLUDE libavcodec/avcodec.h REQUIRED)
find_library(AVCODEC avcodec REQUIRED)
find_library(AVUTIL avutil REQUIRED)
set(APPX_VERSION "0.0.1.0" CACHE STRING "Package version; CI raises it so Device Portal upgrades in place")
configure_file(Package.appxmanifest.in ${CMAKE_CURRENT_BINARY_DIR}/Package.appxmanifest @ONLY)
file(GLOB LOGOS CONFIGURE_DEPENDS Assets/*.png)
set(CERTIFICATES ${CMAKE_SOURCE_DIR}/core/assets/cacert.pem)

add_executable(OpenNOWXbox WIN32 main.cpp navigation.cpp interface.cpp covers.cpp console.cpp renderer.cpp video_decoder.cpp audio_output.cpp
    ${CMAKE_CURRENT_BINARY_DIR}/Package.appxmanifest ${LOGOS} ${CERTIFICATES})
set_source_files_properties(${LOGOS} PROPERTIES VS_DEPLOYMENT_CONTENT 1 VS_DEPLOYMENT_LOCATION Assets)
set_source_files_properties(${CERTIFICATES} PROPERTIES VS_DEPLOYMENT_CONTENT 1 VS_DEPLOYMENT_LOCATION "")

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
    target_sources(OpenNOWXbox PRIVATE ${header})
endforeach()

target_include_directories(OpenNOWXbox PRIVATE ${CMAKE_CURRENT_BINARY_DIR} ${FFMPEG_INCLUDE})
target_link_libraries(OpenNOWXbox PRIVATE core ${AVCODEC} ${AVUTIL} WindowsApp mfuuid strmiids d3d11 dxgi d2d1 dwrite xaudio2 bcrypt ws2_32)
