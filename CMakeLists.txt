cmake_minimum_required(VERSION 3.20)

project(AveMediaBridge LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(cmake/AveMediaBridgeSanitizers.cmake)

enable_testing()

get_filename_component(AVEMEDIABRIDGE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}" ABSOLUTE)
set(AVEMEDIABRIDGE_FFMPEG_ROOT
    "${AVEMEDIABRIDGE_ROOT}/ffmpeg"
    CACHE PATH
    "FFmpeg headers, import libraries, and runtime DLL root")
get_filename_component(FFMPEG_ROOT "${AVEMEDIABRIDGE_FFMPEG_ROOT}" ABSOLUTE)
get_filename_component(FFMPEG_INCLUDE_DIR "${FFMPEG_ROOT}/include" ABSOLUTE)
get_filename_component(FFMPEG_LIB_DIR "${FFMPEG_ROOT}/lib" ABSOLUTE)
get_filename_component(FFMPEG_BIN_DIR "${FFMPEG_ROOT}/bin" ABSOLUTE)

file(GLOB FFMPEG_RUNTIME_DLLS CONFIGURE_DEPENDS
    "${FFMPEG_BIN_DIR}/avformat-*.dll"
    "${FFMPEG_BIN_DIR}/avcodec-*.dll"
    "${FFMPEG_BIN_DIR}/avutil-*.dll"
    "${FFMPEG_BIN_DIR}/swresample-*.dll"
)

function(copy_ffmpeg_runtime_dlls target_name)
    foreach(dll_file IN LISTS FFMPEG_RUNTIME_DLLS)
        add_custom_command(TARGET "${target_name}" POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E make_directory
                "$<TARGET_FILE_DIR:${target_name}>/Lib/ffmpeg"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "${dll_file}"
                "$<TARGET_FILE_DIR:${target_name}>"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "${dll_file}"
                "$<TARGET_FILE_DIR:${target_name}>/Lib/ffmpeg"
            VERBATIM
        )
    endforeach()
endfunction()

add_library(AveMediaBridgeCore STATIC
    src/AveMediaBridge.cpp
    src/Core/AudioBufferF32.cpp
    src/Core/AudioStats.cpp
    src/Core/MediaBridgeError.cpp
    src/Decode/AudioDecodeHelpers.cpp
    src/Decode/AudioPresentationSlice.cpp
    src/Decode/PcmFormat.cpp
    src/Export/FfmpegWavAudioExporter.cpp
    src/Import/FfmpegAudioImporter.cpp
    src/Process/AudioBufferProcessor.cpp
)

target_include_directories(AveMediaBridgeCore
    PUBLIC
        "${AVEMEDIABRIDGE_ROOT}/include"
    PRIVATE
        "${FFMPEG_INCLUDE_DIR}"
)

target_link_libraries(AveMediaBridgeCore
    PUBLIC
        "${FFMPEG_LIB_DIR}/avformat.lib"
        "${FFMPEG_LIB_DIR}/avcodec.lib"
        "${FFMPEG_LIB_DIR}/avutil.lib"
        "${FFMPEG_LIB_DIR}/swresample.lib"
)

set(AVEMEDIABRIDGE_DLL_SOURCES
    src/Import/MpegTsAacFrames.cpp
    src/Probe/MpegTsPrivateAac.cpp
    src/Probe/RiffPcmExtent.cpp
    src/Probe/PhysicalPcmExtent.cpp
    src/Probe/G711PcmExtent.cpp
    src/Probe/AviPcmIntegrity.cpp
    src/Probe/BigEndianPcmExtent.cpp
    src/Probe/WideWavePcmExtent.cpp
    src/Dll/ContainerProbeExports.cpp
    src/Probe/ContainerDependency.cpp
    src/Probe/MovSingleFilePolicy.cpp
    src/Dll/AveMediaBridgeDll.cpp
    src/Dll/ImportPcmWriter.cpp
    src/Dll/AveMediaBridgeExportDll.cpp
    src/Export/StreamingExportJob.cpp
    src/Export/FfmpegFloatWavWriter.cpp
    src/Export/ExportScratchIo.cpp
    src/Ffmpeg/FfmpegStreamSelection.cpp
    src/Probe/AdtsAacSequentialPresentation.cpp
    src/Probe/Ac3Eac3SequentialPresentation.cpp
    src/Probe/FlacStreamInfo.cpp
    src/Probe/FrameCountPolicy.cpp
    src/Probe/AacAudioSpecificConfig.cpp
    src/Probe/EbmlSequentialReader.cpp
    src/Probe/MatroskaAacSequentialPresentation.cpp
    src/Probe/MatroskaVorbisTrack.cpp
    src/Probe/MediaOpenValidator.cpp
    src/Probe/MediaProbeService.cpp
    src/Probe/ReaderMediaFacts.cpp
    src/Probe/Mp4Mp3SampleEditTablePresentation.cpp
    src/Probe/Mp4AudioSampleTable.cpp
    src/Probe/Mp3HeaderPresentation.cpp
    src/Probe/NutBoundedTailAuthority.cpp
    src/Probe/OggOpusSequentialPresentation.cpp
    src/Probe/PacketScan.cpp
    src/Probe/PresentationBudgetPolicy.cpp
    src/Probe/ProbeJsonWriter.cpp
    src/Input/StableInputContract.cpp
    src/Input/StableAvioInput.cpp
    src/Input/MediaInputSource.cpp
    src/Input/DemuxSession.cpp
    src/Input/SelectedAudioBinding.cpp
    src/Utils/JsonUtils.cpp
)

add_executable(AveMediaBridgeMpegTsAacIntegrityTests tests/MpegTsAacIntegrityTests.cpp)
target_include_directories(AveMediaBridgeMpegTsAacIntegrityTests PRIVATE "${AVEMEDIABRIDGE_ROOT}/src")
add_test(NAME AveMediaBridgeTests.mpegts_aac_integrity COMMAND AveMediaBridgeMpegTsAacIntegrityTests)

include(cmake/AveMediaBridgeVorbis.cmake)
target_link_libraries(AveMediaBridgeCore PUBLIC AveBridgeVorbis)

function(add_bridge_dll target)
    add_library(${target} SHARED ${AVEMEDIABRIDGE_DLL_SOURCES})
    target_link_libraries(${target} PRIVATE AveMediaBridgeCore advapi32 bcrypt)
    target_include_directories(${target} PRIVATE "${FFMPEG_INCLUDE_DIR}" "${AVEMEDIABRIDGE_ROOT}/src")
    target_compile_definitions(${target} PRIVATE AVEMEDIABRIDGE_BUILD_DLL)
endfunction()
add_bridge_dll(AveMediaBridge)

target_sources(AveMediaBridge PRIVATE
    src/Dll/MatroskaInspectExport.cpp src/Dll/CafAlacInspectExport.cpp
    src/Dll/VobAc3InspectExport.cpp src/Probe/QueuedSourceSha256.cpp)

find_package(Python3 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME AveMediaBridgeTests.physical_pcm_import
        COMMAND "${Python3_EXECUTABLE}" "${AVEMEDIABRIDGE_ROOT}/tests/PhysicalPcmImport.py"
            "$<TARGET_FILE:AveMediaBridge>" "${FFMPEG_BIN_DIR}")
    add_test(NAME AveMediaBridgeTests.g711_pcm_import
        COMMAND "${Python3_EXECUTABLE}" -B "${AVEMEDIABRIDGE_ROOT}/tests/G711PcmImport.py"
            "$<TARGET_FILE:AveMediaBridge>" "${FFMPEG_BIN_DIR}")
    add_test(NAME AveMediaBridgeTests.avi_pcm_integrity
        COMMAND "${Python3_EXECUTABLE}" -B "${AVEMEDIABRIDGE_ROOT}/tests/AviPcmIntegrity.py"
            "$<TARGET_FILE:AveMediaBridge>" "${FFMPEG_BIN_DIR}")
    add_test(NAME AveMediaBridgeTests.riff_pcm_import
        COMMAND "${Python3_EXECUTABLE}" "${AVEMEDIABRIDGE_ROOT}/tests/RiffPcmImport.py"
            "$<TARGET_FILE:AveMediaBridge>" "${FFMPEG_BIN_DIR}")
endif()
find_program(AVEMEDIABRIDGE_TEST_FFMPEG_CLI ffmpeg)
if(Python3_Interpreter_FOUND AND AVEMEDIABRIDGE_TEST_FFMPEG_CLI)
    add_test(NAME AveMediaBridgeTests.mov_pcm_runtime_index
        COMMAND "${Python3_EXECUTABLE}" -B "${AVEMEDIABRIDGE_ROOT}/tests/MovPcmIndexImport.py"
            "$<TARGET_FILE:AveMediaBridge>" "${FFMPEG_BIN_DIR}" "${AVEMEDIABRIDGE_TEST_FFMPEG_CLI}")
    add_test(NAME AveMediaBridgeTests.mp4_alac_runtime_index
        COMMAND "${Python3_EXECUTABLE}" -B "${AVEMEDIABRIDGE_ROOT}/tests/Mp4AlacIndexImport.py"
            "$<TARGET_FILE:AveMediaBridge>" "${FFMPEG_BIN_DIR}" "${AVEMEDIABRIDGE_TEST_FFMPEG_CLI}")
    add_test(NAME AveMediaBridgeTests.mp4_alac_verbatim32
        COMMAND "${Python3_EXECUTABLE}" -B "${AVEMEDIABRIDGE_ROOT}/tests/Mp4AlacVerbatim32.py"
            "$<TARGET_FILE:AveMediaBridge>" "${FFMPEG_BIN_DIR}" "${AVEMEDIABRIDGE_TEST_FFMPEG_CLI}")
    add_test(NAME AveMediaBridgeTests.mp4_aac_runtime_index
        COMMAND "${Python3_EXECUTABLE}" "${AVEMEDIABRIDGE_ROOT}/tests/Mp4AacIndexImport.py"
            "$<TARGET_FILE:AveMediaBridge>" "${FFMPEG_BIN_DIR}" "${AVEMEDIABRIDGE_TEST_FFMPEG_CLI}")
    add_test(NAME AveMediaBridgeTests.incomplete_audio_import
        COMMAND "${Python3_EXECUTABLE}" "${AVEMEDIABRIDGE_ROOT}/tests/IncompleteAudioImport.py"
            "$<TARGET_FILE:AveMediaBridge>" "${FFMPEG_BIN_DIR}" "${AVEMEDIABRIDGE_TEST_FFMPEG_CLI}")
    add_test(NAME AveMediaBridgeTests.concurrent_aac_imports
        COMMAND "${Python3_EXECUTABLE}" -B "${AVEMEDIABRIDGE_ROOT}/tests/ConcurrentAacImports.py"
            "$<TARGET_FILE:AveMediaBridge>" "${FFMPEG_BIN_DIR}" "${AVEMEDIABRIDGE_TEST_FFMPEG_CLI}")
    set_tests_properties(AveMediaBridgeTests.concurrent_aac_imports PROPERTIES TIMEOUT 90)
    add_test(NAME AveMediaBridgeTests.source_packet_progress
        COMMAND "${Python3_EXECUTABLE}" -B "${AVEMEDIABRIDGE_ROOT}/tests/SourcePacketProgress.py"
            "$<TARGET_FILE:AveMediaBridge>" "${FFMPEG_BIN_DIR}" "${AVEMEDIABRIDGE_TEST_FFMPEG_CLI}")
    add_test(NAME AveMediaBridgeTests.matroska_vorbis_track
        COMMAND "${Python3_EXECUTABLE}" "${AVEMEDIABRIDGE_ROOT}/tests/MatroskaVorbisTrack.py"
            "$<TARGET_FILE:AveMediaBridge>" "${FFMPEG_BIN_DIR}" "${AVEMEDIABRIDGE_TEST_FFMPEG_CLI}")
    add_test(NAME AveMediaBridgeTests.short_packet_imports
        COMMAND "${Python3_EXECUTABLE}" "${AVEMEDIABRIDGE_ROOT}/tests/ShortPacketImports.py"
            "$<TARGET_FILE:AveMediaBridge>" "${FFMPEG_BIN_DIR}" "${AVEMEDIABRIDGE_TEST_FFMPEG_CLI}")
    set_tests_properties(AveMediaBridgeTests.short_packet_imports PROPERTIES SKIP_RETURN_CODE 77)
    add_test(NAME AveMediaBridgeTests.short_elementary_probe
        COMMAND "${Python3_EXECUTABLE}" "${AVEMEDIABRIDGE_ROOT}/tests/ShortElementaryProbe.py"
            "$<TARGET_FILE:AveMediaBridge>" "${FFMPEG_BIN_DIR}" "${AVEMEDIABRIDGE_TEST_FFMPEG_CLI}")
    set_tests_properties(AveMediaBridgeTests.short_elementary_probe PROPERTIES SKIP_RETURN_CODE 77)
    add_test(NAME AveMediaBridgeTests.video_packet_ruler
        COMMAND "${Python3_EXECUTABLE}" "${AVEMEDIABRIDGE_ROOT}/tests/VideoPacketRuler.py"
            "$<TARGET_FILE:AveMediaBridge>" "${FFMPEG_BIN_DIR}" "${AVEMEDIABRIDGE_TEST_FFMPEG_CLI}")
    add_test(NAME AveMediaBridgeTests.flv_mp3_prefix
        COMMAND "${Python3_EXECUTABLE}" "${AVEMEDIABRIDGE_ROOT}/tests/FlvMp3Prefix.py"
            "$<TARGET_FILE:AveMediaBridge>" "${FFMPEG_BIN_DIR}" "${AVEMEDIABRIDGE_TEST_FFMPEG_CLI}")
    add_test(NAME AveMediaBridgeTests.ogg_opus_page_loss
        COMMAND "${Python3_EXECUTABLE}" -B "${AVEMEDIABRIDGE_ROOT}/tests/OggOpusPageLoss.py"
            "$<TARGET_FILE:AveMediaBridge>" "${FFMPEG_BIN_DIR}" "${AVEMEDIABRIDGE_TEST_FFMPEG_CLI}"
            "$<TARGET_FILE:AveMediaBridgeOggOpusSequentialPresentationTests>")
    add_test(NAME AveMediaBridgeTests.mpegts_private_aac
        COMMAND "${Python3_EXECUTABLE}" "${AVEMEDIABRIDGE_ROOT}/tests/MpegTsPrivateAac.py"
            "$<TARGET_FILE:AveMediaBridge>" "${FFMPEG_BIN_DIR}" "${AVEMEDIABRIDGE_TEST_FFMPEG_CLI}")
    add_test(NAME AveMediaBridgeTests.mpegts_aac_recovery
        COMMAND "${Python3_EXECUTABLE}" "${AVEMEDIABRIDGE_ROOT}/tests/MpegTsAacRecovery.py"
            "$<TARGET_FILE:AveMediaBridge>" "${FFMPEG_BIN_DIR}" "${AVEMEDIABRIDGE_TEST_FFMPEG_CLI}")
    add_test(NAME AveMediaBridgeTests.combined_matroska_source
        COMMAND "${Python3_EXECUTABLE}" "${AVEMEDIABRIDGE_ROOT}/tests/CombinedMatroskaSource.py"
            "$<TARGET_FILE:AveMediaBridge>" "${FFMPEG_BIN_DIR}" "${AVEMEDIABRIDGE_TEST_FFMPEG_CLI}")
    add_test(NAME AveMediaBridgeTests.combined_caf_alac_source
        COMMAND "${Python3_EXECUTABLE}" "${AVEMEDIABRIDGE_ROOT}/tests/CombinedCafAlacSource.py"
            "$<TARGET_FILE:AveMediaBridge>" "${FFMPEG_BIN_DIR}" "${AVEMEDIABRIDGE_TEST_FFMPEG_CLI}")
    add_test(NAME AveMediaBridgeTests.short_vorbis_import
        COMMAND "${Python3_EXECUTABLE}" "${AVEMEDIABRIDGE_ROOT}/tests/ShortVorbisImport.py"
            "$<TARGET_FILE:AveMediaBridge>" "${FFMPEG_BIN_DIR}" "${AVEMEDIABRIDGE_TEST_FFMPEG_CLI}")
    add_test(NAME AveMediaBridgeTests.extended_vorbis_reader
        COMMAND "${Python3_EXECUTABLE}" "${AVEMEDIABRIDGE_ROOT}/tests/ExtendedVorbisReader.py"
            "$<TARGET_FILE:AveMediaBridge>" "${FFMPEG_BIN_DIR}" "${AVEMEDIABRIDGE_TEST_FFMPEG_CLI}")
    set_tests_properties(AveMediaBridgeTests.short_vorbis_import AveMediaBridgeTests.extended_vorbis_reader
        AveMediaBridgeTests.matroska_vorbis_track
        PROPERTIES SKIP_RETURN_CODE 77)
endif()

add_executable(AveMediaBridgeGuardedImportTests tests/GuardedImportTests.cpp)
target_link_libraries(AveMediaBridgeGuardedImportTests PRIVATE AveMediaBridge)
target_include_directories(AveMediaBridgeGuardedImportTests PRIVATE "${AVEMEDIABRIDGE_ROOT}/include")
copy_ffmpeg_runtime_dlls(AveMediaBridgeGuardedImportTests)
add_test(NAME AveMediaBridgeTests.guarded_import COMMAND AveMediaBridgeGuardedImportTests)

option(AVEMEDIABRIDGE_ENABLE_EXPORT_IO_TEST_DLLS "TEST_ONLY private writer-fault Bridge variants" OFF)
if(AVEMEDIABRIDGE_ENABLE_EXPORT_IO_TEST_DLLS)
    foreach(fault IN ITEMS DiskFull ShortWrite)
        set(target AveMediaBridgeExport${fault}Test)
        add_bridge_dll(${target})
        set_target_properties(${target} PROPERTIES EXCLUDE_FROM_ALL TRUE)
        target_compile_definitions(${target} PRIVATE AVEMEDIABRIDGE_TEST_ONLY_EXPORT_IO
            AVEMEDIABRIDGE_TEST_ONLY_EXPORT_${fault})
        copy_ffmpeg_runtime_dlls(${target})
    endforeach()
endif()

add_executable(AveMediaBridgeLabApp
    app/main.cpp
)

target_link_libraries(AveMediaBridgeLabApp PRIVATE AveMediaBridgeCore)
target_include_directories(AveMediaBridgeLabApp PRIVATE "${FFMPEG_INCLUDE_DIR}")
target_compile_definitions(AveMediaBridgeLabApp PRIVATE
    AVEMEDIABRIDGE_PROJECT_ROOT="${AVEMEDIABRIDGE_ROOT}"
    AVEMEDIABRIDGE_FFMPEG_INCLUDE="${FFMPEG_INCLUDE_DIR}"
    AVEMEDIABRIDGE_FFMPEG_LIB="${FFMPEG_LIB_DIR}"
    AVEMEDIABRIDGE_FFMPEG_BIN="${FFMPEG_BIN_DIR}"
)

add_dependencies(AveMediaBridgeLabApp AveMediaBridge)

add_custom_command(TARGET AveMediaBridgeLabApp POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "$<TARGET_FILE:AveMediaBridge>"
        "$<TARGET_FILE_DIR:AveMediaBridgeLabApp>"
    VERBATIM
)

copy_ffmpeg_runtime_dlls(AveMediaBridgeLabApp)

include(cmake/AveMediaBridgeExportTests.cmake)
include(cmake/AveMediaBridgeStableInputTests.cmake)
include(cmake/AveMediaBridgeReaderImportTests.cmake)

add_executable(AveMediaBridgeAudioPresentationSliceTests
    tests/AudioPresentationSliceTests.cpp
)

target_link_libraries(AveMediaBridgeAudioPresentationSliceTests PRIVATE AveMediaBridgeCore)
target_include_directories(AveMediaBridgeAudioPresentationSliceTests PRIVATE
    "${AVEMEDIABRIDGE_ROOT}/src"
    "${FFMPEG_INCLUDE_DIR}"
)
copy_ffmpeg_runtime_dlls(AveMediaBridgeAudioPresentationSliceTests)

add_test(
    NAME AveMediaBridgeTests.audio_presentation_slice
    COMMAND AveMediaBridgeAudioPresentationSliceTests
)

add_executable(AveMediaBridgeAudioPresentationEvidenceScanTests
    tests/AudioPresentationEvidenceScanTests.cpp
    src/Probe/AviPcmIntegrity.cpp
    src/Probe/FrameCountPolicy.cpp
    src/Probe/PacketScan.cpp
    src/Input/StableInputContract.cpp
    src/Input/StableAvioInput.cpp
    src/Input/MediaInputSource.cpp
    src/Input/DemuxSession.cpp
    src/Input/SelectedAudioBinding.cpp
)

target_link_libraries(AveMediaBridgeAudioPresentationEvidenceScanTests PRIVATE AveMediaBridgeCore)
target_include_directories(AveMediaBridgeAudioPresentationEvidenceScanTests PRIVATE
    "${AVEMEDIABRIDGE_ROOT}/src"
    "${FFMPEG_INCLUDE_DIR}"
)
copy_ffmpeg_runtime_dlls(AveMediaBridgeAudioPresentationEvidenceScanTests)

add_test(
    NAME AveMediaBridgeTests.audio_presentation_evidence_scan
    COMMAND AveMediaBridgeAudioPresentationEvidenceScanTests
)

add_executable(AveMediaBridgeMediaOpenValidationTests
    tests/MediaOpenValidationTests.cpp
    src/Probe/MediaOpenValidator.cpp
)

target_link_libraries(AveMediaBridgeMediaOpenValidationTests PRIVATE AveMediaBridgeCore)
target_include_directories(AveMediaBridgeMediaOpenValidationTests PRIVATE
    "${AVEMEDIABRIDGE_ROOT}/src"
    "${FFMPEG_INCLUDE_DIR}"
)
copy_ffmpeg_runtime_dlls(AveMediaBridgeMediaOpenValidationTests)

add_test(
    NAME AveMediaBridgeTests.media_open_validation
    COMMAND AveMediaBridgeMediaOpenValidationTests
)

set(AVEMEDIABRIDGE_MATROSKA_CODEC_DELAY_TEST_MEDIA
    "${AVEMEDIABRIDGE_ROOT}/../AveMediaBridge_tests_40min_speech/10_mkv_h264_aac_stereo_48000.mkv"
    CACHE FILEPATH
    "External Matroska/AAC CodecDelay regression media")
set(AVEMEDIABRIDGE_MATROSKA_CODEC_DELAY_TEST_MASTER
    "${AVEMEDIABRIDGE_ROOT}/../AveMediaBridge_tests_40min_speech/_source/speech_40min_master_48000_stereo_f32.wav"
    CACHE FILEPATH
    "External exact PCM master for the Matroska CodecDelay regression")
set(AVEMEDIABRIDGE_MATROSKA_CODEC_DELAY_EXPECTED_FRAMES
    115200000
    CACHE STRING
    "Expected decoded presentation frames for the CodecDelay regression media")
set(AVEMEDIABRIDGE_MATROSKA_CODEC_DELAY_EXPECTED_SKIP
    1024
    CACHE STRING
    "Expected initial skip frames for the CodecDelay regression media")
set(AVEMEDIABRIDGE_MATROSKA_CODEC_DELAY_EXPECTED_PROBE_FRAMES
    115201008
    CACHE STRING
    "Expected raw rounded container frame estimate for the CodecDelay regression media")

add_executable(AveMediaBridgeMatroskaCodecDelaySkipTests
    tests/MatroskaCodecDelaySkipTests.cpp
    src/Probe/AviPcmIntegrity.cpp
    src/Probe/FrameCountPolicy.cpp
    src/Probe/PacketScan.cpp
    src/Input/StableInputContract.cpp
    src/Input/StableAvioInput.cpp
    src/Input/MediaInputSource.cpp
    src/Input/DemuxSession.cpp
    src/Input/SelectedAudioBinding.cpp
)

target_link_libraries(AveMediaBridgeMatroskaCodecDelaySkipTests PRIVATE
    AveMediaBridge
    AveMediaBridgeCore
    "${FFMPEG_LIB_DIR}/avformat.lib"
    "${FFMPEG_LIB_DIR}/avcodec.lib"
    "${FFMPEG_LIB_DIR}/avutil.lib"
    "${FFMPEG_LIB_DIR}/swresample.lib"
)
target_include_directories(AveMediaBridgeMatroskaCodecDelaySkipTests PRIVATE
    "${AVEMEDIABRIDGE_ROOT}"
    "${AVEMEDIABRIDGE_ROOT}/src"
    "${FFMPEG_INCLUDE_DIR}"
)
copy_ffmpeg_runtime_dlls(AveMediaBridgeMatroskaCodecDelaySkipTests)

add_test(
    NAME AveMediaBridgeTests.matroska_codec_delay_skip
    COMMAND AveMediaBridgeMatroskaCodecDelaySkipTests
        "${AVEMEDIABRIDGE_MATROSKA_CODEC_DELAY_TEST_MEDIA}"
        "${AVEMEDIABRIDGE_MATROSKA_CODEC_DELAY_TEST_MASTER}"
        "${AVEMEDIABRIDGE_MATROSKA_CODEC_DELAY_EXPECTED_FRAMES}"
        "${AVEMEDIABRIDGE_MATROSKA_CODEC_DELAY_EXPECTED_SKIP}"
        "${AVEMEDIABRIDGE_MATROSKA_CODEC_DELAY_EXPECTED_PROBE_FRAMES}"
)
set_tests_properties(
    AveMediaBridgeTests.matroska_codec_delay_skip
    PROPERTIES SKIP_RETURN_CODE 77)

set(AVEMEDIABRIDGE_MP4_MP3_PRESENTATION_TEST_MEDIA
    "${AVEMEDIABRIDGE_ROOT}/../AveMediaBridge_tests_40min_speech/28_mp4_h264_mp3_stereo_44100.mp4"
    CACHE FILEPATH
    "External MP4/MP3 post-scan presentation-authority regression media")

add_executable(AveMediaBridgeMp4Mp3LoadingReadyPresentationTests
    tests/Mp4Mp3LoadingReadyPresentationTests.cpp
    src/Probe/AviPcmIntegrity.cpp
    src/Probe/FrameCountPolicy.cpp
    src/Probe/PacketScan.cpp
    src/Input/StableInputContract.cpp
    src/Input/StableAvioInput.cpp
    src/Input/MediaInputSource.cpp
    src/Input/DemuxSession.cpp
    src/Input/SelectedAudioBinding.cpp
)

target_link_libraries(AveMediaBridgeMp4Mp3LoadingReadyPresentationTests PRIVATE
    AveMediaBridge
    AveMediaBridgeCore
    "${FFMPEG_LIB_DIR}/avformat.lib"
    "${FFMPEG_LIB_DIR}/avcodec.lib"
    "${FFMPEG_LIB_DIR}/avutil.lib"
    "${FFMPEG_LIB_DIR}/swresample.lib"
)
target_include_directories(AveMediaBridgeMp4Mp3LoadingReadyPresentationTests PRIVATE
    "${AVEMEDIABRIDGE_ROOT}"
    "${AVEMEDIABRIDGE_ROOT}/src"
    "${FFMPEG_INCLUDE_DIR}"
)
copy_ffmpeg_runtime_dlls(AveMediaBridgeMp4Mp3LoadingReadyPresentationTests)

add_test(
    NAME AveMediaBridgeTests.mp4_mp3_loading_ready_presentation
    COMMAND AveMediaBridgeMp4Mp3LoadingReadyPresentationTests
        "${AVEMEDIABRIDGE_MP4_MP3_PRESENTATION_TEST_MEDIA}"
)
set_tests_properties(
    AveMediaBridgeTests.mp4_mp3_loading_ready_presentation
    PROPERTIES SKIP_RETURN_CODE 77)

set(AVEMEDIABRIDGE_EA102_VORBIS_TEST_MEDIA
    "${AVEMEDIABRIDGE_ROOT}/../AveMediaBridge_test_laboratory_v1/exact_authority/valid/vorbis/EA102_ogg_vorbis_48000_63.ogg"
    CACHE FILEPATH
    "External 63-frame Ogg Vorbis exact-total regression media")
set(AVEMEDIABRIDGE_EA120_VORBIS_TEST_MEDIA
    "${AVEMEDIABRIDGE_ROOT}/../AveMediaBridge_test_laboratory_v1/exact_authority/valid/vorbis/EA120_ogg_vorbis_11025_1023.ogg"
    CACHE FILEPATH
    "External 1023-frame Ogg Vorbis exact-total regression media")
set(AVEMEDIABRIDGE_GOLDEN06_VORBIS_TEST_MEDIA
    "${AVEMEDIABRIDGE_ROOT}/../AveMediaBridge_tests_40min_speech/06_ogg_vorbis_stereo_44100.ogg"
    CACHE FILEPATH
    "External long Ogg Vorbis Golden regression media")

add_executable(AveMediaBridgeExactTotalPresentationBudgetTests
    tests/ExactTotalPresentationBudgetTests.cpp
    src/Probe/FlacStreamInfo.cpp
    src/Probe/PresentationBudgetPolicy.cpp
)

target_link_libraries(AveMediaBridgeExactTotalPresentationBudgetTests PRIVATE
    AveMediaBridge
    AveMediaBridgeCore
    bcrypt
)
target_include_directories(AveMediaBridgeExactTotalPresentationBudgetTests PRIVATE
    "${AVEMEDIABRIDGE_ROOT}"
    "${FFMPEG_INCLUDE_DIR}"
)
copy_ffmpeg_runtime_dlls(AveMediaBridgeExactTotalPresentationBudgetTests)
add_test(NAME AveMediaBridgeTests.presentation_budget_policy
    COMMAND AveMediaBridgeExactTotalPresentationBudgetTests --policy-only)

add_test(
    NAME AveMediaBridgeTests.exact_total_presentation_budget
    COMMAND AveMediaBridgeExactTotalPresentationBudgetTests
        "${AVEMEDIABRIDGE_EA102_VORBIS_TEST_MEDIA}"
        "${AVEMEDIABRIDGE_EA120_VORBIS_TEST_MEDIA}"
        "${AVEMEDIABRIDGE_GOLDEN06_VORBIS_TEST_MEDIA}"
)
set_tests_properties(
    AveMediaBridgeTests.exact_total_presentation_budget
    PROPERTIES SKIP_RETURN_CODE 77)

set(AVEMEDIABRIDGE_EA020_FLAC_TEST_MEDIA
    "${AVEMEDIABRIDGE_ROOT}/../AveMediaBridge_test_laboratory_v1/exact_authority/valid/pcm_lossless/EA020_mka_flac_16000_257.mka"
    CACHE FILEPATH
    "External MKA/FLAC 257-frame STREAMINFO regression media")
set(AVEMEDIABRIDGE_EA069_FLAC_TEST_MEDIA
    "${AVEMEDIABRIDGE_ROOT}/../AveMediaBridge_test_laboratory_v1/exact_authority/valid/pcm_lossless/EA069_mka_flac_48000_102400.mka"
    CACHE FILEPATH
    "External MKA/FLAC 102400-frame STREAMINFO regression media")
set(AVEMEDIABRIDGE_EA085_FLAC_TEST_MEDIA
    "${AVEMEDIABRIDGE_ROOT}/../AveMediaBridge_test_laboratory_v1/exact_authority/valid/pcm_lossless/EA085_mka_flac_48000_103423.mka"
    CACHE FILEPATH
    "External MKA/FLAC 103423-frame STREAMINFO regression media")
set(AVEMEDIABRIDGE_EA094_FLAC_TEST_MEDIA
    "${AVEMEDIABRIDGE_ROOT}/../AveMediaBridge_test_laboratory_v1/exact_authority/valid/pcm_lossless/EA094_mka_flac_48000_28801023.mka"
    CACHE FILEPATH
    "External MKA/FLAC long STREAMINFO regression media")

add_executable(AveMediaBridgeFlacStreamInfoPresentationAuthorityTests
    tests/FlacStreamInfoPresentationAuthorityTests.cpp
    src/Probe/FlacStreamInfo.cpp
    src/Probe/PresentationBudgetPolicy.cpp
)

target_link_libraries(AveMediaBridgeFlacStreamInfoPresentationAuthorityTests PRIVATE
    AveMediaBridge
    AveMediaBridgeCore
    bcrypt
)
target_include_directories(AveMediaBridgeFlacStreamInfoPresentationAuthorityTests PRIVATE
    "${AVEMEDIABRIDGE_ROOT}"
    "${FFMPEG_INCLUDE_DIR}"
)
copy_ffmpeg_runtime_dlls(AveMediaBridgeFlacStreamInfoPresentationAuthorityTests)

add_test(
    NAME AveMediaBridgeTests.flac_streaminfo_presentation_authority
    COMMAND AveMediaBridgeFlacStreamInfoPresentationAuthorityTests
        "${AVEMEDIABRIDGE_EA020_FLAC_TEST_MEDIA}"
        "${AVEMEDIABRIDGE_EA069_FLAC_TEST_MEDIA}"
        "${AVEMEDIABRIDGE_EA085_FLAC_TEST_MEDIA}"
        "${AVEMEDIABRIDGE_EA094_FLAC_TEST_MEDIA}"
)
set_tests_properties(
    AveMediaBridgeTests.flac_streaminfo_presentation_authority
    PROPERTIES SKIP_RETURN_CODE 77)

set(AVEMEDIABRIDGE_EA021_NUT_PCM_TEST_MEDIA
    "${AVEMEDIABRIDGE_ROOT}/../AveMediaBridge_test_laboratory_v1/exact_authority/valid/pcm_lossless/EA021_nut_pcm_22050_257.nut"
    CACHE FILEPATH
    "External NUT/PCM 257-frame bounded-tail regression media")
set(AVEMEDIABRIDGE_EA119_NUT_PCM_TEST_MEDIA
    "${AVEMEDIABRIDGE_ROOT}/../AveMediaBridge_test_laboratory_v1/exact_authority/valid/pcm_lossless/EA119_nut_pcm_192000_191999.nut"
    CACHE FILEPATH
    "External NUT/PCM 191999-frame bounded-tail regression media")
set(AVEMEDIABRIDGE_EA136_NUT_PCM_TEST_MEDIA
    "${AVEMEDIABRIDGE_ROOT}/../AveMediaBridge_test_laboratory_v1/exact_authority/valid/pcm_lossless/EA136_nut_pcm_88200_1058537.nut"
    CACHE FILEPATH
    "External NUT/PCM 1058537-frame bounded-tail regression media")
set(AVEMEDIABRIDGE_NUT_TAIL_RESEARCH_FIXTURE_ROOT
    "${AVEMEDIABRIDGE_ROOT}/../ffmpeglab/research/nut_bounded_tail_authority/fixtures"
    CACHE PATH
    "External read-only NUT bounded-tail failure and multistream fixtures")

add_executable(AveMediaBridgeNutBoundedTailAuthorityTests
    tests/NutBoundedTailAuthorityTests.cpp
    src/Probe/NutBoundedTailAuthority.cpp
)

target_link_libraries(AveMediaBridgeNutBoundedTailAuthorityTests PRIVATE
    AveMediaBridge
    AveMediaBridgeCore
    "${FFMPEG_LIB_DIR}/avformat.lib"
    "${FFMPEG_LIB_DIR}/avcodec.lib"
    "${FFMPEG_LIB_DIR}/avutil.lib"
    bcrypt
)
target_include_directories(AveMediaBridgeNutBoundedTailAuthorityTests PRIVATE
    "${AVEMEDIABRIDGE_ROOT}"
    "${FFMPEG_INCLUDE_DIR}"
)
copy_ffmpeg_runtime_dlls(AveMediaBridgeNutBoundedTailAuthorityTests)

add_test(
    NAME AveMediaBridgeTests.nut_bounded_tail_authority
    COMMAND AveMediaBridgeNutBoundedTailAuthorityTests
        "${AVEMEDIABRIDGE_EA021_NUT_PCM_TEST_MEDIA}"
        "${AVEMEDIABRIDGE_EA119_NUT_PCM_TEST_MEDIA}"
        "${AVEMEDIABRIDGE_EA136_NUT_PCM_TEST_MEDIA}"
        "${AVEMEDIABRIDGE_NUT_TAIL_RESEARCH_FIXTURE_ROOT}"
)
set_tests_properties(
    AveMediaBridgeTests.nut_bounded_tail_authority
    PROPERTIES SKIP_RETURN_CODE 77)

set(AVEMEDIABRIDGE_MP3_HEADER_FIXTURE_ROOT
    "${AVEMEDIABRIDGE_ROOT}/../ffmpeglab/research/mp3_header_authority/fixtures"
    CACHE PATH
    "External read-only MP3 header-authority research fixtures")
set(AVEMEDIABRIDGE_REAL_MP3_HEADER_TEST_MEDIA
    "${AVEMEDIABRIDGE_ROOT}/../AveMediaBridge_tests_40min_speech/02_mp3_stereo_44100.mp3"
    CACHE FILEPATH
    "External real 40-minute standalone MP3 regression media")
set(AVEMEDIABRIDGE_NO_XING_MP3_TEST_MEDIA
    "${AVEMEDIABRIDGE_MP3_HEADER_FIXTURE_ROOT}/no_xing.mp3"
    CACHE FILEPATH
    "External standalone MP3 full-scan fallback regression media")

add_executable(AveMediaBridgeMp3HeaderPresentationAuthorityTests
    tests/Mp3HeaderPresentationAuthorityTests.cpp
    src/Probe/Mp3HeaderPresentation.cpp
)

target_link_libraries(AveMediaBridgeMp3HeaderPresentationAuthorityTests PRIVATE
    AveMediaBridge
    AveMediaBridgeCore
    "${FFMPEG_LIB_DIR}/avformat.lib"
    "${FFMPEG_LIB_DIR}/avcodec.lib"
    "${FFMPEG_LIB_DIR}/avutil.lib"
    bcrypt
)
target_include_directories(AveMediaBridgeMp3HeaderPresentationAuthorityTests PRIVATE
    "${AVEMEDIABRIDGE_ROOT}"
    "${FFMPEG_INCLUDE_DIR}"
)
copy_ffmpeg_runtime_dlls(AveMediaBridgeMp3HeaderPresentationAuthorityTests)

add_test(
    NAME AveMediaBridgeTests.mp3_header_presentation_authority
    COMMAND AveMediaBridgeMp3HeaderPresentationAuthorityTests
        "${AVEMEDIABRIDGE_ROOT}/../AveMediaBridge_test_laboratory_v1"
        "${AVEMEDIABRIDGE_MP3_HEADER_FIXTURE_ROOT}"
        "${AVEMEDIABRIDGE_REAL_MP3_HEADER_TEST_MEDIA}"
        "${AVEMEDIABRIDGE_NO_XING_MP3_TEST_MEDIA}"
        "${AVEMEDIABRIDGE_MP4_MP3_PRESENTATION_TEST_MEDIA}"
)
set_tests_properties(
    AveMediaBridgeTests.mp3_header_presentation_authority
    PROPERTIES SKIP_RETURN_CODE 77)

set(AVEMEDIABRIDGE_MP4_MP3_SAMPLE_TABLE_FIXTURE_ROOT
    "${AVEMEDIABRIDGE_ROOT}/../ffmpeglab/research/mp4_mp3_sample_table_authority/fixtures"
    CACHE PATH
    "External read-only MP4/MP3 sample/edit-table research fixtures")

add_executable(AveMediaBridgeMp4Mp3SampleEditTablePresentationTests
    tests/Mp4Mp3SampleEditTablePresentationTests.cpp
    src/Probe/Mp4Mp3SampleEditTablePresentation.cpp
)
target_link_libraries(AveMediaBridgeMp4Mp3SampleEditTablePresentationTests PRIVATE
    AveMediaBridge
    AveMediaBridgeCore
    "${FFMPEG_LIB_DIR}/avformat.lib"
    "${FFMPEG_LIB_DIR}/avcodec.lib"
    "${FFMPEG_LIB_DIR}/avutil.lib"
)
target_include_directories(AveMediaBridgeMp4Mp3SampleEditTablePresentationTests PRIVATE
    "${AVEMEDIABRIDGE_ROOT}"
    "${AVEMEDIABRIDGE_ROOT}/src"
    "${FFMPEG_INCLUDE_DIR}"
)
copy_ffmpeg_runtime_dlls(AveMediaBridgeMp4Mp3SampleEditTablePresentationTests)

add_test(
    NAME AveMediaBridgeTests.mp4_mp3_sample_edit_table_presentation
    COMMAND AveMediaBridgeMp4Mp3SampleEditTablePresentationTests
        "${AVEMEDIABRIDGE_MP4_MP3_SAMPLE_TABLE_FIXTURE_ROOT}"
        "${AVEMEDIABRIDGE_ROOT}/../AveMediaBridge_test_laboratory_v1"
        "${AVEMEDIABRIDGE_MP4_MP3_PRESENTATION_TEST_MEDIA}"
)
set_tests_properties(
    AveMediaBridgeTests.mp4_mp3_sample_edit_table_presentation
    PROPERTIES SKIP_RETURN_CODE 77)

set(AVEMEDIABRIDGE_OGG_OPUS_SEQUENTIAL_FIXTURE_ROOT
    "${AVEMEDIABRIDGE_ROOT}/../ffmpeglab/research/ogg_opus_sequential_exact_scan/fixtures"
    CACHE PATH
    "External read-only Ogg Opus sequential-authority research fixtures")
set(AVEMEDIABRIDGE_GOLDEN07_OPUS_TEST_MEDIA
    "${AVEMEDIABRIDGE_ROOT}/../AveMediaBridge_tests_40min_speech/07_ogg_opus_stereo_48000.opus"
    CACHE FILEPATH
    "External long Ogg Opus sequential-authority regression media")

add_executable(AveMediaBridgeOggOpusSequentialPresentationTests
    tests/OggOpusSequentialPresentationTests.cpp
    src/Probe/OggOpusSequentialPresentation.cpp
)

target_link_libraries(AveMediaBridgeOggOpusSequentialPresentationTests PRIVATE
    AveMediaBridge
    AveMediaBridgeCore
    "${FFMPEG_LIB_DIR}/avformat.lib"
    "${FFMPEG_LIB_DIR}/avcodec.lib"
    "${FFMPEG_LIB_DIR}/avutil.lib"
)
target_include_directories(AveMediaBridgeOggOpusSequentialPresentationTests PRIVATE
    "${AVEMEDIABRIDGE_ROOT}"
    "${AVEMEDIABRIDGE_ROOT}/src"
    "${FFMPEG_INCLUDE_DIR}"
)
copy_ffmpeg_runtime_dlls(AveMediaBridgeOggOpusSequentialPresentationTests)

add_test(
    NAME AveMediaBridgeTests.ogg_opus_sequential_presentation
    COMMAND AveMediaBridgeOggOpusSequentialPresentationTests
        "${AVEMEDIABRIDGE_OGG_OPUS_SEQUENTIAL_FIXTURE_ROOT}"
        "${AVEMEDIABRIDGE_ROOT}/../AveMediaBridge_test_laboratory_v1"
        "${AVEMEDIABRIDGE_GOLDEN07_OPUS_TEST_MEDIA}"
)
set_tests_properties(
    AveMediaBridgeTests.ogg_opus_sequential_presentation
    PROPERTIES SKIP_RETURN_CODE 77)

add_test(
    NAME AveMediaBridgeTests.ogg_opus_pinned_handoff
    COMMAND AveMediaBridgeOggOpusSequentialPresentationTests --pinned-handoff
        "${AVEMEDIABRIDGE_OGG_OPUS_SEQUENTIAL_FIXTURE_ROOT}"
)
set_tests_properties(AveMediaBridgeTests.ogg_opus_pinned_handoff PROPERTIES SKIP_RETURN_CODE 77)

set(AVEMEDIABRIDGE_MATROSKA_AAC_RESEARCH_FIXTURE_ROOT
    "${AVEMEDIABRIDGE_ROOT}/../ffmpeglab/research/matroska_aac_exact_authority/fixtures"
    CACHE PATH
    "External read-only Matroska AAC exact-authority research fixtures")
set(AVEMEDIABRIDGE_MATROSKA_AAC_IMPLEMENTATION_FIXTURE_ROOT
    "${AVEMEDIABRIDGE_ROOT}/../ffmpeglab/research/matroska_aac_sequential_exact_scan_fix/fixtures"
    CACHE PATH
    "External read-only Matroska AAC implementation fixtures")
set(AVEMEDIABRIDGE_GOLDEN10_AAC_TEST_MEDIA
    "${AVEMEDIABRIDGE_ROOT}/../AveMediaBridge_tests_40min_speech/10_mkv_h264_aac_stereo_48000.mkv"
    CACHE FILEPATH
    "External long Matroska AAC regression media")

add_executable(AveMediaBridgeMatroskaAacSequentialPresentationTests
    tests/MatroskaAacSequentialPresentationTests.cpp
    src/Probe/AacAudioSpecificConfig.cpp
    src/Probe/EbmlSequentialReader.cpp
    src/Probe/MatroskaAacSequentialPresentation.cpp
    src/Probe/PresentationBudgetPolicy.cpp
    src/Probe/FlacStreamInfo.cpp
)
target_link_libraries(AveMediaBridgeMatroskaAacSequentialPresentationTests PRIVATE
    AveMediaBridge
    AveMediaBridgeCore
    "${FFMPEG_LIB_DIR}/avformat.lib"
    "${FFMPEG_LIB_DIR}/avcodec.lib"
    "${FFMPEG_LIB_DIR}/avutil.lib"
)
target_include_directories(AveMediaBridgeMatroskaAacSequentialPresentationTests PRIVATE
    "${AVEMEDIABRIDGE_ROOT}"
    "${AVEMEDIABRIDGE_ROOT}/src"
    "${FFMPEG_INCLUDE_DIR}"
)
copy_ffmpeg_runtime_dlls(AveMediaBridgeMatroskaAacSequentialPresentationTests)

add_test(
    NAME AveMediaBridgeTests.matroska_aac_sequential_presentation
    COMMAND AveMediaBridgeMatroskaAacSequentialPresentationTests
        "${AVEMEDIABRIDGE_MATROSKA_AAC_RESEARCH_FIXTURE_ROOT}"
        "${AVEMEDIABRIDGE_MATROSKA_AAC_IMPLEMENTATION_FIXTURE_ROOT}"
        "${AVEMEDIABRIDGE_ROOT}/../AveMediaBridge_test_laboratory_v1"
        "${AVEMEDIABRIDGE_GOLDEN10_AAC_TEST_MEDIA}"
)
set_tests_properties(
    AveMediaBridgeTests.matroska_aac_sequential_presentation
    PROPERTIES SKIP_RETURN_CODE 77)

set(AVEMEDIABRIDGE_GOLDEN05_ADTS_TEST_MEDIA
    "${AVEMEDIABRIDGE_ROOT}/../AveMediaBridge_tests_40min_speech/04_aac_adts_stereo_44100.aac"
    CACHE FILEPATH
    "External long standalone ADTS AAC regression media")
set(AVEMEDIABRIDGE_EA034_ADTS_TEST_MEDIA
    "${AVEMEDIABRIDGE_ROOT}/../AveMediaBridge_test_laboratory_v1/exact_authority/valid/aac/EA034_adts_aac_48000_10241.aac"
    CACHE FILEPATH
    "External ADTS AAC 12288-frame regression media")
set(AVEMEDIABRIDGE_EA099_ADTS_TEST_MEDIA
    "${AVEMEDIABRIDGE_ROOT}/../AveMediaBridge_test_laboratory_v1/exact_authority/valid/aac/EA099_adts_aac_48000_47.aac"
    CACHE FILEPATH
    "External short ADTS AAC regression media")
set(AVEMEDIABRIDGE_EA109_ADTS_TEST_MEDIA
    "${AVEMEDIABRIDGE_ROOT}/../AveMediaBridge_test_laboratory_v1/exact_authority/valid/aac/EA109_adts_aac_16000_1023.aac"
    CACHE FILEPATH
    "External low-rate ADTS AAC regression media")
set(AVEMEDIABRIDGE_EA125_ADTS_TEST_MEDIA
    "${AVEMEDIABRIDGE_ROOT}/../AveMediaBridge_test_laboratory_v1/exact_authority/valid/aac/EA125_adts_aac_8000_102353.aac"
    CACHE FILEPATH
    "External long low-rate ADTS AAC regression media")

add_executable(AveMediaBridgeAdtsAacSequentialPresentationTests
    tests/AdtsAacSequentialPresentationTests.cpp
    src/Probe/AdtsAacSequentialPresentation.cpp
)
target_link_libraries(AveMediaBridgeAdtsAacSequentialPresentationTests PRIVATE
    AveMediaBridge
    AveMediaBridgeCore
    "${FFMPEG_LIB_DIR}/avformat.lib"
    "${FFMPEG_LIB_DIR}/avcodec.lib"
    "${FFMPEG_LIB_DIR}/avutil.lib"
)
target_include_directories(AveMediaBridgeAdtsAacSequentialPresentationTests PRIVATE
    "${AVEMEDIABRIDGE_ROOT}"
    "${AVEMEDIABRIDGE_ROOT}/src"
    "${FFMPEG_INCLUDE_DIR}"
)
copy_ffmpeg_runtime_dlls(AveMediaBridgeAdtsAacSequentialPresentationTests)

add_test(
    NAME AveMediaBridgeTests.adts_aac_sequential_presentation
    COMMAND AveMediaBridgeAdtsAacSequentialPresentationTests
        "${AVEMEDIABRIDGE_GOLDEN05_ADTS_TEST_MEDIA}"
        "${AVEMEDIABRIDGE_EA034_ADTS_TEST_MEDIA}"
        "${AVEMEDIABRIDGE_EA099_ADTS_TEST_MEDIA}"
        "${AVEMEDIABRIDGE_EA109_ADTS_TEST_MEDIA}"
        "${AVEMEDIABRIDGE_EA125_ADTS_TEST_MEDIA}"
        "${AVEMEDIABRIDGE_EA034_ADTS_TEST_MEDIA}"
)
set_tests_properties(
    AveMediaBridgeTests.adts_aac_sequential_presentation
    PROPERTIES SKIP_RETURN_CODE 77)

set(AVEMEDIABRIDGE_EA053_EAC3_TEST_MEDIA
    "${AVEMEDIABRIDGE_ROOT}/../AveMediaBridge_test_laboratory_v1/exact_authority/valid/block_codecs/EA053_eac3_44100_44100.eac3"
    CACHE FILEPATH
    "External E-AC-3 44100 Hz regression media")
set(AVEMEDIABRIDGE_EA142_AC3_TEST_MEDIA
    "${AVEMEDIABRIDGE_ROOT}/../AveMediaBridge_test_laboratory_v1/exact_authority/valid/block_codecs/EA142_ac3_44100_100003.ac3"
    CACHE FILEPATH
    "External AC-3 44100 Hz regression media")
set(AVEMEDIABRIDGE_EA052_AC3_TEST_MEDIA
    "${AVEMEDIABRIDGE_ROOT}/../AveMediaBridge_test_laboratory_v1/exact_authority/valid/block_codecs/EA052_ac3_32000_32000.ac3"
    CACHE FILEPATH
    "External AC-3 32000 Hz regression media")
set(AVEMEDIABRIDGE_EA103_AC3_TEST_MEDIA
    "${AVEMEDIABRIDGE_ROOT}/../AveMediaBridge_test_laboratory_v1/exact_authority/valid/block_codecs/EA103_ac3_48000_255.ac3"
    CACHE FILEPATH
    "External short AC-3 regression media")
set(AVEMEDIABRIDGE_EA115_EAC3_TEST_MEDIA
    "${AVEMEDIABRIDGE_ROOT}/../AveMediaBridge_test_laboratory_v1/exact_authority/valid/block_codecs/EA115_eac3_32000_1023.eac3"
    CACHE FILEPATH
    "External E-AC-3 32000 Hz regression media")
set(AVEMEDIABRIDGE_EA123_EAC3_TEST_MEDIA
    "${AVEMEDIABRIDGE_ROOT}/../AveMediaBridge_test_laboratory_v1/exact_authority/valid/block_codecs/EA123_eac3_48000_100003.eac3"
    CACHE FILEPATH
    "External E-AC-3 48000 Hz regression media")
set(AVEMEDIABRIDGE_EA058_VOB_AC3_TEST_MEDIA
    "${AVEMEDIABRIDGE_ROOT}/../AveMediaBridge_test_laboratory_v1/exact_authority/valid/transport/EA058_vob_ac3_48000_48000.vob"
    CACHE FILEPATH
    "External containerized AC-3 regression media")

add_executable(AveMediaBridgeAc3Eac3SequentialPresentationTests
    tests/Ac3Eac3SequentialPresentationTests.cpp
    src/Probe/Ac3Eac3SequentialPresentation.cpp
)
target_link_libraries(AveMediaBridgeAc3Eac3SequentialPresentationTests PRIVATE
    AveMediaBridge
    AveMediaBridgeCore
    "${FFMPEG_LIB_DIR}/avformat.lib"
    "${FFMPEG_LIB_DIR}/avcodec.lib"
    "${FFMPEG_LIB_DIR}/avutil.lib"
)
target_include_directories(AveMediaBridgeAc3Eac3SequentialPresentationTests PRIVATE
    "${AVEMEDIABRIDGE_ROOT}"
    "${AVEMEDIABRIDGE_ROOT}/src"
    "${FFMPEG_INCLUDE_DIR}"
)
copy_ffmpeg_runtime_dlls(AveMediaBridgeAc3Eac3SequentialPresentationTests)

add_test(
    NAME AveMediaBridgeTests.ac3_eac3_sequential_presentation
    COMMAND AveMediaBridgeAc3Eac3SequentialPresentationTests
        "${AVEMEDIABRIDGE_EA053_EAC3_TEST_MEDIA}"
        "${AVEMEDIABRIDGE_EA142_AC3_TEST_MEDIA}"
        "${AVEMEDIABRIDGE_EA052_AC3_TEST_MEDIA}"
        "${AVEMEDIABRIDGE_EA103_AC3_TEST_MEDIA}"
        "${AVEMEDIABRIDGE_EA115_EAC3_TEST_MEDIA}"
        "${AVEMEDIABRIDGE_EA123_EAC3_TEST_MEDIA}"
        "${AVEMEDIABRIDGE_EA058_VOB_AC3_TEST_MEDIA}"
)
set_tests_properties(
    AveMediaBridgeTests.ac3_eac3_sequential_presentation
    PROPERTIES SKIP_RETURN_CODE 77)
