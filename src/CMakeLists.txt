# SPDX-License-Identifier: GPL-3.0-or-later
add_library(nova-diagnostics STATIC app/diagnostics.cpp app/diagnostics.h)
target_link_libraries(nova-diagnostics PUBLIC Qt6::Core)
target_include_directories(nova-diagnostics PUBLIC app "${PROJECT_BINARY_DIR}/generated")
add_library(nova-core STATIC core/core.cpp core/core.h core/document.cpp core/native.cpp core/revision.cpp core/revision.h
  core/pixelwrite.h core/editing.cpp core/animation.cpp core/animation_native.cpp core/minecraft_animation.cpp core/minecraft_animation.h core/imageops.h core/texture_edit.h core/texture_edit.cpp core/ops_internal.h core/ops_basics.cpp core/ops_color.cpp
  core/ops_filter.cpp core/ops_transform.cpp core/ops_generate.cpp core/ops_registry.cpp core/palette.h core/palette.cpp core/palette_harmonizer.h core/palette_harmonizer.cpp)
target_link_libraries(nova-core PUBLIC Qt6::Gui)
target_include_directories(nova-core PUBLIC core)

add_library(nova-asset-index STATIC assets/index.cpp assets/index.h assets/monitor.cpp assets/monitor.h)
target_include_directories(nova-asset-index PUBLIC assets)
target_link_libraries(nova-asset-index PUBLIC Qt6::Core)

add_library(nova-models STATIC models/models.h models/models.cpp models/dispatch.cpp models/mesh.cpp models/resources.h models/resources.cpp models/item_transform.cpp models/generated.cpp models/edit.h models/edit.cpp models/authoring.cpp models/creation.h models/creation.cpp models/display.h models/display.cpp models/render_layers.h models/render_layers.cpp models/tints.h models/tints.cpp models/special_models.h models/special_models.cpp models/texture_preview.h models/texture_preview.cpp)
target_sources(nova-models PRIVATE models/validation.h models/validation.cpp models/pack_fix.h models/pack_fix.cpp)
target_include_directories(nova-models PUBLIC models)
target_link_libraries(nova-models PUBLIC nova-core nova-asset-index Qt6::Gui)

add_library(nova-application STATIC app/settings.cpp app/settings.h app/session.cpp app/session.h app/session_edit.cpp app/playback.cpp app/playback.h app/material_playback.cpp app/material_playback.h app/animation_export.cpp app/animation_export.h app/presets.cpp app/presets.h app/batch.cpp app/batch.h app/native_batch.cpp app/native_batch.h app/project.cpp app/project.h app/recovery.cpp app/recovery.h
  app/project_config.cpp app/project_config.h app/baseline_reset.cpp app/baseline_reset.h app/updates.cpp app/updates.h
  app/version_migrator.cpp app/version_migrator.h)
target_link_libraries(nova-application PUBLIC nova-core nova-asset-index)
target_include_directories(nova-application PUBLIC app)
# ResourceSource::fromBaseline exposes the verified baseline cache as a model source.
target_link_libraries(nova-models PRIVATE nova-application nova-vanilla)

# Phase 3-D: hand-off of the current pack to a launcher that signs in and
# starts Minecraft (Nova never handles Microsoft or Minecraft credentials).
add_library(nova-testing STATIC
  testing/discovery.cpp testing/discovery.h
  testing/packsync.cpp testing/packsync.h
  testing/gamelog.cpp testing/gamelog.h
  testing/installer.cpp testing/installer.h
  # Phase 3-D.1: Nova-managed Fabric Loom development runtime.
  testing/fabric_profile.cpp testing/fabric_profile.h
  testing/java_locator.cpp testing/java_locator.h
  testing/fabric_workspace.cpp testing/fabric_workspace.h
  testing/process_tree.cpp testing/process_tree.h
  testing/fabric_runtime.cpp testing/fabric_runtime.h
  testing/companion.cpp testing/companion.h
  # Live Sync & Compare: save, sync, reload, capture and pixel drift.
  testing/closed_loop.cpp testing/closed_loop.h)
target_include_directories(nova-testing PUBLIC testing)
target_link_libraries(nova-testing PUBLIC nova-application Qt6::Network Qt6::Concurrent)
# QZipReader (private, pinned Qt 6.12.0) reads mod jars and the JDK archive.
target_link_libraries(nova-testing PRIVATE Qt6::CorePrivate)
qt_add_resources(nova-testing "nova_fabric_runtime"
  PREFIX "/fabric-runtime"
  BASE "${PROJECT_SOURCE_DIR}/assets/fabric-runtime"
  FILES "${PROJECT_SOURCE_DIR}/assets/fabric-runtime/gradle-wrapper-9.8.2.jar"
        "${PROJECT_SOURCE_DIR}/assets/fabric-runtime/companion/NovaCompanion.java"
        "${PROJECT_SOURCE_DIR}/assets/fabric-runtime/companion/fabric.mod.json")
