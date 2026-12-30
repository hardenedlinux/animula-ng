# SPDX-License-Identifier: GPL-2.0-or-later

if(CONFIG_ANIMULA_NG)
  set(ANIMULA_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../..)

  zephyr_include_directories(
    ${ANIMULA_ROOT}
    ${ANIMULA_ROOT}/vos
    ${ANIMULA_ROOT}/sonicboom-lite/include
  )

  zephyr_library_named(animula_ng)

  if(TARGET zephyr_generated_headers)
    add_dependencies(animula_ng zephyr_generated_headers)
  endif()

  zephyr_library_compile_options(
    -fno-strict-overflow
    -fno-strict-aliasing
    -Wframe-larger-than=1024
  )

  zephyr_library_sources(
    ${ANIMULA_ROOT}/core/heap.c
    ${ANIMULA_ROOT}/core/verify.c
    ${ANIMULA_ROOT}/core/interp.c
    ${ANIMULA_ROOT}/core/prim.c
    ${ANIMULA_ROOT}/core/print.c
    ${ANIMULA_ROOT}/core/learn.c
    ${ANIMULA_ROOT}/core/csexp.c
    ${ANIMULA_ROOT}/core/event.c
    ${ANIMULA_ROOT}/sonicboom-lite/src/learn.c
    ${ANIMULA_ROOT}/sonicboom-lite/src/blake2s.c
    ${ANIMULA_ROOT}/vos/boom/boom_pool.c
    ${CMAKE_CURRENT_SOURCE_DIR}/vos_zephyr.c
  )

  if(CONFIG_ANIMULA_GC_OBG)
    # PUBLIC so callers (e.g. app main.c) see the exact same an_vm layout.
    target_compile_definitions(animula_ng PUBLIC AN_GC_OBG)
    set_source_files_properties(${ANIMULA_ROOT}/core/heap.c PROPERTIES
      COMPILE_OPTIONS "-O2"
    )
  endif()

  if(DEFINED CONFIG_ANIMULA_MAX_FUNCS)
    target_compile_definitions(animula_ng PUBLIC
      AN_MAX_FUNCS=${CONFIG_ANIMULA_MAX_FUNCS}u)
  endif()
endif()
