# The audio decoders for ripped CD music (third-party single-file libraries; warnings off).
add_library(audio_decoders STATIC core/audio_decoders.c)
target_include_directories(audio_decoders SYSTEM PUBLIC ${dr_libs_SOURCE_DIR} ${stb_SOURCE_DIR})
if(MSVC)
  target_compile_options(audio_decoders PRIVATE /W0)
else()
  target_compile_options(audio_decoders PRIVATE -w)
endif()

# Engine-side code that is independent of the window/frontend. Unit tests link this.
add_library(screamer_core STATIC
  core/animations.cpp
  core/archive.cpp
  core/car.cpp
  core/controls.cpp
  core/dtr.cpp
  core/framebuffer.cpp
  core/hud.cpp
  core/gamedata.cpp
  core/image.cpp
  core/impacts.cpp
  core/menu.cpp
  core/mipmaps.cpp
  core/model3d.cpp
  core/obstacles.cpp
  core/opponent.cpp
  core/opponent_impacts.cpp
  core/race_audio.cpp
  core/sound.cpp
  core/cd_audio.cpp
  core/fm_synth.cpp
  core/pcx.cpp
  core/render3d.cpp
  core/render3d_fill_sse2.cpp
  core/render3d_fill_avx2.cpp
  core/worker_pool.cpp
  core/tv_camera.cpp
  core/profiler.cpp
  core/attract.cpp
  core/replay.cpp
  core/sim_clock.cpp
  core/testpattern.cpp
  core/texture_pack.cpp
  core/model_replace.cpp
  core/track.cpp
  core/track_edit.cpp
  core/glass_probes.cpp
  core/track_mesh.cpp
  core/ui_art.cpp
  core/config_text.cpp
  core/flood_lights.cpp
  core/light_bake.cpp
)
# The AVX2 build of the pixel filler: this file only, used when the CPU has AVX2.
if(MSVC)
  set_source_files_properties(core/render3d_fill_avx2.cpp PROPERTIES COMPILE_OPTIONS "/arch:AVX2")
else()
  set_source_files_properties(core/render3d_fill_avx2.cpp PROPERTIES COMPILE_OPTIONS "-mavx2")
endif()
# The tracks' geometry edits for drawing by depth alone, and the settings files a first start
# writes, built in (builtin_pure_edits, write_missing_configs).
file(GLOB DEPTH_PATCHES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/core/depth/*.txt
  ${CMAKE_CURRENT_SOURCE_DIR}/core/defaults/*.txt)
set(DEPTH_INC "")
set(DEPTH_LIST "")
foreach(f IN LISTS DEPTH_PATCHES)
  get_filename_component(n ${f} NAME_WE)
  file(READ ${f} HEX_BYTES HEX)
  string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," HEX_BYTES "${HEX_BYTES}")
  string(APPEND DEPTH_INC "const unsigned char k${n}[] = {${HEX_BYTES}};\n")
  string(APPEND DEPTH_LIST "{\"${n}\", k${n}, sizeof k${n}}, ")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${f})
endforeach()
file(CONFIGURE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/generated/depth_patches.inc
  CONTENT "@DEPTH_INC@struct BuiltinPatch { const char* name; const unsigned char* bytes; size_t size; };\nconst BuiltinPatch kPatches[] = {@DEPTH_LIST@{\"\", nullptr, 0}};\n" @ONLY)
target_include_directories(screamer_core PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated)
target_include_directories(screamer_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(screamer_core PUBLIC SDL3::SDL3 nuked_opl3)
target_link_libraries(screamer_core PRIVATE audio_decoders)
if(SCREAMER_DIST)
  set(SCREAMER_EMBEDDED_DATA_DIR "")  # a package looks next to itself, not on the build machine
else()
  set(SCREAMER_EMBEDDED_DATA_DIR "${SCREAMER_DATA_DIR}")
endif()
target_compile_definitions(screamer_core PUBLIC
  SCREAMER_DEFAULT_DATA_DIR="${SCREAMER_EMBEDDED_DATA_DIR}"
  SCREAMER_VERSION="${PROJECT_VERSION}"
)

# The game executable: console subsystem, so headless runs log to stdout; in release packages
# (SCREAMER_DIST) a Windows-subsystem program, which takes its parent's console for logs
# (attach_parent_console) and pipes as given.
add_executable(screamer main.cpp input.cpp debug_report.cpp
  video/gl_api.cpp
  video/gl_prof.cpp
  video/gl_scene.cpp
  video/presenter_gl.cpp
  video/presenter_sdl.cpp
)
# What the cars reflect on the car select, built in (video/gl_scene.cpp).
file(READ ${CMAKE_CURRENT_SOURCE_DIR}/video/assets/studio.png STUDIO_HEX HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," STUDIO_BYTES "${STUDIO_HEX}")
file(CONFIGURE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/generated/studio_png.inc CONTENT "${STUDIO_BYTES}" @ONLY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS video/assets/studio.png)
# The moon drawn in place of the sun on the night track, built in (video/gl_scene.cpp).
file(READ ${CMAKE_CURRENT_SOURCE_DIR}/video/assets/moon.png MOON_HEX HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," MOON_BYTES "${MOON_HEX}")
file(CONFIGURE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/generated/moon_png.inc CONTENT "${MOON_BYTES}" @ONLY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS video/assets/moon.png)
target_include_directories(screamer PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated)
find_package(OpenGL REQUIRED)
target_link_libraries(screamer PRIVATE screamer_core OpenGL::GL)
if(SCREAMER_DIST AND WIN32)
  set_target_properties(screamer PROPERTIES WIN32_EXECUTABLE ON)
  target_compile_definitions(screamer PRIVATE SCREAMER_GUI_SUBSYSTEM=1)
endif()

# Image comparison tool used by the test harness and the DOSBox reference scripts.
add_executable(imgcmp tools/imgcmp.cpp debug_report.cpp)
target_link_libraries(imgcmp PRIVATE screamer_core)
add_executable(tracecmp tools/tracecmp.cpp debug_report.cpp)
target_link_libraries(tracecmp PRIVATE screamer_core)
# Texture extractor (texture replacements, core/texture_pack.h).
add_executable(texextract tools/texextract.cpp debug_report.cpp)
target_link_libraries(texextract PRIVATE screamer_core)
# Finds where the renderer's depth tricks change the picture (docs/HARNESS.md).
add_executable(depthcheck tools/depthcheck.cpp debug_report.cpp)
target_link_libraries(depthcheck PRIVATE screamer_core)
# Finds the track edits that change the road or its lines (core/track_edit.h).
add_executable(objexport tools/objexport.cpp debug_report.cpp)
target_link_libraries(objexport PRIVATE screamer_core)
add_executable(roadedits tools/roadedits.cpp debug_report.cpp)
target_link_libraries(roadedits PRIVATE screamer_core)