if(WIN32)
  target_link_libraries(nova-testing PRIVATE wintrust crypt32 userenv)
endif()

# Vanilla texture baseline: shared per-user cache, Mojang metadata download and the
# read-only index overlay (docs/vanilla-baseline/DESIGN.md). Include as "vanilla/<file>.h".
add_library(nova-vanilla STATIC
  vanilla/metadata.cpp vanilla/metadata.h
  vanilla/cache.cpp vanilla/cache.h
  vanilla/installer.cpp vanilla/installer.h
  vanilla/overlay.cpp vanilla/overlay.h
  vanilla/migration_tree.cpp vanilla/migration_tree.h)
target_include_directories(nova-vanilla PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(nova-vanilla PUBLIC nova-core nova-asset-index nova-testing Qt6::Core Qt6::Network
  Qt6::Concurrent)
# QZipReader (private, pinned Qt 6.12.0) reads the client jar.
target_link_libraries(nova-vanilla PRIVATE Qt6::CorePrivate)

add_library(nova-mcp-protocol STATIC mcp/protocol.cpp mcp/protocol.h mcp/guides.cpp mcp/guides.h
  mcp/handoff.cpp mcp/handoff.h)
target_include_directories(nova-mcp-protocol PUBLIC mcp "${PROJECT_BINARY_DIR}/generated")
target_link_libraries(nova-mcp-protocol PUBLIC Qt6::Core PRIVATE nova-core)
if(WIN32)
  target_link_libraries(nova-mcp-protocol PRIVATE advapi32 shell32 ole32)
endif()
add_library(nova-mcp-service STATIC
  mcp/pixel_art.cpp mcp/pixel_art.h
  mcp/inspection.cpp mcp/inspection.h mcp/scope.cpp mcp/scope.h mcp/service.cpp mcp/service.h
  mcp/sources.cpp mcp/sources.h mcp/relationships.cpp mcp/relationships.h mcp/vanilla_access.cpp mcp/vanilla_access.h mcp/fix_tool.cpp mcp/fix_tool.h mcp/migration_tool.cpp mcp/migration_tool.h
  mcp/changeset.cpp mcp/changeset.h)
target_link_libraries(nova-mcp-service PUBLIC nova-mcp-protocol nova-models Qt6::Network Qt6::Concurrent
  PRIVATE nova-application nova-vanilla)
# Phase 4-G: MCP client (AI agent) detection and configuration for onboarding.
add_library(nova-mcp-clients STATIC mcp/clients.cpp mcp/clients.h)
target_include_directories(nova-mcp-clients PUBLIC mcp)
target_link_libraries(nova-mcp-clients PUBLIC Qt6::Core PRIVATE nova-core)
add_executable(nova-mcp mcp/bridge.cpp)
target_link_libraries(nova-mcp PRIVATE nova-mcp-protocol Qt6::Network)
if(WIN32)
  enable_language(RC)
  configure_file(mcp/bridge.rc.in "${CMAKE_CURRENT_BINARY_DIR}/bridge.rc" @ONLY)
  target_sources(nova-mcp PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/bridge.rc")
  # MCP clients start the build-tree bridge with their own PATH: put its Qt (and, for GCC, compiler
  # runtime) DLLs next to it, with a build-folder qt.conf that keeps Qt's plugin paths on the Qt
  # installation. Packages resolve their own payload and qt.conf; see cmake/NovaDeployBridge.cmake.
  set(nova_bridge_compiler_bin "")
  if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    get_filename_component(nova_bridge_compiler_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
  endif()
  set(NOVA_BRIDGE_DEPLOY_ARGUMENTS
    "-DQT_BIN=$<TARGET_FILE_DIR:Qt6::Core>" "-DCOMPILER_BIN=${nova_bridge_compiler_bin}"
    "-DQT_PREFIX=${QT6_INSTALL_PREFIX}"
    "-DQT_PATHS=Binaries=${QT6_INSTALL_BINS},Libraries=${QT6_INSTALL_LIBS},LibraryExecutables=${QT6_INSTALL_LIBEXECS},Plugins=${QT6_INSTALL_PLUGINS},Translations=${QT6_INSTALL_TRANSLATIONS},Data=${QT6_INSTALL_DATA},ArchData=${QT6_INSTALL_ARCHDATA},QmlImports=${QT6_INSTALL_QML}"
    -P "${PROJECT_SOURCE_DIR}/cmake/NovaDeployBridge.cmake")
  set(NOVA_BRIDGE_DEPLOY_ARGUMENTS "${NOVA_BRIDGE_DEPLOY_ARGUMENTS}" PARENT_SCOPE) # tests/ copies the bridge too
  add_custom_command(TARGET nova-mcp POST_BUILD
    COMMAND "${CMAKE_COMMAND}" "-DBRIDGE=$<TARGET_FILE:nova-mcp>" ${NOVA_BRIDGE_DEPLOY_ARGUMENTS}
    VERBATIM)
endif()

# ACP prototype: one Nova-launched agent with Nova's MCP bridge attached (docs/acp/DESIGN.md).
add_library(nova-acp STATIC acp/agent_client.cpp acp/agent_client.h)
target_include_directories(nova-acp PUBLIC acp "${PROJECT_BINARY_DIR}/generated")
target_link_libraries(nova-acp PUBLIC nova-testing Qt6::Core)

add_library(nova-workspace STATIC
  app/branding.cpp app/branding.h
  ui/theme.cpp ui/theme.h ui/workspace.cpp ui/workspace_layout.cpp ui/workspace_layout.h
  assets/assets.cpp assets/assets.h
  ui/modelpanel.cpp ui/modelpanel.h
  ui/uv_editor.cpp
  ui/display_editor.cpp
  ui/modelauthor.h ui/modelauthor.cpp
  ui/resourcetools.h ui/resourcetools.cpp ui/resourceworkspace.cpp ui/asset_creation.cpp
  ui/mcp_access.cpp ui/mcp_setup.cpp ui/mcp_setup.h ui/agent_session.cpp ui/agent_conversation.cpp ui/agent_conversation.h
  ui/search.cpp ui/search.h ui/shortcutkeys.h
  ui/jsoneditor.cpp ui/jsoneditor.h
  ui/agent_tasks.cpp ui/agent_tasks.h
  ui/animation_export_ui.cpp
  ui/workflow_review.cpp
  ui/agent_changes.cpp ui/changeset_review.cpp ui/changeset_review.h
  ui/model_materials.cpp
  ui/refinements.cpp
  ui/support.cpp ui/updater.cpp ui/updater.h
  ui/baseline_ui.cpp ui/baseline_ui.h
  ui/migrate_dialog.cpp ui/migrate_dialog.h
  ui/harmonizer_dialog.cpp ui/harmonizer_dialog.h
  ui/legal.cpp ui/legal.h
  rendering/canvas.cpp rendering/canvas.h rendering/onion.cpp rendering/cube.cpp rendering/cube.h
  rendering/preview_state.cpp
  rendering/layer_floating.cpp
  ui/minecraft_testing.cpp ui/minecraft_testing.h
  ui/fabric_testing.cpp ui/fabric_testing.h
  ui/icon_parity.cpp ui/icon_parity.h
  ui/closed_loop_panel.cpp ui/closed_loop_panel.h
  ui/window.cpp ui/window.h ui/saving.cpp ui/animation_ui.cpp ui/timeline.cpp ui/timeline.h ui/layers.cpp ui/layers.h ui/tools.cpp ui/tools.h ui/panels.cpp ui/panels.h ui/opdialog.cpp ui/opdialog.h ui/editor.cpp ui/batchdialog.cpp ui/batchdialog.h ui/safety.cpp ui/indexing.cpp ui/performance.cpp ui/projectdialogs.cpp ui/projectdialogs.h app/metrics.cpp app/metrics.h)
target_include_directories(nova-workspace PUBLIC app assets rendering ui)
target_link_libraries(nova-workspace PUBLIC nova-diagnostics nova-core nova-application nova-asset-index nova-models nova-testing nova-vanilla Qt6::Widgets Qt6::OpenGLWidgets Qt6::OpenGL Qt6::Concurrent)
target_link_libraries(nova-workspace PRIVATE nova-mcp-service nova-mcp-clients nova-acp)
qt_add_resources(nova-workspace "nova_branding"
  PREFIX "/branding"
  BASE "${PROJECT_SOURCE_DIR}/assets/branding"
  FILES
    "${PROJECT_SOURCE_DIR}/assets/branding/nova-studio-icon.ico"
    "${PROJECT_SOURCE_DIR}/assets/branding/nova-studio-mark.png")
# Material Symbols Outlined: subset variable font containing all mapped command and tool icons.
qt_add_resources(nova-workspace "nova_material_symbols"
  PREFIX "/fonts"
  BASE "${PROJECT_SOURCE_DIR}/assets/fonts"
  OPTIONS --compress 9 --threshold 0
  FILES "${PROJECT_SOURCE_DIR}/assets/fonts/MaterialSymbolsOutlined.ttf")
# Phase 4-G.1: license texts shown by Help > Licenses and Source Code.
qt_add_resources(nova-workspace "nova_legal"
  PREFIX "/legal"
  BASE "${PROJECT_SOURCE_DIR}"
  OPTIONS --compress 9 --threshold 0
  FILES "${PROJECT_SOURCE_DIR}/LICENSE" "${PROJECT_SOURCE_DIR}/COPYRIGHT.md")
# Phase 4-I: a GCC/MinGW-w64 build ships the GCC runtime instead of the Visual C++ runtime, so it
# embeds the matching notices (same resource path, :/legal/THIRD_PARTY_NOTICES.md).
if(MINGW)
  set(NOVA_NOTICES_DIR "${PROJECT_SOURCE_DIR}/packaging/mingw")
else()
  set(NOVA_NOTICES_DIR "${PROJECT_SOURCE_DIR}/packaging")
endif()
qt_add_resources(nova-workspace "nova_legal_notices"
  PREFIX "/legal"
  BASE "${NOVA_NOTICES_DIR}"
  OPTIONS --compress 9 --threshold 0
  FILES "${NOVA_NOTICES_DIR}/THIRD_PARTY_NOTICES.md")
add_executable(nova-studio WIN32 app/main.cpp)
if(WIN32)
  enable_language(RC)
  configure_file(app/version.rc.in "${CMAKE_CURRENT_BINARY_DIR}/version.rc" @ONLY)
  target_sources(nova-studio PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/version.rc")
  set_property(SOURCE "${CMAKE_CURRENT_BINARY_DIR}/version.rc" APPEND PROPERTY
    OBJECT_DEPENDS "${PROJECT_SOURCE_DIR}/assets/branding/nova-studio-icon.ico")
endif()
target_link_libraries(nova-studio PRIVATE nova-workspace)
if(WIN32)
  target_link_libraries(nova-workspace PRIVATE Psapi)
endif()
set(NOVA_HOT_TARGETS nova-core nova-models nova-asset-index nova-application nova-workspace nova-studio)
set(NOVA_COLD_TARGETS nova-diagnostics nova-testing nova-vanilla nova-mcp-protocol nova-mcp-service
                      nova-mcp-clients nova-acp nova-mcp)
if(MSVC)
  foreach(target ${NOVA_HOT_TARGETS} ${NOVA_COLD_TARGETS})
    target_compile_options(${target} PRIVATE /W4 /utf-8
                           $<$<CONFIG:Release>:/Gy /Gw>)
  endforeach()
  foreach(exe nova-studio nova-mcp)
    target_link_options(${exe} PRIVATE $<$<CONFIG:Release>:/OPT:REF /OPT:ICF>)
  endforeach()
elseif(MINGW)
  # Phase 4-I: GCC counterparts of /W4 /utf-8 (warnings only, UTF-8 source and
  # narrow execution character set). -Wmissing-field-initializers is the one -Wextra check left out:
  # Nova initialises command structs such as LayerEdit with their leading members only, relying on
  # C++'s value-initialisation of the rest (well-defined, and not a /W4 warning either).
  # In Release builds, prefer -O2 on hot rendering/editing targets (avoids -O3 code bloat) and -Os
  # on cold/protocol/I/O targets, paired with section garbage collection at link time.
  foreach(target ${NOVA_HOT_TARGETS})
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wno-missing-field-initializers
                           -finput-charset=UTF-8 -fexec-charset=UTF-8
                           $<$<CONFIG:Release>:-O2 -ffunction-sections -fdata-sections>)
  endforeach()
  foreach(target ${NOVA_COLD_TARGETS})
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wno-missing-field-initializers
                           -finput-charset=UTF-8 -fexec-charset=UTF-8
                           $<$<CONFIG:Release>:-Os -ffunction-sections -fdata-sections>)
  endforeach()
  foreach(exe nova-studio nova-mcp)
    target_link_options(${exe} PRIVATE $<$<CONFIG:Release>:-Wl,--gc-sections>)
  endforeach()
endif()
