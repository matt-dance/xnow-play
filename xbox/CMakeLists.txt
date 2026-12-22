# FFmpeg's own find module searches for Windows SDK libraries that WindowsApp already provides.
find_path(FFMPEG_INCLUDE libavcodec/avcodec.h REQUIRED)
find_library(AVCODEC avcodec REQUIRED)
find_library(AVUTIL avutil REQUIRED)
set(APPX_VERSION "0.0.1.0" CACHE STRING "Package version; CI raises it so Device Portal upgrades in place")
configure_file(Package.appxmanifest.in ${CMAKE_CURRENT_BINARY_DIR}/Package.appxmanifest @ONLY)
file(GLOB LOGOS CONFIGURE_DEPENDS Assets/*.png)
set(CERTIFICATES ${CMAKE_SOURCE_DIR}/core/assets/cacert.pem)

add_executable(OpenNOWXbox WIN32 main.cpp console.cpp renderer.cpp video_decoder.cpp audio_output.cpp
    ${CMAKE_CURRENT_BINARY_DIR}/Package.appxmanifest ${LOGOS} ${CERTIFICATES})
set_source_files_properties(${LOGOS} PROPERTIES VS_DEPLOYMENT_CONTENT 1 VS_DEPLOYMENT_LOCATION Assets)
set_source_files_properties(${CERTIFICATES} PROPERTIES VS_DEPLOYMENT_CONTENT 1 VS_DEPLOYMENT_LOCATION "")

# Shaders become headers. Feature level 10.0 profiles run on every Xbox.
find_program(FXC fxc HINTS "$ENV{WindowsSdkVerBinPath}/x64" REQUIRED)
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
